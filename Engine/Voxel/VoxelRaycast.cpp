#include "Voxel/VoxelRaycast.h"

#include <cmath>
#include <limits>

#include "Voxel/Connectivity.h"
#include "Voxel/VoxelWorld.h"

namespace nova::voxel {
namespace {

template <typename Sample>
std::optional<RayHit> Walk(Sample&& sample, const VoxelSpacePoint& origin, const VoxelSpacePoint& direction, f64 maxDistance) {
    const f64 length = std::sqrt(direction[0] * direction[0] + direction[1] * direction[1] + direction[2] * direction[2]);
    if (length <= 0.0 || !(maxDistance >= 0.0)) {
        return std::nullopt;
    }
    const VoxelSpacePoint dir{direction[0] / length, direction[1] / length, direction[2] / length};
    constexpr f64 kInf = std::numeric_limits<f64>::infinity();

    std::array<i32, 3> cell{};
    std::array<i32, 3> step{};
    std::array<f64, 3> tMax{};   // distance to the next boundary on each axis
    std::array<f64, 3> tDelta{}; // distance between boundaries on each axis
    for (int a = 0; a < 3; ++a) {
        cell[a] = static_cast<i32>(std::floor(origin[a]));
        if (dir[a] > 0.0) {
            step[a] = 1;
            tDelta[a] = 1.0 / dir[a];
            tMax[a] = (static_cast<f64>(cell[a]) + 1.0 - origin[a]) * tDelta[a];
        } else if (dir[a] < 0.0) {
            step[a] = -1;
            tDelta[a] = -1.0 / dir[a];
            tMax[a] = (origin[a] - static_cast<f64>(cell[a])) * tDelta[a];
        } else {
            step[a] = 0;
            tDelta[a] = kInf;
            tMax[a] = kInf;
        }
    }


    std::array<i32, 3> normal{0, 0, 0};
    f64 t = 0.0;
    while (t <= maxDistance) {
        const VoxelCoord v{cell[0], cell[1], cell[2]};
        const Voxel value = sample(v);
        if (value.IsSolid()) {
            return RayHit{v, normal, t, value,
                          {origin[0] + dir[0] * t, origin[1] + dir[1] * t, origin[2] + dir[2] * t}};
        }
        // Step into the neighbouring cell across the nearest boundary.
        int axis = 0;
        if (tMax[1] < tMax[axis]) axis = 1;
        if (tMax[2] < tMax[axis]) axis = 2;
        t = tMax[axis];
        cell[axis] += step[axis];
        tMax[axis] += tDelta[axis];
        normal = {0, 0, 0};
        normal[axis] = -step[axis];
    }
    return std::nullopt;
}

} // namespace

std::optional<RayHit> RaycastVoxels(const VoxelWorld& world, const VoxelSpacePoint& origin,
                                    const VoxelSpacePoint& direction, f64 maxDistance) {
    // Cache the current chunk: consecutive cells are usually in the same one.
    ChunkCoord cachedCoord{};
    const Chunk* cachedChunk = nullptr;
    bool cacheValid = false;
    return Walk(
        [&](VoxelCoord v) {
            const ChunkCoord c = ChunkOf(v);
            if (!cacheValid || !(c == cachedCoord)) {
                cachedCoord = c;
                cachedChunk = world.FindChunk(c);
                cacheValid = true;
            }
            return cachedChunk ? cachedChunk->Get(LocalOf(v)) : kAir;
        },
        origin, direction, maxDistance);
}

std::optional<RayHit> RaycastPiece(const DetachedCluster& piece, const VoxelSpacePoint& origin,
                                   const VoxelSpacePoint& direction, f64 maxDistance) {
    return Walk(
        [&](VoxelCoord v) {
            const bool inside = v.x >= 0 && v.y >= 0 && v.z >= 0 && v.x < piece.size[0] && v.y < piece.size[1] && v.z < piece.size[2];
            return inside ? Voxel{piece.materials[piece.Index(v.x, v.y, v.z)]} : kAir;
        },
        origin, direction, maxDistance);
}

} // namespace nova::voxel
