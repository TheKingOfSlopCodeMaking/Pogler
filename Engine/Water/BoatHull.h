#pragma once

#include <DirectXMath.h>

#include <functional>
#include <optional>
#include <vector>

#include "Core/Types.h"
#include "Voxel/Connectivity.h"
#include "Water/Buoyancy.h"

namespace nova::water {

// The watertight body of a boat as upright columns from the bottom of the hull to its rim: it floats
// by the space it encloses, not only by its planks. Local space of the voxel grid, meters; the bow
// points to +z.
struct BoatHull {
    struct Column {
        f32 x = 0, z = 0;
        f32 bottom = 0, top = 0;
        f32 area = 0; // m^2
    };
    std::vector<Column> columns;
    DirectX::XMFLOAT3 propeller{};
    DirectX::XMFLOAT3 min{}, max{}; // keel, stern .. rim, bow
};

// `sternZ`: where the hull begins (an outboard engine hangs behind it), `rim`: height of the lowest
// part of its edge; both in voxels of the grid.
[[nodiscard]] BoatHull MakeBoatHull(const voxel::DetachedCluster& grid, i32 sternZ, i32 rim);

struct BoatControls {
    f32 throttle = 0.0f; // -1 (astern) .. 1
    f32 steer = 0.0f;    // -1 (left) .. 1 (right)
};

// Height of the water surface at a world point (meters); nothing where there is no water.
using SurfaceFunction = std::function<std::optional<f32>(const DirectX::XMFLOAT3& worldPoint)>;

// Lift, drag (little ahead, much sideways), the propeller and the rudder for one time step. Appends
// impulses; returns how much of the hull is under water (0..1).
f32 ComputeBoatForces(const BoatHull& hull, const BodyMotion& motion, f32 mass, const BoatControls& controls, f32 dt,
                      const SurfaceFunction& surface, std::vector<PointImpulse>& out);

} // namespace nova::water
