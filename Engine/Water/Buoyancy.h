#pragma once

#include <DirectXMath.h>

#include <functional>
#include <span>
#include <vector>

#include "Core/Types.h"

namespace nova::water {

inline constexpr f32 kWaterDensity = 1000.0f; // kg/m^3
inline constexpr f32 kGravity = 9.81f;
// Linear drag of a submerged volume: impulse = -kWaterDrag * displaced mass * point velocity * dt.
// Gives stone (2,600 kg/m^3) a terminal sinking speed of about 4 m/s.
inline constexpr f32 kWaterDrag = 4.0f;

// How deep a world point (meters) is under water: 0 = in air, 1 = fully under water, values in
// between over a thin transition at the surface (keeps floating bodies from jittering).
using SubmergedFunction = std::function<f32(const DirectX::XMFLOAT3& worldPoint)>;

// Velocity of the water at a world point, m/s. Null = still water.
using FlowFunction = std::function<DirectX::XMFLOAT3(const DirectX::XMFLOAT3& worldPoint)>;

struct BodyMotion {
    DirectX::XMFLOAT3 position{};       // body origin, world space
    DirectX::XMFLOAT4 rotation{0, 0, 0, 1};
    DirectX::XMFLOAT3 centerOfMass{};   // world space
    DirectX::XMFLOAT3 linearVelocity{}; // of the center of mass
    DirectX::XMFLOAT3 angularVelocity{};
};

struct PointImpulse {
    DirectX::XMFLOAT3 point{};   // world space
    DirectX::XMFLOAT3 impulse{}; // N*s
};

// Buoyancy and water drag for one body over one time step.
//
// The body's volume is represented by sample points (body-local, meters), each standing for
// `volumePerSample` m^3. Every submerged sample receives Archimedes' lift (displaced water weight)
// and a drag opposing its velocity relative to the water, applied at the sample point, so bodies
// float at the right depth, turn upright, are slowed down in water and carried along by a stream.
// Appends impulses to `out`; returns the submerged fraction of the volume (0..1).
f32 ComputeBuoyancy(std::span<const DirectX::XMFLOAT3> localSamples, f32 volumePerSample, const BodyMotion& motion,
                    f32 dt, const SubmergedFunction& submerged, std::vector<PointImpulse>& out, const FlowFunction& flow = {});

} // namespace nova::water
