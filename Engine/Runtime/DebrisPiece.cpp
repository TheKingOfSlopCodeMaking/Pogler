#include "Runtime/DebrisPiece.h"

#include <algorithm>

#include "Voxel/BoxDecomposition.h"
#include "Voxel/Materials.h"
#include "Voxel/VoxelConstants.h"
#include "Voxel/VoxelWorld.h"

namespace nova {
namespace {

constexpr f32 kVoxel = voxel::kDefaultVoxelSize;
constexpr size_t kMaxBuoyancySamples = 64;
// Boxes of a piece's collision shape: more for a larger one. Large collapses have hundreds of pieces in
// touch with one another, and the work grows with the pairs of boxes.
constexpr u64 kMinCollisionBoxes = 6;
constexpr u64 kMaxCollisionBoxes = 16;
constexpr u64 kVoxelsPerCollisionBox = 500;
constexpr f32 kCollisionTolerance = 0.12f; // good enough with this much air in the boxes

} // namespace

PreparedPiece PreparePiece(voxel::DetachedCluster&& voxels, const voxel::MaterialRegistry& materials, std::span<const f32> cellMass) {
    PreparedPiece prepared;
    prepared.grid = std::make_shared<voxel::DetachedCluster>(std::move(voxels));
    const voxel::DetachedCluster& grid = *prepared.grid;

    // Collision shape: every voxel is in one of the boxes, and each box weighs what is in it.
    const auto boxes = voxel::CoverWithBoxes(
        grid.materials, grid.size, std::min(kMinCollisionBoxes + grid.voxelCount / kVoxelsPerCollisionBox, kMaxCollisionBoxes),
        kCollisionTolerance);
    prepared.shape.reserve(boxes.size());
    constexpr f32 kCellVolume = kVoxel * kVoxel * kVoxel;
    const auto densityOf = [&](size_t cell) {
        if (!cellMass.empty()) {
            return cellMass[cell] / kCellVolume;
        }
        const voxel::MaterialDesc* material = materials.Find(grid.materials[cell]);
        return material ? material->density : 1500.0f;
    };
    for (const voxel::VoxelBox& b : boxes) {
        f64 density = 0.0; // sum over the voxels
        for (i32 y = b.min[1]; y < b.max[1]; ++y) {
            for (i32 z = b.min[2]; z < b.max[2]; ++z) {
                for (i32 x = b.min[0]; x < b.max[0]; ++x) {
                    if (const size_t cell = grid.Index(x, y, z); grid.materials[cell] != voxel::kAirMaterial) {
                        density += densityOf(cell);
                    }
                }
            }
        }
        prepared.shape.push_back({{(b.min[0] + b.max[0]) * 0.5f * kVoxel, (b.min[1] + b.max[1]) * 0.5f * kVoxel,
                                   (b.min[2] + b.max[2]) * 0.5f * kVoxel},
                                  {(b.max[0] - b.min[0]) * 0.5f * kVoxel, (b.max[1] - b.min[1]) * 0.5f * kVoxel,
                                   (b.max[2] - b.min[2]) * 0.5f * kVoxel},
                                  static_cast<f32>(density / static_cast<f64>(b.Volume()))});
    }
    for (size_t cell = 0; cell < grid.materials.size(); ++cell) {
        if (grid.materials[cell] != voxel::kAirMaterial) {
            const voxel::MaterialDesc* material = materials.Find(grid.materials[cell]);
            prepared.strengthSum += material ? material->strength : 0.5f;
            prepared.mass += material ? densityOf(cell) * kCellVolume : 0.0f;
        }
    }

    prepared.meshes = MeshGrid(grid);

    // Buoyancy samples: every n-th solid voxel center, at most kMaxBuoyancySamples.
    const u64 stride = std::max<u64>(1, (grid.voxelCount + kMaxBuoyancySamples - 1) / kMaxBuoyancySamples);
    u64 solidIndex = 0;
    for (i32 y = 0; y < grid.size[1]; ++y) {
        for (i32 z = 0; z < grid.size[2]; ++z) {
            for (i32 x = 0; x < grid.size[0]; ++x) {
                if (grid.materials[grid.Index(x, y, z)] != voxel::kAirMaterial && (solidIndex++ % stride) == 0) {
                    prepared.buoyancySamples.push_back({(x + 0.5f) * kVoxel, (y + 0.5f) * kVoxel, (z + 0.5f) * kVoxel});
                }
            }
        }
    }
    prepared.volumePerSample = static_cast<f32>(grid.voxelCount) * kVoxel * kVoxel * kVoxel /
                               static_cast<f32>(std::max<size_t>(prepared.buoyancySamples.size(), 1));
    return prepared;
}

// The grid as a small voxel world in local coordinates, meshed per chunk.
ObjectMeshes MeshGrid(const voxel::DetachedCluster& grid) {
    ObjectMeshes meshes;
    voxel::VoxelWorld local;
    const voxel::ChunkCoord last = voxel::ChunkOf({grid.size[0] - 1, grid.size[1] - 1, grid.size[2] - 1});
    std::vector<voxel::MaterialId> buffer(static_cast<size_t>(voxel::kChunkVolume));
    for (i32 cy = 0; cy <= last.y; ++cy) {
        for (i32 cz = 0; cz <= last.z; ++cz) {
            for (i32 cx = 0; cx <= last.x; ++cx) {
                const voxel::VoxelCoord o = voxel::ChunkOrigin({cx, cy, cz});
                bool any = false;
                for (i32 y = 0; y < voxel::kChunkEdge; ++y) {
                    for (i32 z = 0; z < voxel::kChunkEdge; ++z) {
                        for (i32 x = 0; x < voxel::kChunkEdge; ++x) {
                            const i32 gx = o.x + x, gy = o.y + y, gz = o.z + z;
                            voxel::MaterialId m = voxel::kAirMaterial;
                            if (gx < grid.size[0] && gy < grid.size[1] && gz < grid.size[2]) {
                                m = grid.materials[grid.Index(gx, gy, gz)];
                            }
                            buffer[voxel::Chunk::Index(x, y, z)] = m;
                            any |= m != voxel::kAirMaterial;
                        }
                    }
                }
                if (any) {
                    local.InsertChunk({cx, cy, cz}, std::make_unique<voxel::Chunk>(voxel::Chunk::FromMaterials(buffer)));
                }
            }
        }
    }
    voxel::ChunkNeighborhood neighborhood;
    local.ForEachChunk([&](voxel::ChunkCoord coord, const voxel::Chunk&) {
        neighborhood.Gather(local, coord);
        voxel::ChunkMeshData mesh;
        voxel::MeshChunk(neighborhood, voxel::MeshingAlgorithm::Greedy, mesh);
        if (!mesh.IsEmpty()) {
            meshes.emplace_back(coord, std::move(mesh));
        }
    });
    return meshes;
}

} // namespace nova
