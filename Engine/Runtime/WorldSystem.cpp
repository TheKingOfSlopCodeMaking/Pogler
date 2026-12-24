#include "Runtime/WorldSystem.h"

#include <algorithm>
#include <cmath>

#include "Core/Assert.h"
#include "Core/Log.h"
#include "Renderer/Renderer.h"
#include "Voxel/ChunkStore.h"
#include "Voxel/VoxelWorld.h"

using namespace DirectX;

namespace nova {
namespace {

f32 DistanceSqToChunk(voxel::ChunkCoord c, const XMFLOAT3& p) {
    const f32 half = voxel::kChunkWorldSize * 0.5f;
    const f32 dx = static_cast<f32>(c.x) * voxel::kChunkWorldSize + half - p.x;
    const f32 dy = static_cast<f32>(c.y) * voxel::kChunkWorldSize + half - p.y;
    const f32 dz = static_cast<f32>(c.z) * voxel::kChunkWorldSize + half - p.z;
    return dx * dx + dy * dy + dz * dz;
}

// Glowing materials light their surroundings this much more than they look bright themselves:
// a lamp strong enough to light a room would otherwise be a white blot on screen.
constexpr f32 kGlowPower = 5.0f;

voxel::ChunkCoord ChunkAt(const XMFLOAT3& p) {
    auto axis = [](f32 meters) {
        return static_cast<i32>(std::floor(static_cast<f64>(meters) / static_cast<f64>(voxel::kChunkWorldSize)));
    };
    return {axis(p.x), axis(p.y), axis(p.z)};
}

} // namespace

WorldSystem::WorldSystem(voxel::VoxelWorld& world, Renderer& renderer, jobs::JobSystem& jobs)
    : m_world(world), m_renderer(renderer), m_jobs(jobs), m_maxInFlightPerKind(std::max(2u, jobs.WorkerCount() * 24)) {}

WorldSystem::~WorldSystem() {
    for (const auto& task : m_generationTasks) {
        m_jobs.Wait(task->handle);
    }
    for (const auto& task : m_meshTasks) {
        m_jobs.Wait(task->handle);
    }
}

void WorldSystem::Start(ChunkGenerator generator, const StreamingSettings& settings, voxel::ChunkStore* store) {
    NOVA_VERIFY(static_cast<bool>(generator), "WorldSystem needs a chunk generator");
    m_generator = std::move(generator);
    m_store = store;
    m_settings = settings;
    m_center.reset();
    m_generated.Reset(settings.area);
    if (settings.area) {
        size_t chunks = 0;
        settings.area->ForEachContent([&](const voxel::ChunkCoord&) { ++chunks; });
        m_world.Reserve(chunks + chunks / 8);
    }
    m_loadClock.Reset();
    m_initialLoadReported = false;
    const f32 radiusMeters = static_cast<f32>(settings.radiusChunks) * voxel::kChunkWorldSize;
    NOVA_LOG_INFO("World streaming: radius {} chunks ({:.1f} m), chunk Y [{}, {}), {} jobs in flight per kind",
                  settings.radiusChunks, radiusMeters, settings.minChunkY, settings.maxChunkY, m_maxInFlightPerKind);
}

ChunkArea::ChunkArea(voxel::ChunkCoord min, voxel::ChunkCoord max) : m_min(min), m_max(max) {
    NOVA_ASSERT(min.x < max.x && min.y < max.y && min.z < max.z);
    m_content.resize((static_cast<size_t>(max.x - min.x) * static_cast<size_t>(max.y - min.y) * static_cast<size_t>(max.z - min.z) + 63) / 64);
}

void ChunkArea::MarkContent(voxel::ChunkCoord min, voxel::ChunkCoord max) {
    for (i32 y = std::max(min.y, m_min.y); y < std::min(max.y, m_max.y); ++y) {
        for (i32 z = std::max(min.z, m_min.z); z < std::min(max.z, m_max.z); ++z) {
            for (i32 x = std::max(min.x, m_min.x); x < std::min(max.x, m_max.x); ++x) {
                m_content[Index({x, y, z}) / 64] |= u64{1} << (Index({x, y, z}) % 64);
            }
        }
    }
}

void WorldSystem::SetMaterials(const voxel::MaterialRegistry& materials) {
    auto table = std::make_shared<std::vector<voxel::LightMaterial>>();
    table->reserve(materials.Count());
    for (const voxel::MaterialDesc& m : materials.All()) {
        table->push_back({m.baseColor, m.emissive * kGlowPower});
    }
    m_lightMaterials = std::move(table);
}

u8 WorldSystem::LevelAt(f32 distanceSq, u8 now) const {
    if (m_settings.exactMeters <= 0.0f) {
        return 0;
    }
    // Finer as soon as it comes near, coarser only a good deal later: walking to and fro changes nothing.
    const auto level = [&](f32 stretch) {
        f32 reach = m_settings.exactMeters * stretch;
        u8 l = 0;
        for (; l < voxel::kMaxMeshLevel && distanceSq > reach * reach; ++l) {
            reach *= 2.0f;
        }
        return l;
    };
    return std::clamp(now, level(1.25f), level(1.0f));
}

void WorldSystem::SetLevel(voxel::ChunkCoord coord, std::optional<u8> level) {
    const auto known = m_meshedAt.find(coord);
    if (level) {
        if (known != m_meshedAt.end()) {
            m_meshed[known->second].level = *level;
        } else {
            m_meshedAt.emplace(coord, static_cast<u32>(m_meshed.size()));
            m_meshed.push_back({coord, *level});
        }
    } else if (known != m_meshedAt.end()) {
        const u32 at = known->second;
        m_meshed[at] = m_meshed.back(); // the last one takes its place
        m_meshedAt[m_meshed[at].coord] = at;
        m_meshed.pop_back();
        m_meshedAt.erase(coord);
    }
}

bool WorldSystem::IsBuried(voxel::ChunkCoord coord) const {
    const auto solid = [this](voxel::ChunkCoord c) {
        const voxel::Chunk* chunk = m_world.FindChunk(c);
        return chunk && chunk->IsUniform() && !chunk->IsEmpty();
    };
    if (!solid(coord)) {
        return false;
    }
    for (const voxel::ChunkCoord& offset : voxel::kFaceNeighbors) {
        const voxel::ChunkCoord c = coord + offset;
        // Nobody looks at the underside of a world that stays loaded as a whole.
        if (!solid(c) && !(m_settings.area && c.y < m_settings.area->Min().y)) {
            return false;
        }
    }
    return true;
}

bool WorldSystem::IsIdle() const {
    // Before the first Update nothing is queued yet, but nothing is loaded either.
    // Coarser or finer meshes for a camera on the move do not count.
    return m_center && m_columns.empty() && m_generationQueue.empty() && m_meshQueue.empty() && m_generationTasks.empty() && m_meshTasks.size() == m_levelTasks;
}

bool WorldSystem::IsColumnLoaded(f32 x, f32 z, f32 radius) const {
    const auto chunk = [](f32 meters) { return static_cast<i32>(std::floor(meters / voxel::kChunkWorldSize)); };
    for (i32 cz = chunk(z - radius); cz <= chunk(z + radius); ++cz) {
        for (i32 cx = chunk(x - radius); cx <= chunk(x + radius); ++cx) {
            for (i32 cy = m_settings.minChunkY; cy < m_settings.maxChunkY; ++cy) {
                if (!IsLoaded({cx, cy, cz})) {
                    return false;
                }
            }
        }
    }
    return true;
}

bool WorldSystem::InVerticalBand(voxel::ChunkCoord c) const {
    return c.y >= m_settings.minChunkY && c.y < m_settings.maxChunkY;
}

bool WorldSystem::InLoadRange(voxel::ChunkCoord c) const {
    if (m_settings.area) {
        return m_center && m_settings.area->Contains(c);
    }
    if (!m_center || !InVerticalBand(c)) {
        return false;
    }
    const i64 dx = c.x - m_center->x;
    const i64 dz = c.z - m_center->z;
    const i64 r = m_settings.radiusChunks;
    return dx * dx + dz * dz <= r * r;
}

bool WorldSystem::InKeepRange(voxel::ChunkCoord c) const {
    if (m_settings.area) {
        return m_center && m_settings.area->Contains(c);
    }
    if (!m_center || !InVerticalBand(c)) {
        return false;
    }
    const i64 dx = c.x - m_center->x;
    const i64 dz = c.z - m_center->z;
    const i64 r = m_settings.radiusChunks + m_settings.unloadMarginChunks;
    return dx * dx + dz * dz <= r * r;
}

bool WorldSystem::IsSettled(voxel::ChunkCoord coord) const {
    return IsLoaded(coord) || !InLoadRange(coord);
}

bool WorldSystem::IsReadyToMesh(voxel::ChunkCoord coord) const {
    if (!IsSettled(coord)) {
        return false;
    }
    for (const voxel::ChunkCoord& offset : voxel::kFaceNeighbors) {
        if (!IsSettled(coord + offset)) {
            return false;
        }
    }
    return true;
}

void WorldSystem::Update(const XMFLOAT3& cameraPosition, f64 budgetSeconds) {
    if (!m_generator) {
        return;
    }
    Stopwatch clock;

    const voxel::ChunkCoord cameraChunk =
        m_settings.area ? m_settings.area->Min() : m_settings.fixedCenter.value_or(ChunkAt(cameraPosition));
    if (!m_center || cameraChunk.x != m_center->x || cameraChunk.z != m_center->z) {
        UpdateStreaming(cameraChunk);
    }

    CollectFinishedGeneration();
    CollectFinishedMeshing();

    for (const voxel::ChunkCoord& coord : m_world.TakeDirtyChunks()) {
        if (m_meshQueue.insert(coord).second) {
            m_meshCandidates.push_back(coord);
        }
    }

    DispatchGeneration(cameraPosition);
    DispatchMeshing(cameraPosition, clock, budgetSeconds);
    FindLevelChanges(cameraPosition);
    DispatchLevelChanges(cameraPosition);

    m_stats.pendingGeneration = static_cast<u32>(m_generationQueue.size() + m_columns.size());
    m_stats.pendingMeshing = static_cast<u32>(m_meshQueue.size());
    m_stats.generationInFlight = static_cast<u32>(m_generationTasks.size());
    m_stats.meshingInFlight = static_cast<u32>(m_meshTasks.size());
    m_stats.chunksLoaded = static_cast<u32>(m_generated.size());

    if (!m_initialLoadReported && IsIdle()) {
        m_initialLoadReported = true;
        m_stats.loadSeconds = m_loadClock.Elapsed();
        NOVA_LOG_INFO("World ready in {:.2f} s: {} chunk slots, {} chunks stored ({:.1f} MiB voxel data), {} solid "
                      "voxels, {} quads | CPU: generation {:.3f} ms/chunk, greedy meshing {:.3f} ms/chunk, {} workers",
                      m_stats.loadSeconds, m_generated.size(), m_world.ChunkCount(),
                      static_cast<f64>(m_loadedBytes) / (1024.0 * 1024.0), m_loadedSolid,
                      m_stats.quadsMeshed,
                      m_stats.totalGenerateMs / static_cast<f64>(std::max<u64>(m_stats.chunksGenerated, 1)),
                      m_stats.totalMeshMs / static_cast<f64>(std::max<u64>(m_stats.chunksMeshed, 1)),
                      m_jobs.WorkerCount());
    }
}

void WorldSystem::UpdateStreaming(voxel::ChunkCoord cameraChunk) {
    m_center = voxel::ChunkCoord{cameraChunk.x, 0, cameraChunk.z};

    // Unload what fell out of the keep range. RemoveChunk dirties loaded neighbours so they
    // close the new edge.
    std::vector<voxel::ChunkCoord> unload;
    for (const voxel::ChunkCoord& coord : m_generated.Set()) {
        if (!InKeepRange(coord)) {
            unload.push_back(coord);
        }
    }
    for (const voxel::ChunkCoord& coord : unload) {
        if (m_store && m_world.IsModified(coord)) {
            const voxel::Chunk* chunk = m_world.FindChunk(coord);
            m_store->Put(coord, chunk ? *chunk : voxel::Chunk{}); // keep the player's edits
            ++m_stats.editedChunksStashed;
        }
        m_generated.erase(coord);
        m_meshQueue.erase(coord);
        m_world.RemoveChunk(coord);
        m_renderer.RemoveChunkMesh(coord);
        SetLevel(coord, std::nullopt);
        m_renderer.SetChunkLightCells(coord, nullptr);
        ++m_stats.chunksUnloaded;
    }

    // What is in range but missing, by columns: few enough to be sorted quickly.
    m_columns.clear();
    m_generationQueue.clear();
    m_columnsSortedFor.reset();
    if (const ChunkArea* area = m_settings.area.get()) {
        const i32 width = area->Max().x - area->Min().x;
        std::vector<bool> seen(static_cast<size_t>(width) * static_cast<size_t>(area->Max().z - area->Min().z));
        area->ForEachContent([&](const voxel::ChunkCoord& c) {
            const size_t at = static_cast<size_t>(c.x - area->Min().x) + static_cast<size_t>(width) * static_cast<size_t>(c.z - area->Min().z);
            if (!seen[at]) {
                seen[at] = true;
                m_columns.push_back({c.x, c.z});
            }
        });
        return;
    }
    const i32 r = m_settings.radiusChunks;
    for (i32 dz = -r; dz <= r; ++dz) {
        for (i32 dx = -r; dx <= r; ++dx) {
            for (i32 y = m_settings.minChunkY; dx * dx + dz * dz <= r * r && y < m_settings.maxChunkY; ++y) {
                if (const voxel::ChunkCoord c{m_center->x + dx, y, m_center->z + dz}; !m_generated.contains(c) && !m_generating.contains(c)) {
                    m_columns.push_back({c.x, c.z});
                    break;
                }
            }
        }
    }
    // Chunks that waited for one which is out of range now need not wait any longer.
    m_meshCandidates.assign(m_meshQueue.begin(), m_meshQueue.end());
}

void WorldSystem::MarkGenerated(voxel::ChunkCoord coord) {
    m_generated.insert(coord);
    for (const voxel::ChunkCoord& offset : voxel::kFaceNeighbors) {
        if (m_meshQueue.contains(coord + offset)) {
            m_meshCandidates.push_back(coord + offset);
        }
    }
}

void WorldSystem::CollectFinishedGeneration() {
    std::erase_if(m_generationTasks, [this](std::unique_ptr<GenerationTask>& task) {
        if (!task->handle.IsComplete()) {
            return false;
        }
        m_generating.erase(task->coord);
        m_stats.totalGenerateMs += task->milliseconds;
        ++m_stats.chunksGenerated;
        if (!InKeepRange(task->coord)) {
            return true; // the camera moved away while it was generating
        }
        if (task->result) {
            m_loadedSolid += task->solid;
            m_loadedBytes += task->bytes;
            // In an area no neighbour is meshed before this one is there.
            m_world.InsertChunk(task->coord, std::move(task->result), m_settings.area == nullptr);
        }
        MarkGenerated(task->coord);
        return true;
    });
}

void WorldSystem::CollectFinishedMeshing() {
    std::erase_if(m_meshTasks, [this](std::unique_ptr<MeshTask>& task) {
        if (!task->handle.IsComplete()) {
            return false;
        }
        m_meshing.erase(task->coord);
        if (m_meshQueue.contains(task->coord)) {
            m_meshCandidates.push_back(task->coord); // changed again meanwhile
        }
        m_stats.totalMeshMs += task->milliseconds;
        if (task->onlyLevel) {
            --m_levelTasks;
            ++m_stats.levelChanges;
        } else {
            // Also for chunks without a mesh: buried ones still block light.
            const bool lit = IsLoaded(task->coord) && task->lightCells && !task->lightCells->empty;
            m_renderer.SetChunkLightCells(task->coord, lit ? std::move(task->lightCells) : nullptr);
        }
        if (task->result.IsEmpty() || !IsLoaded(task->coord)) {
            m_renderer.RemoveChunkMesh(task->coord); // empty, or unloaded meanwhile
            SetLevel(task->coord, std::nullopt);
        } else {
            m_stats.chunksMeshed += task->onlyLevel ? 0u : 1u;
            m_stats.quadsMeshed += task->onlyLevel ? 0u : task->result.QuadCount();
            m_renderer.UploadChunkMesh(task->coord, std::move(task->result));
            SetLevel(task->coord, task->level);
        }
        m_freeNeighborhoods.push_back(std::move(task->input));
        return true;
    });
}

void WorldSystem::DispatchGeneration(const XMFLOAT3& cameraPosition) {
    if ((m_columns.empty() && m_generationQueue.empty()) || m_generationTasks.size() >= m_maxInFlightPerKind) {
        return;
    }
    // "Nearest first" follows the camera, but not every step of it.
    const voxel::ChunkCoord at = ChunkAt(cameraPosition);
    if (!m_columnsSortedFor || std::abs(at.x - m_columnsSortedFor->x) + std::abs(at.z - m_columnsSortedFor->z) > 8) {
        m_columnsSortedFor = at;
        const auto distance = [&](const std::array<i32, 2>& c) {
            const i64 dx = c[0] - at.x, dz = c[1] - at.z;
            return dx * dx + dz * dz;
        };
        std::ranges::sort(m_columns, [&](const auto& a, const auto& b) { return distance(a) > distance(b); });
    }

    while (m_generationTasks.size() < m_maxInFlightPerKind) {
        if (m_generationQueue.empty()) {
            if (m_columns.empty()) {
                break;
            }
            const std::array<i32, 2> column = m_columns.back();
            m_columns.pop_back();
            for (i32 y = m_settings.minChunkY; y < m_settings.maxChunkY; ++y) {
                const voxel::ChunkCoord c{column[0], y, column[1]};
                if (m_settings.area ? !m_settings.area->MayHaveContent(c) : m_generated.contains(c)) {
                    continue;
                }
                if (!m_settings.area && m_settings.knownEmpty && m_settings.knownEmpty(c)) {
                    MarkGenerated(c);
                } else {
                    m_generationQueue.push_back(c);
                }
            }
            continue;
        }
        const voxel::ChunkCoord coord = m_generationQueue.back();
        m_generationQueue.pop_back();
        if (!InLoadRange(coord) || m_generated.contains(coord) || m_generating.contains(coord)) {
            continue;
        }

        auto task = std::make_unique<GenerationTask>();
        task->coord = coord;
        GenerationTask* raw = task.get(); // stable: the task outlives its job (see destructor)
        ChunkGenerator* generator = &m_generator; // immutable while jobs run
        task->handle = m_jobs.Submit([raw, generator] {
            Stopwatch clock;
            raw->result = (*generator)(raw->coord);
            if (raw->result) {
                raw->solid = raw->result->SolidCount();
                raw->bytes = raw->result->MemoryBytes() + sizeof(voxel::Chunk);
            }
            raw->milliseconds = clock.Elapsed() * 1000.0;
        });
        m_generating.insert(coord);
        m_generationTasks.push_back(std::move(task));
    }
}

void WorldSystem::DispatchMeshing(const XMFLOAT3& cameraPosition, const Stopwatch& clock, f64 budgetSeconds) {
    for (const voxel::ChunkCoord& coord : m_meshCandidates) {
        if (!m_meshQueue.contains(coord)) {
            continue;
        }
        if (!m_generated.contains(coord) && !InLoadRange(coord)) {
            m_meshQueue.erase(coord); // outside the world: nothing to mesh
        } else if (!m_meshing.contains(coord) && IsReadyToMesh(coord)) {
            m_meshReady.push_back(coord);
        }
    }
    m_meshCandidates.clear();
    if ((m_meshReady.empty() && m_meshPicked.empty()) || m_meshTasks.size() >= m_maxInFlightPerKind) {
        return;
    }

    // Nearest first. While a big world loads one pick lasts for several frames; edits are few and picked at once.
    constexpr size_t kPickAhead = 1500;
    if (m_meshPicked.empty() || m_meshReady.size() + m_meshPicked.size() <= kPickAhead) {
        const auto farther = [&](const auto& a, const auto& b) {
            return DistanceSqToChunk(a, cameraPosition) > DistanceSqToChunk(b, cameraPosition);
        };
        const size_t pick = std::min(m_meshReady.size(), kPickAhead);
        const auto cut = m_meshReady.end() - static_cast<std::ptrdiff_t>(pick);
        if (pick < m_meshReady.size()) {
            std::nth_element(m_meshReady.begin(), cut, m_meshReady.end(), farther);
        }
        m_meshPicked.insert(m_meshPicked.end(), cut, m_meshReady.end());
        m_meshReady.erase(cut, m_meshReady.end());
        std::sort(m_meshPicked.begin(), m_meshPicked.end(), farther);
    }

    while (!m_meshPicked.empty() && m_meshTasks.size() < m_maxInFlightPerKind && clock.Elapsed() < budgetSeconds) {
        const voxel::ChunkCoord coord = m_meshPicked.back();
        m_meshPicked.pop_back();
        // Things may have changed since it was picked. If it waits again, something will bring it back.
        if (!m_meshQueue.contains(coord) || m_meshing.contains(coord) || !IsReadyToMesh(coord)) {
            continue;
        }
        m_meshQueue.erase(coord);
        if (IsBuried(coord)) {
            // No light gets there either, so the light volume need not know of it.
            if (m_meshedAt.contains(coord)) {
                m_renderer.RemoveChunkMesh(coord);
                SetLevel(coord, std::nullopt);
            }
            ++m_stats.chunksBuried;
            continue;
        }
        const auto known = m_meshedAt.find(coord);
        SubmitMesh(coord, LevelAt(DistanceSqToChunk(coord, cameraPosition), known != m_meshedAt.end() ? m_meshed[known->second].level : u8{0}), false);
    }
}

void WorldSystem::SubmitMesh(voxel::ChunkCoord coord, u8 level, bool onlyLevel) {
    auto task = std::make_unique<MeshTask>();
    task->coord = coord;
    task->level = level;
    task->onlyLevel = onlyLevel;
    task->input = AcquireNeighborhood();
    task->chunks = voxel::ChunkNeighborhood::Share(m_world, coord); // stays as it is now
    task->lightMaterials = onlyLevel ? nullptr : m_lightMaterials;

    MeshTask* raw = task.get();
    task->handle = m_jobs.Submit(
        [raw] {
            Stopwatch meshClock;
            raw->input->Gather(raw->chunks);
            raw->chunks = {}; // edits do not have to copy them any longer
            voxel::MeshChunkCoarse(*raw->input, raw->level, raw->result);
            if (raw->lightMaterials) {
                raw->lightCells = std::make_shared<voxel::ChunkLightCells>();
                voxel::BuildLightCells(*raw->input, *raw->lightMaterials, *raw->lightCells);
            }
            raw->milliseconds = meshClock.Elapsed() * 1000.0;
        },
        {}, onlyLevel ? jobs::JobPriority::Normal : jobs::JobPriority::High);
    m_meshing.insert(coord);
    m_meshTasks.push_back(std::move(task));
}

void WorldSystem::FindLevelChanges(const XMFLOAT3& cameraPosition) {
    // A part of all meshes every frame; whoever runs is far from any of them again within that time.
    constexpr size_t kPerFrame = 6000;
    for (size_t i = 0; i < std::min(kPerFrame, m_meshed.size()); ++i) {
        m_nextMeshed = m_nextMeshed + 1 < m_meshed.size() ? m_nextMeshed + 1 : 0;
        const Meshed& m = m_meshed[m_nextMeshed];
        if (LevelAt(DistanceSqToChunk(m.coord, cameraPosition), m.level) != m.level && m_levelWanted.insert(m.coord).second) {
            m_levelQueue.push_back(m.coord);
        }
    }
}

void WorldSystem::DispatchLevelChanges(const XMFLOAT3& cameraPosition) {
    // What was built or broken goes first, and only so many at a time: each is also an upload.
    const u32 most = std::max(2u, m_jobs.WorkerCount() * 4);
    if (m_levelQueue.empty() || m_levelTasks >= most || m_meshQueue.size() > 200) {
        return;
    }
    const size_t pick = std::min<size_t>(most - m_levelTasks, m_levelQueue.size());
    std::nth_element(m_levelQueue.begin(), m_levelQueue.end() - static_cast<std::ptrdiff_t>(pick), m_levelQueue.end(),
                     [&](const auto& a, const auto& b) { return DistanceSqToChunk(a, cameraPosition) > DistanceSqToChunk(b, cameraPosition); });
    for (size_t i = 0; i < pick; ++i) {
        const voxel::ChunkCoord coord = m_levelQueue.back();
        m_levelQueue.pop_back();
        m_levelWanted.erase(coord);
        const auto known = m_meshedAt.find(coord);
        if (known == m_meshedAt.end() || m_meshing.contains(coord) || m_meshQueue.contains(coord)) {
            continue; // gone, or about to be meshed anyway
        }
        const u8 now = m_meshed[known->second].level;
        if (const u8 level = LevelAt(DistanceSqToChunk(coord, cameraPosition), now); level != now) {
            ++m_levelTasks;
            SubmitMesh(coord, level, true);
        }
    }
}

std::unique_ptr<voxel::ChunkNeighborhood> WorldSystem::AcquireNeighborhood() {
    if (m_freeNeighborhoods.empty()) {
        return std::make_unique<voxel::ChunkNeighborhood>();
    }
    auto neighborhood = std::move(m_freeNeighborhoods.back());
    m_freeNeighborhoods.pop_back();
    return neighborhood;
}

} // namespace nova
