#include "Runtime/MassChecks.h"

#include <algorithm>
#include <atomic>
#include <unordered_set>

#include "Voxel/VoxelWorld.h"

namespace nova {
namespace {

constexpr size_t kFeedChunks = 600;   // enough changes to take them in without a look
constexpr size_t kFeedAtOnce = 5000;  // more would be felt
constexpr size_t kMaxFeed = 1500;     // at a time: about 0.1 s of one worker
constexpr f64 kLookSeconds = 0.2;     // between two looks; longer while they find little
constexpr f64 kQuietLookSeconds = 0.8;
constexpr f64 kFilledLookSeconds = 2.0; // after rubble came to rest
constexpr u64 kLargeMass = 20'000;    // voxels
constexpr size_t kMaxMasses = 160;    // per look, the largest; the next look finds the rest
constexpr u64 kBlockVoxels = 350'000; // at least; more if there would be too many of them
constexpr u64 kMaxBlocks = 72;        // per look, about

} // namespace

struct MassChecks::Task {
    std::vector<voxel::SupportGraph::Change> changes;
    std::unordered_set<voxel::ChunkCoord, voxel::ChunkCoordHash> touched; // chunks that were edited, ever
    std::unordered_set<voxel::ChunkCoord, voxel::ChunkCoordHash> strong;
    std::vector<voxel::ChunkCoord> learnedStrong; // seems to break though nobody touched it: it is meant to bear that
    voxel::MaterialRegistry materials;
    voxel::SupportGraph::Settings settings;
    Look look;
    std::atomic<i64> cutMicroseconds{0};
    Stopwatch clock;
};

MassChecks::~MassChecks() {
    for (const jobs::JobHandle& job : m_running) {
        m_jobs.Wait(job);
    }
}

void MassChecks::Clear() {
    m_wanted = false;
    m_filled = false;
    m_dropped = m_state != State::Idle;
}

void MassChecks::Finish() {
    m_jobs.Submit([done = std::move(m_task)] {}); // large: freed over there
    m_task.reset();
    m_running.clear();
    m_state = State::Idle;
    m_dropped = false;
}

void MassChecks::Start(const Setup& setup, bool look) {
    auto task = std::make_shared<Task>();
    if (!m_graph || m_refresh) {
        m_graph = std::make_shared<voxel::SupportGraph>(*setup.materials);
        m_refresh = false;
        (void)m_world.TakeChangedChunks();
        m_world.ForEachChunk([&](voxel::ChunkCoord c, const voxel::Chunk&) {
            task->changes.push_back({c, m_world.Version(c), m_world.ShareChunk(c)});
        });
    } else {
        // A large world is taken in by and by while it loads.
        for (const voxel::ChunkCoord& c : m_world.TakeChangedChunks(look ? SIZE_MAX : kFeedAtOnce)) {
            task->changes.push_back({c, m_world.Version(c), m_world.ShareChunk(c)});
        }
    }
    task->look.changed = static_cast<u32>(task->changes.size());
    m_task = task;
    if (!look) {
        m_state = State::Feeding;
        m_running = {m_jobs.Submit([task, graph = m_graph] { graph->Update(task->changes); }, {}, jobs::JobPriority::Normal)};
        return;
    }
    m_wanted = false;
    m_filled = false;
    m_built = false;
    m_sinceLook.Reset();
    task->touched = m_world.ModifiedChunks();
    task->materials = *setup.materials;
    task->settings.groundY = setup.groundY;
    task->settings.isKnown = setup.isKnown;

    task->strong = m_strong;
    std::erase_if(task->strong, [&](const voxel::ChunkCoord& c) { return task->touched.contains(c); });
    task->settings.strong = &task->strong;
    ++m_looksStarted;
    m_state = State::Looking;
    m_running = {m_jobs.Submit(
        [task, graph = m_graph] {
            Look& look = task->look;
            Stopwatch clock;
            graph->Update(task->changes);
            task->changes = {};
            look.updateMs = clock.Elapsed() * 1000.0;
            look.report = graph->FindFalling(task->settings);
            clock.Reset();
            // Only what somebody had a hand in: models may have parts that float by design.
            std::vector<voxel::SupportGraph::Mass>& masses = look.report.masses;

            look.leftOut = static_cast<u32>(std::erase_if(masses, [&](const voxel::SupportGraph::Mass& m) {
                const bool leave = std::none_of(m.parts.begin(), m.parts.end(), [&](const voxel::SupportGraph::PartRef& p) {
                    return task->touched.contains(p.chunk) || std::any_of(voxel::kFaceNeighbors.begin(), voxel::kFaceNeighbors.end(), [&](const voxel::ChunkCoord& d) {
                               return task->touched.contains(p.chunk + d);
                           });
                });
                for (size_t i = 0; leave && m.reason != voxel::SupportGraph::Reason::Loose && i < m.parts.size(); ++i) {
                    task->learnedStrong.push_back(m.parts[i].chunk);
                }
                return leave;
            }));

            // The small ones go straight to rubble.
            std::vector<voxel::SupportGraph::PartRef> crumbs;
            for (const auto& m : masses) {
                if (m.voxels < kDustVoxels) {
                    crumbs.insert(crumbs.end(), m.parts.begin(), m.parts.end());
                }
            }
            look.crumbCount = std::erase_if(masses, [](const auto& m) { return m.voxels < kDustVoxels; });
            look.crumbs = graph->VoxelsOf(std::move(crumbs));
            if (masses.size() > kMaxMasses) {
                masses.resize(kMaxMasses);
            }
            u64 total = 0;
            for (const auto& m : masses) {
                total += m.voxels;
            }
            const u64 perBlock = std::max(kBlockVoxels, total / kMaxBlocks);
            for (const auto& m : masses) {
                FallingMass& mass = look.masses.emplace_back();
                mass.reason = m.reason;
                mass.voxels = m.voxels;
                mass.kilograms = m.kilograms;
                mass.plan = graph->Divide(m, perBlock);
                mass.blocks.resize(mass.plan.size());
            }
            look.planMs = clock.Elapsed() * 1000.0;
        },
        {}, jobs::JobPriority::High)};
}

MassChecks::Look* MassChecks::Update(const Setup& setup) {
    if (m_state != State::Idle && m_state != State::Ready) {
        if (!std::all_of(m_running.begin(), m_running.end(), [](const jobs::JobHandle& j) { return j.IsComplete(); })) {
            return nullptr;
        }
        if (m_state == State::Feeding || m_dropped) {
            Finish();
        } else if (m_built) {
            Finish();
            m_wanted = true;
        } else if (m_state == State::Looking) {
            m_state = State::Cutting;
            m_running.clear();
            for (FallingMass& mass : m_task->look.masses) {
                for (size_t i = 0; i < mass.plan.size(); ++i) {
                    m_running.push_back(m_jobs.Submit(
                        [task = m_task, graph = m_graph, plan = &mass.plan[i], out = &mass.blocks[i]] {
                            const Stopwatch clock;
                            voxel::SupportGraph::Block block = graph->CutOut(*plan);
                            *out = PrepareBlock(std::move(block), task->materials);
                            task->cutMicroseconds += static_cast<i64>(clock.Elapsed() * 1e6);
                        },
                        {}, jobs::JobPriority::High));
                }
            }
        } else {
            m_state = State::Ready;

            m_strong.insert(m_task->learnedStrong.begin(), m_task->learnedStrong.end());
            const std::vector<FallingMass>& masses = m_task->look.masses;
            m_pause = !masses.empty() && masses.front().voxels >= kLargeMass ? kLookSeconds : kQuietLookSeconds;
            m_task->look.cutMs = static_cast<f64>(m_task->cutMicroseconds) / 1000.0;
            m_task->look.seconds = m_task->clock.Elapsed();
        }
    }
    if (m_state == State::Ready) {
        if (m_dropped) {
            Finish();
            return nullptr;
        }
        return &m_task->look;
    }
    if (m_state == State::Idle) {
        const bool behind = m_graph && m_world.ChangedChunkCount() > 2 * kFeedAtOnce;
        if (!behind && setup.mayStart && ((m_wanted && m_sinceLook.Elapsed() >= m_pause) || (m_filled && m_sinceLook.Elapsed() >= kFilledLookSeconds))) {
            Start(setup, true);
        } else if (!m_graph || m_world.ChangedChunkCount() >= kFeedChunks) {
            Start(setup, false);
        }
    }
    return nullptr;
}

} // namespace nova
