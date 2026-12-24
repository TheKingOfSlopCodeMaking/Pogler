#pragma once

#include <array>
#include <span>
#include <vector>

#include "Core/Types.h"
#include "Voxel/ChunkMesher.h"
#include "Voxel/Materials.h"

namespace nova::voxel {

// Coarse description of a chunk for indirect light: cells of 4^3 voxels (10 cm).
inline constexpr i32 kLightCellVoxels = 4;
inline constexpr i32 kLightCellsPerChunk = kChunkEdge / kLightCellVoxels; // 8
inline constexpr size_t kLightCellCount = size_t{kLightCellsPerChunk} * kLightCellsPerChunk * kLightCellsPerChunk;

struct ChunkLightCells {
    // Order x + 8 * (z + 8 * y).
    // albedo: RGBA8, square root of the mean linear color of the solid voxels; alpha = how much of
    //         the cell's cross-section is solid (seen along the axis where it covers most).
    std::array<u32, kLightCellCount> albedo{};
    // emission: linear light given off (mean over the solid voxels), shared-exponent RGB9E5.
    std::array<u32, kLightCellCount> emission{};
    bool empty = true;
    bool glows = false; // some emission is not 0
};

// What indirect light needs to know of a material.
struct LightMaterial {
    LinearColor color;
    f32 emissive = 0.0f;
};

void BuildLightCells(const ChunkNeighborhood& neighborhood, std::span<const LightMaterial> materials, ChunkLightCells& out);

// RGB9E5 as DXGI_FORMAT_R9G9B9E5_SHAREDEXP stores it.
[[nodiscard]] u32 PackSharedExponent(const LinearColor& c);
[[nodiscard]] LinearColor UnpackSharedExponent(u32 v);

// The same at a quarter of the resolution, for light far away: 4^3 chunks share one ChunkLightCells
// with cells of 16^3 voxels (40 cm).
inline constexpr i32 kCoarseLightChunks = 4;
// The glowing cells of one block of cells, as a single lamp.
struct GlowBlock {
    std::array<f32, 3> center{};   // of the glowing cells' bounds; cells, from the chunk's corner
    std::array<f32, 3> halfSize{};
    std::array<f32, 3> area{};     // cells^2 seen along x, y, z
    LinearColor emission;          // mean light given off
    bool operator==(const GlowBlock&) const = default;
};
// One entry per block of `edge`^3 cells (a divisor of 8) that glows.
[[nodiscard]] std::vector<GlowBlock> FindGlow(const ChunkLightCells& cells, i32 edge);

// Writes the 2^3 cells of one chunk (at `part`, 0..3 per axis; null = air) into `out`.
void CoarsenLightCells(const ChunkLightCells* cells, const std::array<i32, 3>& part, ChunkLightCells& out);

} // namespace nova::voxel
