#pragma once

#include <DirectXMath.h>

#include <array>
#include <functional>

#include "Core/Types.h"
#include "Voxel/Coordinates.h"

namespace nova {

// Identifies a renderable voxel object. 0 is the world itself (chunks at their grid
// positions); every other id is a movable object such as a physics debris piece.
using RenderObjectId = u64;
inline constexpr RenderObjectId kWorldObject = 0;

// Placement of a movable voxel object: its local voxel (0, 0, 0) corner sits at `position`
// (world meters, double precision) and the object is rotated about that corner.
struct ObjectTransform {
    std::array<f64, 3> position{};
    DirectX::XMFLOAT4 rotation{0.0f, 0.0f, 0.0f, 1.0f}; // quaternion (x, y, z, w)
    // World voxel coordinate the object's local (0, 0, 0) came from: keeps per-voxel color
    // variation identical after a piece breaks off.
    voxel::VoxelCoord colorOrigin{};
};

// A mesh slot: one chunk-sized piece of an object (or of the world).
struct MeshKey {
    RenderObjectId object = kWorldObject;
    voxel::ChunkCoord coord{};
    bool operator==(const MeshKey&) const = default;
};

struct MeshKeyHash {
    size_t operator()(const MeshKey& k) const noexcept {
        return voxel::ChunkCoordHash{}(k.coord) ^ (std::hash<u64>{}(k.object) * 0x9E3779B97F4A7C15ull);
    }
};

} // namespace nova
