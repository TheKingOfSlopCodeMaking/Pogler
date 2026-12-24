#pragma once

#include <DirectXMath.h>

#include <array>
#include <bit>
#include <functional>
#include <memory>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "Core/Time.h"
#include "Core/Types.h"
#include "Jobs/JobSystem.h"
#include "Voxel/Chunk.h"
#include "Voxel/ChunkMesher.h"
#include "Voxel/LightCells.h"
#include "Voxel/Coordinates.h"

namespace nova {

class Renderer;

namespace voxel {
class ChunkStore;
class VoxelWorld;
}

// Produces the content of one chunk, or nullptr for all-air. Called on worker threads, so it
// must be thread-safe (pure functions of the coordinate are ideal).
using ChunkGenerator = std::function<std::unique_ptr<voxel::Chunk>(voxel::ChunkCoord)>;

// A box of chunks that stays loaded as a whole, knowing which of them may have content. Large, thin
// places (a bridge of 300 m) are mostly air, which then costs one bit per chunk.
class ChunkArea {
public:
    ChunkArea(voxel::ChunkCoord min, voxel::ChunkCoord max); // max exclusive

    void MarkContent(voxel::ChunkCoord min, voxel::ChunkCoord max); // max exclusive; what lies outside is left out
    [[nodiscard]] bool Contains(voxel::ChunkCoord c) const {
        return c.x >= m_min.x && c.x < m_max.x && c.y >= m_min.y && c.y < m_max.y && c.z >= m_min.z && c.z < m_max.z;
    }
    [[nodiscard]] bool MayHaveContent(voxel::ChunkCoord c) const {
        return Contains(c) && ((m_content[Index(c) / 64] >> (Index(c) % 64)) & 1u) != 0;
    }
    // Quick over the empty ones: a world with room to build in has tens of millions of chunks.
    template <class Fn>
    void ForEachContent(Fn&& fn) const {
        const size_t width = static_cast<size_t>(m_max.x - m_min.x), depth = static_cast<size_t>(m_max.z - m_min.z);
        for (size_t w = 0; w < m_content.size(); ++w) {
            for (u64 bits = m_content[w]; bits != 0; bits &= bits - 1) {
                const size_t i = w * 64 + static_cast<size_t>(std::countr_zero(bits));
                fn(voxel::ChunkCoord{m_min.x + static_cast<i32>(i % width), m_min.y + static_cast<i32>(i / (width * depth)),
                                     m_min.z + static_cast<i32>(i / width % depth)});
            }
        }
    }
    [[nodiscard]] voxel::ChunkCoord Min() const { return m_min; }
    [[nodiscard]] voxel::ChunkCoord Max() const { return m_max; }
    [[nodiscard]] size_t Size() const {
        return static_cast<size_t>(m_max.x - m_min.x) * static_cast<size_t>(m_max.y - m_min.y) * static_cast<size_t>(m_max.z - m_min.z);
    }
    [[nodiscard]] size_t Index(voxel::ChunkCoord c) const { // of a chunk it Contains
        return static_cast<size_t>(c.x - m_min.x) +
               static_cast<size_t>(m_max.x - m_min.x) *
                   (static_cast<size_t>(c.z - m_min.z) + static_cast<size_t>(m_max.z - m_min.z) * static_cast<size_t>(c.y - m_min.y));
    }

private:
    voxel::ChunkCoord m_min, m_max;
    std::vector<u64> m_content; // one bit each
};

// A set of chunks: one bit each within an area, and a hash set where there is none.
class ChunkSlots {
public:
    void Reset(std::shared_ptr<const ChunkArea> area) {
        m_area = std::move(area);
        m_bits.assign(m_area ? (m_area->Size() + 63) / 64 : 0, 0);
        m_set.clear();
        m_count = 0;
    }
    [[nodiscard]] bool contains(voxel::ChunkCoord c) const {
        return m_area ? m_area->Contains(c) && ((m_bits[m_area->Index(c) / 64] >> (m_area->Index(c) % 64)) & 1u) != 0 : m_set.contains(c);
    }
    void insert(voxel::ChunkCoord c) {
        if (!m_area) {
            m_set.insert(c);
        } else if (m_area->Contains(c) && !contains(c)) {
            m_bits[m_area->Index(c) / 64] |= u64{1} << (m_area->Index(c) % 64);
            ++m_count;
        }
    }
    void erase(voxel::ChunkCoord c) { // only without an area: one never shrinks
        m_set.erase(c);
    }
    [[nodiscard]] size_t size() const { return m_area ? m_count : m_set.size(); }
    [[nodiscard]] const std::unordered_set<voxel::ChunkCoord, voxel::ChunkCoordHash>& Set() const { return m_set; }

private:
    std::shared_ptr<const ChunkArea> m_area;
    std::vector<u64> m_bits;
    std::unordered_set<voxel::ChunkCoord, voxel::ChunkCoordHash> m_set;
    size_t m_count = 0;
};

// Which chunks are kept loaded around the camera.
struct StreamingSettings {
    i32 radiusChunks = 16;      // load chunks whose column is within this distance (XZ circle)
    i32 unloadMarginChunks = 2; // unload only beyond radius + margin (hysteresis)
    i32 minChunkY = -2;         // vertical band of loaded chunks, [min, max)
    i32 maxChunkY = 7;
    // Optional: tells chunks that are certainly all air, which then take no generation job.
    std::function<bool(voxel::ChunkCoord)> knownEmpty;
    // Load around this column instead of the camera (a scene that stays loaded as a whole).
    std::optional<voxel::ChunkCoord> fixedCenter = std::nullopt;
    // Instead of all of the above: exactly this is loaded, wherever the camera is.
    std::shared_ptr<const ChunkArea> area = nullptr;
    // Chunks farther than this (meters) are drawn from cubes of 5 cm, beyond twice that of 10 cm, beyond
    // four times that of 20 cm: about as large on the screen everywhere. 0 = always exact.
    f32 exactMeters = 20.0f;
};

struct WorldSystemStats {
    u32 pendingGeneration = 0; // queued, not started
    u32 pendingMeshing = 0;    // dirty, waiting for neighbours or a free slot
    u32 generationInFlight = 0;
    u32 meshingInFlight = 0;
    u32 chunksLoaded = 0;      // generated chunk slots in range (including all-air ones)
    u64 chunksGenerated = 0;
    u64 chunksUnloaded = 0;
    u64 editedChunksStashed = 0; // modified chunks copied to the ChunkStore when streamed out
    u64 chunksMeshed = 0;
    u64 chunksBuried = 0;      // no face to be seen: took no job
    u64 levelChanges = 0;      // meshed again because the camera moved
    u64 quadsMeshed = 0;
    f64 totalGenerateMs = 0.0; // CPU time summed over workers
    f64 totalMeshMs = 0.0;
    f64 loadSeconds = 0.0;     // wall-clock time of the initial load
};

// Streams the world around the camera: generation and meshing run as jobs, nearest first.
//
// Threading and ownership:
// - The VoxelWorld is touched only on the main thread (in Update()).
// - Generation jobs call the ChunkGenerator and hand back a new Chunk; the main thread inserts
//   it (or drops it if the camera has moved away in the meantime).
// - Meshing jobs get a private ChunkNeighborhood snapshot gathered on the main thread.
// - In-flight work is capped per kind, so the queue keeps following the camera.
//
// A chunk is meshed once it and its six neighbours are "settled": generated, or outside the
// loaded band (treated as air, so the edge of the loaded area gets closing walls; they are
// re-meshed away when the neighbour loads). Unloading a chunk marks its loaded neighbours
// dirty for the same reason.
class WorldSystem {
public:
    WorldSystem(voxel::VoxelWorld& world, Renderer& renderer, jobs::JobSystem& jobs);
    ~WorldSystem(); // waits for in-flight jobs: they write into task objects owned here

    WorldSystem(const WorldSystem&) = delete;
    WorldSystem& operator=(const WorldSystem&) = delete;

    // `store` (optional) receives modified chunks when they stream out, so player edits survive;
    // the generator is expected to consult the same store.
    void Start(ChunkGenerator generator, const StreamingSettings& settings, voxel::ChunkStore* store = nullptr);

    // Colors and glow for indirect light; chunks meshed from now on use them.
    void SetMaterials(const voxel::MaterialRegistry& materials);

    // budgetSeconds bounds main-thread work (gathering mesh inputs, applying results).
    void Update(const DirectX::XMFLOAT3& cameraPosition, f64 budgetSeconds);

    [[nodiscard]] const WorldSystemStats& Stats() const { return m_stats; }
    [[nodiscard]] const StreamingSettings& Settings() const { return m_settings; }
    // Everything around the camera is loaded and meshed (false until the first Update).
    [[nodiscard]] bool IsIdle() const;
    // Whether the chunk slot is currently loaded (generated and in range), even if all-air.
    [[nodiscard]] bool WasGenerated(voxel::ChunkCoord coord) const { return m_generated.contains(coord); }
    [[nodiscard]] bool IsLoaded(voxel::ChunkCoord coord) const {
        return m_generated.contains(coord) || (m_settings.area && m_center && m_settings.area->Contains(coord) && !m_settings.area->MayHaveContent(coord));
    }
    // Nothing in range is left to generate.
    [[nodiscard]] bool IsGenerated() const {
        return m_center && m_columns.empty() && m_generationQueue.empty() && m_generationTasks.empty();
    }
    // Tells, on any thread, chunks that are certainly loaded while IsGenerated().
    [[nodiscard]] std::function<bool(voxel::ChunkCoord)> LoadedArea() const {
        return [center = m_center.value_or(voxel::ChunkCoord{}), r = i64{m_settings.radiusChunks}, area = m_settings.area](voxel::ChunkCoord c) {
            if (area) {
                return area->Contains(c);
            }
            const i64 dx = c.x - center.x, dz = c.z - center.z;
            return dx * dx + dz * dz <= r * r;
        };
    }
    // Whether everything from the bottom to the top of the world is loaded around a point (meters).
    [[nodiscard]] bool IsColumnLoaded(f32 x, f32 z, f32 radius) const;

private:
    struct GenerationTask {
        voxel::ChunkCoord coord;
        jobs::JobHandle handle;
        std::unique_ptr<voxel::Chunk> result;
        u64 solid = 0, bytes = 0; // of the result
        f64 milliseconds = 0.0;
    };
    struct MeshTask {
        voxel::ChunkCoord coord;
        jobs::JobHandle handle;
        std::unique_ptr<voxel::ChunkNeighborhood> input;
        voxel::ChunkNeighborhood::Chunks chunks;
        voxel::ChunkMeshData result;
        u8 level = 0;
        bool onlyLevel = false; // the voxels are the same as in the mesh before
        std::shared_ptr<const std::vector<voxel::LightMaterial>> lightMaterials;
        std::shared_ptr<voxel::ChunkLightCells> lightCells;
        f64 milliseconds = 0.0;
    };

    [[nodiscard]] bool InVerticalBand(voxel::ChunkCoord c) const;
    [[nodiscard]] bool InLoadRange(voxel::ChunkCoord c) const;
    [[nodiscard]] bool InKeepRange(voxel::ChunkCoord c) const;
    [[nodiscard]] bool IsSettled(voxel::ChunkCoord coord) const;
    [[nodiscard]] bool IsReadyToMesh(voxel::ChunkCoord coord) const;

    void UpdateStreaming(voxel::ChunkCoord cameraChunk);
    void MarkGenerated(voxel::ChunkCoord coord);
    void CollectFinishedGeneration();
    void CollectFinishedMeshing();
    void DispatchGeneration(const DirectX::XMFLOAT3& cameraPosition);
    void DispatchMeshing(const DirectX::XMFLOAT3& cameraPosition, const Stopwatch& clock, f64 budgetSeconds);
    void FindLevelChanges(const DirectX::XMFLOAT3& cameraPosition);
    void DispatchLevelChanges(const DirectX::XMFLOAT3& cameraPosition);
    void SubmitMesh(voxel::ChunkCoord coord, u8 level, bool onlyLevel);
    // A chunk all solid between others like it: nothing to draw.
    [[nodiscard]] bool IsBuried(voxel::ChunkCoord coord) const;
    [[nodiscard]] u8 LevelAt(f32 distanceSq, u8 now) const;
    void SetLevel(voxel::ChunkCoord coord, std::optional<u8> level); // of the mesh it has; none without one
    std::unique_ptr<voxel::ChunkNeighborhood> AcquireNeighborhood();

    voxel::VoxelWorld& m_world;
    Renderer& m_renderer;
    jobs::JobSystem& m_jobs;
    u32 m_maxInFlightPerKind;

    ChunkGenerator m_generator;
    voxel::ChunkStore* m_store = nullptr;
    StreamingSettings m_settings;
    std::optional<voxel::ChunkCoord> m_center; // camera chunk the streaming set was built for
    Stopwatch m_loadClock;
    bool m_initialLoadReported = true;

    std::vector<std::array<i32, 2>> m_columns; // x, z of columns of chunks not looked at yet, nearest last
    std::optional<voxel::ChunkCoord> m_columnsSortedFor; // the chunk of the camera at the last sort
    std::vector<voxel::ChunkCoord> m_generationQueue; // of the nearest columns
    ChunkSlots m_generated;
    std::unordered_set<voxel::ChunkCoord, voxel::ChunkCoordHash> m_generating;
    std::unordered_set<voxel::ChunkCoord, voxel::ChunkCoordHash> m_meshQueue;
    // Nobody searches the queue for chunks that can be meshed: a chunk is looked at when it gets into the
    // queue, when a neighbour it waited for was generated, and when its last mesh is done.
    std::vector<voxel::ChunkCoord> m_meshCandidates;
    std::vector<voxel::ChunkCoord> m_meshReady;  // in any order
    std::vector<voxel::ChunkCoord> m_meshPicked; // the nearest of those, nearest last
    std::unordered_set<voxel::ChunkCoord, voxel::ChunkCoordHash> m_meshing;

    // Every chunk with a mesh and how coarse that is, in a list to walk through bit by bit.
    struct Meshed {
        voxel::ChunkCoord coord;
        u8 level = 0;
    };
    std::vector<Meshed> m_meshed;
    std::unordered_map<voxel::ChunkCoord, u32, voxel::ChunkCoordHash> m_meshedAt; // index in m_meshed
    size_t m_nextMeshed = 0;
    std::vector<voxel::ChunkCoord> m_levelQueue; // nearest last
    std::unordered_set<voxel::ChunkCoord, voxel::ChunkCoordHash> m_levelWanted;
    u32 m_levelTasks = 0;


    u64 m_loadedSolid = 0, m_loadedBytes = 0; // of all chunks inserted
    std::vector<std::unique_ptr<GenerationTask>> m_generationTasks;
    std::vector<std::unique_ptr<MeshTask>> m_meshTasks;
    std::vector<std::unique_ptr<voxel::ChunkNeighborhood>> m_freeNeighborhoods; // 78 KiB each, reused

    std::shared_ptr<const std::vector<voxel::LightMaterial>> m_lightMaterials;
    WorldSystemStats m_stats;
};

} // namespace nova
