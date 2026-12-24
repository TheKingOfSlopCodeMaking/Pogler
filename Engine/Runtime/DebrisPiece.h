#pragma once

#include <DirectXMath.h>

#include <memory>
#include <span>
#include <utility>
#include <vector>

#include "Core/Types.h"
#include "Physics/PhysicsWorld.h"
#include "Voxel/ChunkMesher.h"
#include "Voxel/Connectivity.h"

namespace nova::voxel {
class MaterialRegistry;
} // namespace nova::voxel

namespace nova {

// Render meshes of a small voxel grid, per chunk of it.
using ObjectMeshes = std::vector<std::pair<voxel::ChunkCoord, voxel::ChunkMeshData>>;
[[nodiscard]] ObjectMeshes MeshGrid(const voxel::DetachedCluster& grid);

// Everything about a new piece of debris that does not touch engine state. Worker jobs make it, so the
// main thread only creates the body and uploads the meshes.
struct PreparedPiece {
    std::shared_ptr<voxel::DetachedCluster> grid;
    std::vector<physics::BoxDesc> shape;
    f64 strengthSum = 0.0; // over its voxels
    f32 mass = 0.0f;       // kg, of its voxels
    ObjectMeshes meshes;
    u64 renderId = 0; // not 0: its meshes were sent to the renderer under this number
    std::vector<DirectX::XMFLOAT3> buoyancySamples;
    f32 volumePerSample = 0.0f;
};
// `cellMass`: kg of every cell of the grid, if that is not simply what its material weighs.
[[nodiscard]] PreparedPiece PreparePiece(voxel::DetachedCluster&& grid, const voxel::MaterialRegistry& materials, std::span<const f32> cellMass = {});

} // namespace nova
