#pragma once

#include <array>
#include <optional>

#include "Core/Types.h"
#include "Voxel/Coordinates.h"
#include "Voxel/Voxel.h"

namespace nova::voxel {

class VoxelWorld;
struct DetachedCluster;

// Positions in "voxel space": world meters divided by the voxel size, so voxel (x, y, z)
// covers [x, x+1) x [y, y+1) x [z, z+1). Double precision keeps rays exact far from the origin.
using VoxelSpacePoint = std::array<f64, 3>;

struct RayHit {
    VoxelCoord voxel;             // the solid voxel that was hit
    std::array<i32, 3> normal{};  // face entered through, pointing back toward the ray (0,0,0 if the ray started inside)
    f64 distance = 0.0;           // along the ray, in voxels
    Voxel value;                  // the voxel's content
    VoxelSpacePoint point{};      // exact hit position
};

// Walks the voxel grid along the ray (Amanatides & Woo DDA), visiting every voxel the ray
// touches in order, and returns the first solid one within maxDistance voxels.
// `direction` need not be normalized; distances are measured in units of its length.
[[nodiscard]] std::optional<RayHit> RaycastVoxels(const VoxelWorld& world, const VoxelSpacePoint& origin,
                                                  const VoxelSpacePoint& direction, f64 maxDistance);

// The same through the grid of a loose piece, in its local coordinates (its `min` is ignored).
[[nodiscard]] std::optional<RayHit> RaycastPiece(const DetachedCluster& piece, const VoxelSpacePoint& origin,
                                                 const VoxelSpacePoint& direction, f64 maxDistance);

} // namespace nova::voxel
