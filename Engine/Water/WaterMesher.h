#pragma once

#include <array>
#include <vector>

#include "Core/Types.h"
#include "Voxel/Coordinates.h"

namespace nova::water {

class WaterSimulation;

// 16 bytes: position in voxels relative to the tile's origin (chunk column, y = 0) and packed looks:
//   surfaces: bits 0-7 normal x, 8-15 normal z (signed, / 127; y follows, always up),
//             16-22 depth of the water (/ 16 voxels, full scale 127), 23-29 foam (/ 127), 30-31 = 0
//   sides and undersides: the same with 30-31 = 1 (the normal lies in the x/z plane; 0/0 = down)
//   droplets: position = center, bits 0-1 corner, 8-15 radius (/ 32 voxels), 30-31 = 2
struct WaterVertex {
    f32 x = 0.0f;
    f32 y = 0.0f;
    f32 z = 0.0f;
    u32 packed = 0;
};
static_assert(sizeof(WaterVertex) == 16);

struct WaterMeshData {
    std::vector<WaterVertex> vertices; // 4 per quad, same quad index pattern as chunk meshes
    std::array<f32, 3> boundsMin{0, 0, 0};
    std::array<f32, 3> boundsMax{0, 0, 0};

    [[nodiscard]] bool IsEmpty() const { return vertices.empty(); }
    [[nodiscard]] u32 QuadCount() const { return static_cast<u32>(vertices.size() / 4); }
};

// Builds what is visible of one tile's water: a smooth surface (heights shared at the corners of
// neighbouring columns), sides where the water ends in the open, undersides of falling bodies, and
// `droplets` (parcels in the air above this tile, indices into WaterSimulation::Parcels()).
// At most maxQuads quads; the rest is dropped.
void MeshWaterTile(const WaterSimulation& water, voxel::ChunkCoord column, const std::vector<u32>& droplets, u32 maxQuads,
                   WaterMeshData& out);

} // namespace nova::water
