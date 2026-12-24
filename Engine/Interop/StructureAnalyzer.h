#pragma once

#include <array>
#include <memory>
#include <mutex>
#include <span>
#include <tuple>
#include <unordered_map>
#include <vector>

#include "Core/Time.h"
#include "Core/Error.h"
#include "Core/Types.h"
#include "Voxel/Chunk.h"
#include "Voxel/Coordinates.h"

struct NovaStructureAnalyzer;

namespace nova::voxel {
class MaterialRegistry;
class VoxelWorld;
} // namespace nova::voxel

namespace nova::interop {

// Voxel class per material for the Rust structural analysis (see nova_ffi.h): air 0, natural
// ground 1, structural materials 2.. with their span limits. Unknown material ids count as ground
// (like the C++ analysis, they are never broken).
struct StructureClassTable {
    std::vector<u8> materialClass;   // indexed by MaterialId (65536 entries)
    std::array<u16, 256> maxSpan{};  // per class, voxels
    std::array<f32, 256> density{};  // per class, kg/m^3
    std::array<f32, 256> strength{}; // per class, Pa

    static StructureClassTable FromMaterials(const voxel::MaterialRegistry& materials);
};

// A copy of the chunks around a damaged spot, taken on the main thread (cheap: chunks are
// palette-compressed; uniform terrain chunks are a few bytes) and analysed on a worker thread.
struct StructureSnapshot {
    voxel::ChunkCoord minChunk{};
    std::array<i32, 3> chunkCount{};
    std::vector<std::shared_ptr<const voxel::Chunk>> chunks; // null = air (or unknown, see below)
    std::vector<u8> unknown;                           // 1 = not loaded: content unknown
    u8 openFaces = 0;                                  // NOVA_FACE_* bits
    std::vector<std::pair<voxel::ChunkCoord, u64>> versions; // VoxelWorld::Version at capture

    // Shares chunks [minChunk, minChunk + count). `isKnown(c)` tells loaded chunks from unloaded
    // ones; `openAbove` marks the +y face as open sky.
    template <typename KnownFn>
    static StructureSnapshot Capture(const voxel::VoxelWorld& world, voxel::ChunkCoord minChunk,
                                     std::array<i32, 3> count, bool openAbove, KnownFn&& isKnown);

    // The same in parts: Begin, then Continue until it returns true; each call takes about `seconds`.
    // Voxels may be removed from the world in between: what is found loose then still is.
    static StructureSnapshot Begin(voxel::ChunkCoord minChunk, std::array<i32, 3> count, bool openAbove);
    template <typename KnownFn>
    bool Continue(const voxel::VoxelWorld& world, KnownFn&& isKnown, f64 seconds);
    size_t next = 0; // chunk Continue goes on with

    [[nodiscard]] size_t Index(i32 x, i32 y, i32 z) const {
        return static_cast<size_t>(x + chunkCount[0] * (z + chunkCount[2] * y));
    }

    // Material of a voxel in the snapshot (air outside it or in air / unknown chunks).
    [[nodiscard]] voxel::MaterialId MaterialAt(voxel::VoxelCoord v) const {
        const voxel::ChunkCoord c = voxel::ChunkOf(v);
        const i32 x = c.x - minChunk.x, y = c.y - minChunk.y, z = c.z - minChunk.z;
        if (x < 0 || y < 0 || z < 0 || x >= chunkCount[0] || y >= chunkCount[1] || z >= chunkCount[2]) {
            return voxel::kAirMaterial;
        }
        const voxel::Chunk* chunk = chunks[Index(x, y, z)].get();
        return chunk ? chunk->Get(voxel::LocalOf(v)).material : voxel::kAirMaterial;
    }
};

struct StructureDamage {
    std::array<f64, 3> center{}; // world voxel space
    f64 radius = 0.0;            // voxels
};

struct StructureSettings {
    i32 groundY = -48;
    u64 maxClusterVoxels = 150'000;
    u64 maxStructureVoxels = 300'000; // 0: only look for what is cut loose, which is much quicker
    bool checkLoads = true; // also find parts too heavy for the cross-section left under them
};

struct StructureCluster {
    enum class Kind : u8 {
        Detached,     // cut loose
        Overstressed, // reaches too far from its supports
        Overloaded,   // too heavy for what was left under it
        Crushed,      // the thin layer crushed under an overloaded part
    };
    Kind kind = Kind::Detached;
    voxel::VoxelCoord min{};
    std::array<i32, 3> size{};
    std::vector<voxel::VoxelCoord> voxels;
};

struct StructureResult {
    std::vector<StructureCluster> clusters;
    u64 seeds = 0;
    u64 connectivityVoxels = 0;
    u64 structureVoxels = 0;
    f64 decodeMs = 0.0;  // chunks -> voxel classes (C++)
    f64 analyzeMs = 0.0; // Rust analysis
};

// Voxel classes of chunks, kept between analyses: nearly all chunks around a new hole are what they
// were at the last look. Known by their version (VoxelWorld::Version), so one cache serves one world and
// one class table. Any thread.
class StructureBlockCache {
public:
    using Block = std::shared_ptr<const std::vector<u8>>;

    // One block per entry of `chunks`, null where it is not known.
    [[nodiscard]] std::vector<Block> Find(std::span<const std::pair<voxel::ChunkCoord, u64>> chunks);
    void Store(std::span<const std::tuple<voxel::ChunkCoord, u64, Block>> blocks);
    void Clear();
    [[nodiscard]] size_t Size() const;

    static constexpr size_t kMaxBlocks = 6000; // 32 KiB each; beyond that, blocks of older looks are dropped

private:
    struct Entry {
        u64 version = 0;
        u64 lastLook = 0;
        Block block;
    };
    mutable std::mutex m_mutex;
    std::unordered_map<voxel::ChunkCoord, Entry, voxel::ChunkCoordHash> m_blocks;
    u64 m_look = 0;
};

// RAII owner of a Rust structure analyzer (nova_structure_*). One thread at a time; it keeps its
// scratch memory between analyses.
class StructureAnalyzer {
public:
    static Result<std::unique_ptr<StructureAnalyzer>> Create();
    ~StructureAnalyzer();

    StructureAnalyzer(const StructureAnalyzer&) = delete;
    StructureAnalyzer& operator=(const StructureAnalyzer&) = delete;

    Result<StructureResult> Analyze(const StructureSnapshot& snapshot, const StructureClassTable& classes,
                                    const StructureSettings& settings, std::span<const StructureDamage> damage,
                                    StructureBlockCache* cache = nullptr);

private:
    explicit StructureAnalyzer(NovaStructureAnalyzer* handle) : m_handle(handle) {}

    NovaStructureAnalyzer* m_handle; // owned; released with nova_structure_destroy
};

} // namespace nova::interop

#include "Voxel/VoxelWorld.h"

inline nova::interop::StructureSnapshot nova::interop::StructureSnapshot::Begin(voxel::ChunkCoord minChunk,
                                                                                std::array<i32, 3> count, bool openAbove) {
    StructureSnapshot s;
    s.minChunk = minChunk;
    s.chunkCount = count;
    const size_t total = static_cast<size_t>(count[0]) * count[1] * count[2];
    s.chunks.resize(total);
    s.unknown.assign(total, 0);
    s.versions.reserve(total);
    s.openFaces = openAbove ? 0x04u : 0u; // NOVA_FACE_POS_Y
    return s;
}

template <typename KnownFn>
bool nova::interop::StructureSnapshot::Continue(const voxel::VoxelWorld& world, KnownFn&& isKnown, f64 seconds) {
    const Stopwatch clock;
    for (u32 done = 1; next < chunks.size(); ++next, ++done) {
        if (done % 64 == 0 && clock.Elapsed() > seconds) {
            return false;
        }
        const size_t row = next / static_cast<size_t>(chunkCount[0]);
        const voxel::ChunkCoord c{minChunk.x + static_cast<i32>(next % static_cast<size_t>(chunkCount[0])),
                                  minChunk.y + static_cast<i32>(row / static_cast<size_t>(chunkCount[2])),
                                  minChunk.z + static_cast<i32>(row % static_cast<size_t>(chunkCount[2]))};
        if (!isKnown(c)) {
            unknown[next] = 1;
            continue;
        }
        chunks[next] = world.ShareChunk(c);
        versions.emplace_back(c, world.Version(c));
    }
    return true;
}

template <typename KnownFn>
nova::interop::StructureSnapshot nova::interop::StructureSnapshot::Capture(const voxel::VoxelWorld& world,
                                                                           voxel::ChunkCoord minChunk,
                                                                           std::array<i32, 3> count, bool openAbove,
                                                                           KnownFn&& isKnown) {
    StructureSnapshot s = Begin(minChunk, count, openAbove);
    s.Continue(world, isKnown, 1e300);
    return s;
}
