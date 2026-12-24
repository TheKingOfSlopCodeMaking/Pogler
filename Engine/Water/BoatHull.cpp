#include "Water/BoatHull.h"

#include <algorithm>
#include <cmath>

#include "Voxel/VoxelConstants.h"

using namespace DirectX;

namespace nova::water {
namespace {

constexpr f32 kVoxel = voxel::kDefaultVoxelSize;
constexpr i32 kCell = 8; // voxels per column edge

// Per second and kilogram of displaced water.
constexpr f32 kDragAhead = 0.25f;
constexpr f32 kDragAheadSpeed = 0.04f; // grows with the speed
constexpr f32 kDragSideways = 4.0f;
constexpr f32 kDragVertical = 3.0f;

constexpr f32 kThrust = 5.0f;        // N per kg of boat: about 30 km/h
constexpr f32 kReverse = 0.4f;
constexpr f32 kPropellerAngle = 0.6f; // radians at full lock
constexpr f32 kRudder = 0.35f;        // steering while coasting

} // namespace

BoatHull MakeBoatHull(const voxel::DetachedCluster& grid, i32 sternZ, i32 rim) {
    BoatHull hull;
    const i32 top = std::min(rim, grid.size[1]);
    f32 lowX = 1e9f, highX = -1e9f, lowY = 1e9f, highZ = -1e9f;
    for (i32 cz = sternZ; cz < grid.size[2]; cz += kCell) {
        for (i32 cx = 0; cx < grid.size[0]; cx += kCell) {
            f32 count = 0, sumX = 0, sumZ = 0, sumBottom = 0;
            for (i32 z = cz; z < std::min(cz + kCell, grid.size[2]); ++z) {
                for (i32 x = cx; x < std::min(cx + kCell, grid.size[0]); ++x) {
                    for (i32 y = 0; y < top; ++y) {
                        if (grid.materials[grid.Index(x, y, z)] != voxel::kAirMaterial) {
                            count += 1.0f;
                            sumX += static_cast<f32>(x) + 0.5f;
                            sumZ += static_cast<f32>(z) + 0.5f;
                            sumBottom += static_cast<f32>(y);
                            lowX = std::min(lowX, static_cast<f32>(x));
                            highX = std::max(highX, static_cast<f32>(x + 1));
                            lowY = std::min(lowY, static_cast<f32>(y));
                            highZ = std::max(highZ, static_cast<f32>(z + 1));
                            break;
                        }
                    }
                }
            }
            if (count > 0.0f) {
                hull.columns.push_back({sumX / count * kVoxel, sumZ / count * kVoxel, sumBottom / count * kVoxel,
                                        static_cast<f32>(rim) * kVoxel, count * kVoxel * kVoxel});
            }
        }
    }
    if (!hull.columns.empty()) {
        hull.min = {lowX * kVoxel, lowY * kVoxel, static_cast<f32>(sternZ) * kVoxel};
        hull.max = {highX * kVoxel, static_cast<f32>(rim) * kVoxel, highZ * kVoxel};
        hull.propeller = {(lowX + highX) * 0.5f * kVoxel, lowY * kVoxel + 0.1f, (static_cast<f32>(sternZ) - 12.0f) * kVoxel};
    }
    return hull;
}

f32 ComputeBoatForces(const BoatHull& hull, const BodyMotion& motion, f32 mass, const BoatControls& controls, f32 dt,
                      const SurfaceFunction& surface, std::vector<PointImpulse>& out) {
    const XMVECTOR rotation = XMLoadFloat4(&motion.rotation);
    const XMVECTOR origin = XMLoadFloat3(&motion.position);
    const XMVECTOR com = XMLoadFloat3(&motion.centerOfMass);
    const XMVECTOR v = XMLoadFloat3(&motion.linearVelocity);
    const XMVECTOR w = XMLoadFloat3(&motion.angularVelocity);
    const XMVECTOR ahead = XMVector3Rotate(XMVectorSet(0, 0, 1, 0), rotation);
    const XMVECTOR right = XMVector3Rotate(XMVectorSet(1, 0, 0, 0), rotation);
    const XMVECTOR up = XMVector3Cross(ahead, right);
    const auto world = [&](const XMFLOAT3& local) { return XMVectorAdd(origin, XMVector3Rotate(XMLoadFloat3(&local), rotation)); };
    const auto dot = [](FXMVECTOR a, FXMVECTOR b) { return XMVectorGetX(XMVector3Dot(a, b)); };
    const auto push = [&](FXMVECTOR point, FXMVECTOR impulse) {
        PointImpulse p;
        XMStoreFloat3(&p.point, point);
        XMStoreFloat3(&p.impulse, impulse);
        out.push_back(p);
    };

    f32 volume = 0.0f, wet = 0.0f;
    for (const BoatHull::Column& c : hull.columns) {
        volume += c.area * (c.top - c.bottom);
        const XMVECTOR a = world({c.x, c.bottom, c.z});
        const XMVECTOR b = world({c.x, c.top, c.z});
        XMFLOAT3 mid;
        XMStoreFloat3(&mid, XMVectorScale(XMVectorAdd(a, b), 0.5f));
        const auto level = surface(mid);
        if (!level) {
            continue;
        }
        const f32 ya = XMVectorGetY(a), yb = XMVectorGetY(b);
        const f32 low = std::min(ya, yb), high = std::max(ya, yb);
        const f32 part = high - low > 1e-3f ? std::clamp((*level - low) / (high - low), 0.0f, 1.0f) : (*level > low ? 1.0f : 0.0f);
        if (part <= 0.0f) {
            continue;
        }
        const f32 displaced = c.area * (c.top - c.bottom) * part;
        wet += displaced;
        const f32 m = displaced * kWaterDensity;
        // The middle of the wet part.
        const XMVECTOR point = XMVectorLerp(a, b, ya <= yb ? part * 0.5f : 1.0f - part * 0.5f);
        const XMVECTOR pv = XMVectorAdd(v, XMVector3Cross(w, XMVectorSubtract(point, com)));
        const f32 along = dot(pv, ahead);
        const f32 rate = std::min(kDragAhead + kDragAheadSpeed * std::abs(along), 0.5f / dt);
        XMVECTOR impulse = XMVectorSet(0, m * kGravity * dt, 0, 0);
        impulse = XMVectorSubtract(impulse, XMVectorScale(ahead, along * rate * m * dt));
        impulse = XMVectorSubtract(impulse, XMVectorScale(up, dot(pv, up) * kDragVertical * m * dt));
        push(point, impulse);
        // At the height of the center of mass: a real hull leans into the turn, it is not tripped up by
        // the water holding its bottom.
        const XMVECTOR beside = XMVectorAdd(point, XMVectorScale(up, 1.08f * dot(XMVectorSubtract(com, point), up)));
        push(beside, XMVectorScale(right, -dot(pv, right) * kDragSideways * m * dt));
    }

    const XMVECTOR propeller = world(hull.propeller);
    XMFLOAT3 at;
    XMStoreFloat3(&at, propeller);
    const auto level = surface(at);
    if (level && *level > at.y) {
        const f32 throttle = std::clamp(controls.throttle, -1.0f, 1.0f);
        const f32 angle = std::clamp(controls.steer, -1.0f, 1.0f) * kPropellerAngle;
        const f32 force = throttle * (throttle < 0.0f ? kReverse : 1.0f) * kThrust * mass;
        const f32 speed = dot(v, ahead);
        // Turned aside, it pushes the stern the other way; so does the water streaming past it.
        const XMVECTOR flat = XMVectorSet(1, 0, 1, 0);
        // Halfway up to the center of mass, or the bow would rear up; to the side right at its height.
        push(XMVectorSetY(propeller, 0.6f * XMVectorGetY(com) + 0.4f * at.y),
             XMVectorScale(XMVectorMultiply(ahead, flat), std::cos(angle) * force * dt));
        push(XMVectorSetY(propeller, XMVectorGetY(com)),
             XMVectorScale(XMVectorMultiply(right, flat), -std::sin(angle) * (force + kRudder * speed * mass) * dt));
    }
    return volume > 0.0f ? wet / volume : 0.0f;
}

} // namespace nova::water
