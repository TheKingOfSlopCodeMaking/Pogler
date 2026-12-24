#pragma once

#include <array>
#include <bit>
#include <cstddef>

#include "Core/Types.h"
#include "Voxel/VoxelConstants.h"

namespace nova::voxel {

// Integer division and modulo rounding toward negative infinity, so voxel -1 belongs to chunk
// -1 (local 31) rather than chunk 0.
[[nodiscard]] constexpr i32 FloorDiv(i32 a, i32 b) {
    const i32 q = a / b;
    const i32 r = a % b;
    return (r != 0 && ((r < 0) != (b < 0))) ? q - 1 : q;
}

[[nodiscard]] constexpr i32 FloorMod(i32 a, i32 b) {
    const i32 r = a % b;
    return (r != 0 && ((r < 0) != (b < 0))) ? r + b : r;
}

// Global voxel coordinate (one unit = one voxel = 2.5 cm).
struct VoxelCoord {
    i32 x = 0;
    i32 y = 0;
    i32 z = 0;
    constexpr bool operator==(const VoxelCoord&) const = default;
};

// Chunk coordinate (one unit = kChunkEdge voxels).
struct ChunkCoord {
    i32 x = 0;
    i32 y = 0;
    i32 z = 0;
    constexpr bool operator==(const ChunkCoord&) const = default;
    constexpr ChunkCoord operator+(const ChunkCoord& o) const { return {x + o.x, y + o.y, z + o.z}; }
};

// Voxel coordinate inside a chunk, each component in [0, kChunkEdge).
struct LocalCoord {
    i32 x = 0;
    i32 y = 0;
    i32 z = 0;
    constexpr bool operator==(const LocalCoord&) const = default;
};

// Called for every voxel lookup, so a shift and a mask (floor semantics, like FloorDiv/FloorMod).
static_assert((kChunkEdge & (kChunkEdge - 1)) == 0, "chunk edge must be a power of two");
inline constexpr i32 kChunkShift = std::countr_zero(static_cast<u32>(kChunkEdge));

[[nodiscard]] constexpr ChunkCoord ChunkOf(VoxelCoord v) {
    return {v.x >> kChunkShift, v.y >> kChunkShift, v.z >> kChunkShift};
}

[[nodiscard]] constexpr LocalCoord LocalOf(VoxelCoord v) {
    return {v.x & (kChunkEdge - 1), v.y & (kChunkEdge - 1), v.z & (kChunkEdge - 1)};
}

// Global coordinate of the chunk's minimum voxel.
[[nodiscard]] constexpr VoxelCoord ChunkOrigin(ChunkCoord c) {
    return {c.x * kChunkEdge, c.y * kChunkEdge, c.z * kChunkEdge};
}

[[nodiscard]] constexpr VoxelCoord ToGlobal(ChunkCoord c, LocalCoord l) {
    const VoxelCoord o = ChunkOrigin(c);
    return {o.x + l.x, o.y + l.y, o.z + l.z};
}

struct ChunkCoordHash {
    [[nodiscard]] size_t operator()(const ChunkCoord& c) const noexcept {
        // Large odd multipliers spread neighbouring coordinates across buckets.
        u64 h = static_cast<u64>(static_cast<u32>(c.x)) * 0x9E3779B97F4A7C15ull;
        h ^= static_cast<u64>(static_cast<u32>(c.y)) * 0xC2B2AE3D27D4EB4Full + (h << 6) + (h >> 2);
        h ^= static_cast<u64>(static_cast<u32>(c.z)) * 0x165667B19E3779F9ull + (h << 6) + (h >> 2);
        return static_cast<size_t>(h);
    }
};

// The six face directions. The order is shared with the HLSL normal table in
// Shaders/HLSL/VoxelChunk.hlsl and with the vertex packing in ChunkMesher.h.
enum class Face : u8 { PosX = 0, NegX = 1, PosY = 2, NegY = 3, PosZ = 4, NegZ = 5 };
inline constexpr u32 kFaceCount = 6;

inline constexpr std::array<std::array<i32, 3>, kFaceCount> kFaceNormals = {{
    {1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1},
}};

inline constexpr std::array<ChunkCoord, kFaceCount> kFaceNeighbors = {{
    {1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1},
}};

} // namespace nova::voxel
