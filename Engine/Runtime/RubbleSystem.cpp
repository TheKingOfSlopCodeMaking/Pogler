#include "Runtime/RubbleSystem.h"

#include <algorithm>
#include <cmath>

#include "Core/Log.h"
#include "Core/Time.h"
#include "Renderer/Renderer.h"
#include "Runtime/DebrisSystem.h"
#include "Runtime/WorldSystem.h"

namespace nova {
namespace {

using destruction::Grain;
using destruction::RubbleSimulation;
using destruction::RubbleSource;

constexpr f64 kStep = 1.0 / 60.0;
constexpr u32 kMaxStepsPerJob = 3;
constexpr u32 kMaxGrainsPerSource = 12'000;
constexpr u64 kVoxelsPerJob = 6'000;
constexpr f64 kPlaceInterval = 0.15;     // seconds; every time costs new meshes for the chunks involved
constexpr u32 kPlacedVoxels = 16'000;    // at a time: bounds the main thread's share
constexpr f32 kPlaceWait = 1.2f;          // seconds that grains lie ready while others still move around them
constexpr f64 kPersonHalfWidth = 9.0, kPersonHeight = 73.0;

std::array<f32, 3> ToFloat(const voxel::VoxelSpacePoint& p) {
    return {static_cast<f32>(p[0]), static_cast<f32>(p[1]), static_cast<f32>(p[2])};
}

} // namespace

RubbleSystem::RubbleSystem(voxel::VoxelWorld& world, const WorldSystem& worldSystem, Renderer& renderer, DebrisSystem& debris,
                           jobs::JobSystem& jobs)
    : m_world(world), m_worldSystem(worldSystem), m_renderer(renderer), m_debris(debris), m_jobs(jobs) {}

RubbleSystem::~RubbleSystem() {
    if (m_task) {
        m_jobs.Wait(m_taskJob);
    }
    for (const auto& b : m_breaking) {
        m_jobs.Wait(b->job);
    }
}

void RubbleSystem::OnDestruction(std::span<const destruction::DestructionEvent> events) {
    for (const destruction::DestructionEvent& e : events) {
        if (!e.removed) {
            continue;
        }
        const voxel::VoxelCoord min = e.removed->min;
        RubbleSource s{.voxels = e.removed,
                       .copyVoxels = e.copyRemoved,
                       .origin = {static_cast<f32>(min.x), static_cast<f32>(min.y), static_cast<f32>(min.z)},
                       .colorOrigin = min,
                       .cause = e.kind == destruction::DestructionKind::Cut ? RubbleSource::Cause::Cut
                                : e.strike                                  ? RubbleSource::Cause::Strike
                                                                            : RubbleSource::Cause::Blast,
                       .center = ToFloat(e.center),
                       .radius = e.radius,
                       .power = e.kind == destruction::DestructionKind::Impact ? 0.15f * e.power : e.power};
        if (e.strike) {
            s.direction = ToFloat(*e.strike);
        }
        if (e.motion) {
            s.cause = RubbleSource::Cause::Crumbled;
            s.velocity = *e.motion;
        }
        m_sources.push_back(std::move(s));
    }
}

void RubbleSystem::StartBreaking() {
    for (RubbleSource& s : m_debris.TakeRubble()) {
        m_sources.push_back(std::move(s));
    }
    if (m_sources.empty()) {
        return;
    }
    // Room is shared by everything that comes at once: many holes make coarser rubble, not more of it.
    u32 expected = 0;
    for (const auto& b : m_breaking) {
        expected += b->maxGrains;
    }
    const u32 used = m_stats.grains + expected;
    const f64 room = used < RubbleSimulation::kMaxGrains ? RubbleSimulation::kMaxGrains - used : 0;
    f64 all = 0.0;
    for (const RubbleSource& s : m_sources) {
        all += s.voxels ? static_cast<f64>(s.voxels->voxelCount) : 0.0;
    }
    std::unique_ptr<Breaking> b;
    u64 inJob = 0;
    const auto submit = [&] {
        b->job = m_jobs.Submit(
            [b = b.get()] {
                for (Breaking::Part& p : b->parts) {
                    if (p.source.copyVoxels) {
                        std::exchange(p.source.copyVoxels, nullptr)();
                    }
                    const std::vector<Grain> grains = destruction::MakeRubble(p.source, p.maxGrains, p.seed);
                    b->grains.insert(b->grains.end(), grains.begin(), grains.end());
                }
            },
            {}, jobs::JobPriority::High);
        m_breaking.push_back(std::move(b));
        inJob = 0;
    };
    for (RubbleSource& s : m_sources) {
        const u64 voxels = s.voxels ? s.voxels->voxelCount : 0;
        if (voxels == 0) {
            continue;
        }
        if (!b) {
            b = std::make_unique<Breaking>();
        }
        const f64 share = 0.6 * room * static_cast<f64>(voxels) / all;
        const u32 maxGrains = static_cast<u32>(std::clamp(share, 1.0, static_cast<f64>(std::min<u64>(kMaxGrainsPerSource, voxels))));
        b->maxGrains += maxGrains;
        b->parts.push_back({std::move(s), maxGrains, m_seed++ * 0x9E3779B97F4A7C15ull});
        inJob += voxels;
        if (inJob >= kVoxelsPerJob) { // small ones share a job
            submit();
        }
    }
    if (b) {
        submit();
    }
    m_sources.clear();
}

void RubbleSystem::Collect() {
    const std::shared_ptr<Task> task = std::move(m_task);
    m_task.reset();
    m_renderer.SetRubble(task->instances);
    m_sinceShown = 0.0;
    m_shownSeconds = std::max<u32>(task->steps, 1) * kStep;
    const RubbleSimulation::Stats& s = m_simulation.GetStats();
    m_stats.grains = static_cast<u32>(m_simulation.Grains().size());
    m_stats.moving = s.moving;
    m_stats.held = s.held;
    m_stats.voxelsLost = s.lost;
    ++m_profile.jobs;
    m_profile.steps += task->steps;
    m_profile.jobMs += task->milliseconds;
    m_profile.maxJobMs = std::max(m_profile.maxJobMs, task->milliseconds);
    m_profile.maxGrains = std::max(m_profile.maxGrains, m_stats.grains);

    if (task->settled.empty()) {
        return;
    }
    Stopwatch clock;
    if (m_person) { // nobody gets walled in
        const std::array<f64, 3>& p = *m_person;
        std::erase_if(task->settled, [&](const RubbleSimulation::Settled& b) {
            const bool inside = b.min.x < p[0] + kPersonHalfWidth && b.min.x + b.size[0] > p[0] - kPersonHalfWidth &&
                                b.min.z < p[2] + kPersonHalfWidth && b.min.z + b.size[2] > p[2] - kPersonHalfWidth &&
                                b.min.y < p[1] + kPersonHeight && b.min.y + b.size[1] > p[1] + 0.01;
            if (inside) {
                m_putBack.push_back(b.min);
            }
            return inside;
        });
    }
    std::vector<std::pair<voxel::ChunkCoord, u64>> touched;
    m_stats.voxelsPlaced += m_world.FillBoxes(task->settled, touched);
    m_debris.NoteFilled(touched);
    const f64 ms = clock.Elapsed() * 1000.0;
    m_profile.placeMs += ms;
    m_profile.maxPlaceMs = std::max(m_profile.maxPlaceMs, ms);
}

void RubbleSystem::StartTask(const std::optional<std::array<f64, 3>>& person) {
    auto task = std::make_shared<Task>();
    task->clear = std::exchange(m_clear, false);
    for (size_t i = 0; i < m_breaking.size();) {
        if (!m_breaking[i]->job.IsComplete()) {
            ++i;
            continue;
        }
        m_stats.grainsMade += m_breaking[i]->grains.size();
        for (const Grain& g : m_breaking[i]->grains) {
            m_stats.voxelsMade += static_cast<u64>(g.size[0]) * g.size[1] * g.size[2];
        }
        task->grains.push_back(std::move(m_breaking[i]->grains));
        m_breaking.erase(m_breaking.begin() + static_cast<std::ptrdiff_t>(i));
    }
    if (m_stats.grains == 0 && task->grains.empty() && !task->clear) {
        m_accumulator = 0.0; // nothing to do
        return;
    }
    task->steps = std::min(static_cast<u32>(m_accumulator / kStep), kMaxStepsPerJob);
    m_accumulator = std::min(m_accumulator - task->steps * kStep, kStep);
    task->place = m_sincePlaced >= kPlaceInterval;
    if (task->place) {
        m_sincePlaced = 0.0;
    }
    task->holdPlaced = m_worldSystem.Stats().pendingMeshing + m_worldSystem.Stats().meshingInFlight > 0 ||
                       m_renderer.LastFrameStats().pendingUploads > 0;
    task->putBack.swap(m_putBack);

    for (const auto& [coord, version] : m_simulation.WantedTiles()) {
        const bool loaded = m_worldSystem.IsLoaded(coord);
        const u64 now = loaded ? m_world.Version(coord) : ~u64{0};
        if (!version || *version != now) {
            task->tiles.push_back({coord, {now, loaded, loaded ? m_world.ShareChunk(coord) : nullptr}});
        }
    }
    m_debris.AppendObstacles(task->obstacles);
    if (person) {
        const std::array<f64, 3>& p = *person;
        task->obstacles.push_back({.grid = nullptr,
                                   .size = {14, 71, 14},
                                   .position = {static_cast<f32>(p[0] - 7.0), static_cast<f32>(p[1]), static_cast<f32>(p[2] - 7.0)}});
    }

    m_task = task;
    m_taskJob = m_jobs.Submit(
        [task, simulation = &m_simulation] {
            Stopwatch clock;
            RubbleSimulation& s = *simulation;
            if (task->clear) {
                s.Clear();
            }
            for (const voxel::VoxelCoord& v : task->putBack) {
                s.PutBack(v);
            }
            for (auto& [coord, tile] : task->tiles) {
                s.SetTile(coord, std::move(tile));
            }
            task->tiles.clear(); // edits do not have to copy the chunks any longer
            s.SetObstacles(std::move(task->obstacles));
            for (const std::vector<Grain>& grains : task->grains) {
                s.Add(grains);
            }
            for (u32 i = 0; i < task->steps; ++i) {
                s.Step(static_cast<f32>(kStep), task->holdPlaced, i == 0);
            }
            if (task->place) {
                task->settled = s.TakeSettled(kPlacedVoxels, kPlaceWait);
            }
            task->instances.reserve(s.Grains().size());
            for (const Grain& g : s.Grains()) {
                RubbleInstance r;
                r.previous = g.previous;
                r.position = g.position;
                r.previousRotation = PackRotation(g.previousRotation);
                r.rotation = PackRotation(g.rotation);
                r.colorOrigin = g.colorOrigin;
                r.material = g.material;
                r.size = g.size;
                r.shrink = g.state == Grain::State::Placed ? kPlacedShrink : u8{0};
                task->instances.push_back(r);
            }
            task->milliseconds = clock.Elapsed() * 1000.0;
        },
        {}, jobs::JobPriority::High);
}

void RubbleSystem::Update(f64 deltaSeconds, const std::optional<std::array<f64, 3>>& person) {
    Stopwatch clock;
    m_person = person;
    m_accumulator = std::min(m_accumulator + deltaSeconds, (kMaxStepsPerJob + 1) * kStep);
    m_sincePlaced += deltaSeconds;
    m_sinceShown += deltaSeconds;
    StartBreaking();
    const bool busy = m_task || !m_breaking.empty() || m_stats.grains > 0;
    if (m_task && m_taskJob.IsComplete()) {
        Collect();
    }
    if (!m_task && (m_accumulator >= kStep || m_clear)) {
        StartTask(person);
    }
    m_renderer.SetRubbleBlend(static_cast<f32>(std::min(m_sinceShown / m_shownSeconds, 1.0)));
    if (busy) {
        const f64 ms = clock.Elapsed() * 1000.0;
        ++m_profile.busyFrames;
        m_profile.mainMs += ms;
        m_profile.maxMainMs = std::max(m_profile.maxMainMs, ms);
    }
}

void RubbleSystem::LogProfile() const {
    if (m_profile.jobs == 0) {
        return;
    }
    const Profile& p = m_profile;
    NOVA_LOG_INFO("Rubble profile: {} grains made of {} voxels, {} came to rest, {} lost, {} still moving; at most {} at once | worker "
                  "{:.2f} ms per step, at most {:.2f} per job | main thread {:.3f} ms per frame with rubble (max {:.2f}), placing at most {:.2f} ms",
                  m_stats.grainsMade, m_stats.voxelsMade, m_stats.voxelsPlaced, m_stats.voxelsLost, m_stats.moving, p.maxGrains,
                  p.jobMs / static_cast<f64>(std::max<u64>(p.steps, 1)), p.maxJobMs, p.mainMs / static_cast<f64>(std::max<u64>(p.busyFrames, 1)),
                  p.maxMainMs, p.maxPlaceMs);
}

} // namespace nova
