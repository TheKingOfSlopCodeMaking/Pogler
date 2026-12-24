#include "Runtime/StructureChecks.h"

#include <algorithm>
#include <cmath>

#include "Core/Time.h"
#include "Voxel/Fracture.h"
#include "Voxel/VoxelWorld.h"

namespace nova {
namespace {

constexpr f64 kCaptureSeconds = 0.0015; // per call, for sharing the chunks

// The region of a check: the damage plus this margin horizontally (chunks beyond it count as unknown,
// i.e. they hold what touches them), the whole loaded band vertically, at most this many chunks across.
constexpr f64 kRegionMarginVoxels = 96.0;
constexpr i32 kMaxRegionChunks = 24;

// Calls fn(chunk, first, last) with the part of a grid in each chunk, as grid coordinates (last is
// included).
template <typename Fn>
void ForEachChunkOf(const voxel::DetachedCluster& grid, Fn&& fn) {
    if (grid.size[0] <= 0 || grid.size[1] <= 0 || grid.size[2] <= 0) {
        return;
    }
    const voxel::VoxelCoord max{grid.min.x + grid.size[0] - 1, grid.min.y + grid.size[1] - 1, grid.min.z + grid.size[2] - 1};
    const voxel::ChunkCoord c0 = voxel::ChunkOf(grid.min);
    const voxel::ChunkCoord c1 = voxel::ChunkOf(max);
    for (i32 cy = c0.y; cy <= c1.y; ++cy) {
        for (i32 cz = c0.z; cz <= c1.z; ++cz) {
            for (i32 cx = c0.x; cx <= c1.x; ++cx) {
                const voxel::VoxelCoord o = voxel::ChunkOrigin({cx, cy, cz});
                fn(voxel::ChunkCoord{cx, cy, cz},
                   voxel::VoxelCoord{std::max(o.x, grid.min.x) - grid.min.x, std::max(o.y, grid.min.y) - grid.min.y,
                                     std::max(o.z, grid.min.z) - grid.min.z},
                   voxel::VoxelCoord{std::min(o.x + voxel::kChunkEdge - 1, max.x) - grid.min.x,
                                     std::min(o.y + voxel::kChunkEdge - 1, max.y) - grid.min.y,
                                     std::min(o.z + voxel::kChunkEdge - 1, max.z) - grid.min.z});
            }
        }
    }
}

} // namespace

void SortByChunk(std::vector<voxel::VoxelCoord>& voxels) {
    std::sort(voxels.begin(), voxels.end(), [](const voxel::VoxelCoord& a, const voxel::VoxelCoord& b) {
        const voxel::ChunkCoord ca = voxel::ChunkOf(a), cb = voxel::ChunkOf(b);
        return ca.y != cb.y ? ca.y < cb.y : ca.z != cb.z ? ca.z < cb.z : ca.x < cb.x;
    });
}

// Of a part of a block that hangs together: fewer fall as rubble.
constexpr u64 kOwnBodyVoxels = 4'000;

LoosePart PreparePart(voxel::DetachedCluster&& grid, const voxel::MaterialRegistry& materials) {
    LoosePart part;
    part.voxels.reserve(grid.voxelCount);
    ForEachChunkOf(grid, [&](voxel::ChunkCoord, const voxel::VoxelCoord& first, const voxel::VoxelCoord& last) {
        for (i32 y = first.y; y <= last.y; ++y) {
            for (i32 z = first.z; z <= last.z; ++z) {
                for (i32 x = first.x; x <= last.x; ++x) {
                    if (grid.materials[grid.Index(x, y, z)] != voxel::kAirMaterial) {
                        part.voxels.push_back({grid.min.x + x, grid.min.y + y, grid.min.z + z});
                    }
                }
            }
        }
    });
    if (grid.voxelCount < kDustVoxels) { // becomes rubble: no body, no meshes
        part.piece.grid = std::make_shared<voxel::DetachedCluster>(std::move(grid));
    } else {
        part.piece = PreparePiece(std::move(grid), materials);
    }
    return part;
}

LoosePart PrepareBlock(voxel::SupportGraph::Block&& block, const voxel::MaterialRegistry& materials) {
    LoosePart part;
    part.taken = std::move(block.taken);
    part.crushed = std::move(block.crushed);
    if (block.grid.voxelCount < kDustVoxels) {
        part.piece.grid = std::make_shared<voxel::DetachedCluster>(std::move(block.grid));
        return part;
    }
    std::vector<voxel::DetachedCluster> parts = voxel::SplitIntoFragments(block.grid, 1, 0); // what hangs together

    const voxel::VoxelCoord o = block.grid.min;
    const auto largest = std::max_element(parts.begin(), parts.end(), [](const auto& a, const auto& b) { return a.voxelCount < b.voxelCount; });
    std::iter_swap(parts.begin(), largest);
    for (size_t i = 0; i < parts.size(); ++i) {
        voxel::DetachedCluster& p = parts[i];
        p.min = {p.min.x + o.x, p.min.y + o.y, p.min.z + o.z};
        if (i == 0) {
            if (p.voxelCount < kDustVoxels) {
                part.piece.grid = std::make_shared<voxel::DetachedCluster>(std::move(p));
            } else {
                part.piece = PreparePiece(std::move(p), materials);
            }
        } else if (p.voxelCount >= kOwnBodyVoxels) {
            part.others.push_back(PreparePiece(std::move(p), materials));
        } else {
            part.bits.push_back(std::move(p));
        }
    }
    part.whole = std::make_shared<voxel::DetachedCluster>(std::move(block.grid));
    return part;
}

std::vector<voxel::DetachedCluster> LoosePart::TakeOut(voxel::VoxelWorld& world) {
    std::vector<voxel::DetachedCluster> rubble;
    const auto ignore = [](voxel::ChunkCoord, std::vector<voxel::MaterialId>&&, u32) {};
    if (taken.empty()) {
        world.ClearVoxels(voxels, ignore);
        return rubble;
    }
    const voxel::DetachedCluster& grid = *Everything();
    for (voxel::SupportGraph::TakenChunk& t : taken) {
        const auto feet = std::find_if(crushed.begin(), crushed.end(), [&](const voxel::DetachedCluster& c) { return c.min == voxel::ChunkOrigin(t.coord); });
        if (world.Version(t.coord) == t.version) {
            world.ReplaceChunk(t.coord, std::move(t.rest));
            if (feet != crushed.end()) {
                rubble.push_back(std::move(*feet));
                feet->min.y = INT32_MIN; // done
            }
            continue;
        }
        // Something else of it changed meanwhile.
        std::vector<voxel::VoxelCoord> mine;
        const voxel::VoxelCoord o = voxel::ChunkOrigin(t.coord);
        for (i32 y = 0; y < voxel::kChunkEdge; ++y) {
            for (i32 z = 0; z < voxel::kChunkEdge; ++z) {
                for (i32 x = 0; x < voxel::kChunkEdge; ++x) {
                    if (grid.materials[grid.Index(o.x + x - grid.min.x, o.y + y - grid.min.y, o.z + z - grid.min.z)] != voxel::kAirMaterial) {
                        mine.push_back({o.x + x, o.y + y, o.z + z});
                    }
                }
            }
        }
        world.ClearVoxels(mine, ignore);
        if (feet != crushed.end()) {
            mine.clear();
            for (size_t i = 0; i < feet->materials.size(); ++i) {
                if (feet->materials[i] != voxel::kAirMaterial) {
                    const i32 at = static_cast<i32>(i);
                    mine.push_back({o.x + at % voxel::kChunkEdge, o.y + at / (voxel::kChunkEdge * voxel::kChunkEdge), o.z + at / voxel::kChunkEdge % voxel::kChunkEdge});
                }
            }
            world.ClearVoxels(mine, [&](voxel::ChunkCoord, std::vector<voxel::MaterialId>&& materials, u32 count) {
                rubble.push_back({.min = o, .size = {voxel::kChunkEdge, voxel::kChunkEdge, voxel::kChunkEdge}, .materials = std::move(materials), .voxelCount = count});
            });
        }
    }
    return rubble;
}

bool StillThere(const voxel::VoxelWorld& world, const voxel::DetachedCluster& grid, const ChunkVersions& versions) {
    bool there = true;
    ForEachChunkOf(grid, [&](voxel::ChunkCoord coord, const voxel::VoxelCoord& first, const voxel::VoxelCoord& last) {
        if (!there) {
            return;
        }
        if (const auto it = versions.find(coord); it != versions.end() && it->second == world.Version(coord)) {
            return;
        }
        const voxel::Chunk* chunk = world.FindChunk(coord);
        for (i32 y = first.y; y <= last.y; ++y) {
            for (i32 z = first.z; z <= last.z; ++z) {
                for (i32 x = first.x; x <= last.x; ++x) {
                    const voxel::MaterialId m = grid.materials[grid.Index(x, y, z)];
                    if (m != voxel::kAirMaterial &&
                        (!chunk || chunk->Get(voxel::LocalOf({grid.min.x + x, grid.min.y + y, grid.min.z + z})).material != m)) {
                        there = false;
                        return;
                    }
                }
            }
        }
    });
    return there;
}

SharedChunks ShareChunksOf(const voxel::VoxelWorld& world, const voxel::DetachedCluster& grid) {
    SharedChunks chunks;
    ForEachChunkOf(grid, [&](voxel::ChunkCoord coord, const voxel::VoxelCoord&, const voxel::VoxelCoord&) {
        chunks.emplace(coord, world.ShareChunk(coord));
    });
    return chunks;
}

voxel::DetachedCluster WhatIsLeft(const SharedChunks& world, const voxel::DetachedCluster& grid) {
    voxel::DetachedCluster left;
    left.min = grid.min;
    left.size = grid.size;
    left.materials.assign(grid.materials.size(), voxel::kAirMaterial);
    ForEachChunkOf(grid, [&](voxel::ChunkCoord coord, const voxel::VoxelCoord& first, const voxel::VoxelCoord& last) {
        const voxel::Chunk* chunk = world.at(coord).get();
        for (i32 y = first.y; chunk && y <= last.y; ++y) {
            for (i32 z = first.z; z <= last.z; ++z) {
                for (i32 x = first.x; x <= last.x; ++x) {
                    const size_t i = grid.Index(x, y, z);
                    if (grid.materials[i] == voxel::kAirMaterial) {
                        continue;
                    }
                    const voxel::Voxel now = chunk->Get(voxel::LocalOf({grid.min.x + x, grid.min.y + y, grid.min.z + z}));
                    if (now.IsSolid()) {
                        left.materials[i] = now.material;
                        ++left.voxelCount;
                    }
                }
            }
        }
    });
    return left;
}

struct StructureChecks::Task : StructureCheck {
    interop::StructureSnapshot snapshot;
    std::vector<interop::StructureDamage> damage;
    interop::StructureSettings settings;
    voxel::MaterialRegistry materials; // copy: the editor may change the live table meanwhile
};

StructureChecks::StructureChecks(const voxel::VoxelWorld& world, std::function<bool(voxel::ChunkCoord)> isLoaded, jobs::JobSystem& jobs,
                                 std::unique_ptr<interop::StructureAnalyzer> analyzer,
                                 std::shared_ptr<interop::StructureBlockCache> cache, Depth depth)
    : m_world(world), m_isLoaded(std::move(isLoaded)), m_jobs(jobs), m_analyzer(std::move(analyzer)), m_cache(std::move(cache)),
      m_depth(depth) {}

StructureChecks::~StructureChecks() {
    if (m_state == State::Analysing) {
        m_jobs.Wait(m_job); // it uses the analyzer
    }
}

void StructureChecks::Repeat(const StructureCheck& check) {
    m_pending.insert(m_pending.begin(), check.events.begin(), check.events.end());
}

void StructureChecks::NoteBuilt() {
    if (m_task) {
        m_task->built = true;
    }
}

void StructureChecks::NoteRubble(voxel::ChunkCoord chunk) {
    if (m_task) {
        m_task->rubble.insert(chunk);
    }
}

void StructureChecks::Clear() {
    m_pending.clear();
    m_dropped = m_state != State::Idle;
}

void StructureChecks::Finish() {
    // The job may still read the task for a moment; and it is large, so it is freed over there.
    m_jobs.Submit([done = std::move(m_task)] {});
    m_task.reset();
    m_state = State::Idle;
    m_dropped = false;
}

StructureCheck* StructureChecks::Update(const Setup& setup) {
    if (m_state == State::Analysing && m_job.IsComplete()) {
        m_state = State::Applying;
    }
    if (m_dropped && (m_state == State::Applying || m_state == State::Capturing)) {
        Finish();
    }
    if (m_state == State::Applying) {
        return m_task.get();
    }
    if (m_state == State::Idle && setup.mayStart && !m_pending.empty()) {
        Begin(setup);
    }
    if (m_state == State::Capturing) {
        Capture(setup);
    }
    return nullptr;
}

void StructureChecks::Begin(const Setup& setup) {
    auto task = std::make_shared<Task>();
    f64 lo[2] = {1e300, 1e300}, hi[2] = {-1e300, -1e300};
    std::erase_if(m_pending, [&](const destruction::DestructionEvent& e) {
        const f64 r = static_cast<f64>(e.radius) + 2.0;
        const f64 nlo[2] = {std::min(lo[0], e.center[0] - r), std::min(lo[1], e.center[2] - r)};
        const f64 nhi[2] = {std::max(hi[0], e.center[0] + r), std::max(hi[1], e.center[2] + r)};
        const f64 span = std::max(nhi[0] - nlo[0], nhi[1] - nlo[1]) + 2.0 * kRegionMarginVoxels;
        if (!task->events.empty() && span > kMaxRegionChunks * voxel::kChunkEdge) {
            return false; // too far away: next time
        }
        std::copy(nlo, nlo + 2, lo);
        std::copy(nhi, nhi + 2, hi);
        task->events.push_back(e);
        task->damage.push_back({{e.center[0], e.center[1], e.center[2]}, r});
        return true;
    });

    const auto chunkOf = [](f64 v) { return static_cast<i32>(std::floor(v / voxel::kChunkEdge)); };
    const voxel::ChunkCoord minChunk{chunkOf(lo[0] - kRegionMarginVoxels), setup.minChunkY, chunkOf(lo[1] - kRegionMarginVoxels)};
    const std::array<i32, 3> count{std::min(chunkOf(hi[0] + kRegionMarginVoxels) - minChunk.x + 1, kMaxRegionChunks),
                                   setup.maxChunkY - setup.minChunkY,
                                   std::min(chunkOf(hi[1] + kRegionMarginVoxels) - minChunk.z + 1, kMaxRegionChunks)};
    // Above the loaded band is open sky; unloaded chunks inside the region are unknown.
    task->snapshot = interop::StructureSnapshot::Begin(minChunk, count, true);
    task->settings = {.groundY = setup.minChunkY * voxel::kChunkEdge + 16,
                      .maxClusterVoxels = 2'000'000,
                      .maxStructureVoxels = m_depth == Depth::Everything ? 1'000'000u : 0u};
    task->materials = *setup.materials;
    m_task = std::move(task);
    m_state = State::Capturing;
}

void StructureChecks::Capture(const Setup& setup) {
    const Stopwatch clock;
    const bool done = m_task->snapshot.Continue(m_world, m_isLoaded, kCaptureSeconds);
    m_task->captureMs += clock.Elapsed() * 1000.0;
    if (!done) {
        return;
    }
    m_state = State::Analysing;
    m_job = m_jobs.Submit(
        [task = m_task, analyzer = m_analyzer.get(), cache = m_cache, classes = setup.classes] {
            task->chunks = static_cast<u32>(task->snapshot.unknown.size());
            task->result = analyzer->Analyze(task->snapshot, *classes, task->settings, task->damage, cache.get());
            if (!task->result) {
                return;
            }
            const Stopwatch prepareClock;
            task->parts.resize(task->result->clusters.size());
            for (size_t i = 0; i < task->result->clusters.size(); ++i) {
                const interop::StructureCluster& c = task->result->clusters[i];
                if (StructureCheck::IsLoose(c)) {
                    task->loose.insert(task->loose.end(), c.voxels.begin(), c.voxels.end());
                    continue;
                }
                voxel::DetachedCluster grid;
                grid.min = c.min;
                grid.size = c.size;
                grid.materials.assign(static_cast<size_t>(c.size[0]) * c.size[1] * c.size[2], voxel::kAirMaterial);
                for (const voxel::VoxelCoord& v : c.voxels) {
                    grid.materials[grid.Index(v.x - c.min.x, v.y - c.min.y, v.z - c.min.z)] = task->snapshot.MaterialAt(v);
                }
                grid.voxelCount = c.voxels.size();
                task->parts[i] = PreparePart(std::move(grid), task->materials);
            }
            SortByChunk(task->loose);
            task->captured.insert(task->snapshot.versions.begin(), task->snapshot.versions.end());
            task->snapshot.chunks = {}; // edits do not have to copy them any longer
            task->prepareMs = prepareClock.Elapsed() * 1000.0;
        },
        {}, jobs::JobPriority::High);
}

} // namespace nova
