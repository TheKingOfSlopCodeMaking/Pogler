#pragma once

#include <DirectXMath.h>

#include <array>
#include <functional>
#include <optional>
#include <vector>

#include "Core/Types.h"

namespace nova::physics {

// How the mass of a body is spread: about its center of mass, along the axes of `frame`.
struct MassProperties {
    f32 mass = 1.0f;                       // kg
    DirectX::XMFLOAT3 center{};            // of mass, in the body's local space
    DirectX::XMFLOAT3 inertia{1, 1, 1};    // kg m^2
    DirectX::XMFLOAT4 frame{0, 0, 0, 1};   // rotation from the axes of inertia to local space
};

struct RigidMotion {
    DirectX::XMFLOAT3 position{};          // of the local origin
    DirectX::XMFLOAT4 rotation{0, 0, 0, 1};
    DirectX::XMFLOAT3 centerOfMass{};      // world
    DirectX::XMFLOAT3 linearVelocity{};    // of the center of mass
    DirectX::XMFLOAT3 angularVelocity{};
};

// Multiplies a world vector by the inverse of the inertia of a body with this rotation.
[[nodiscard]] DirectX::XMVECTOR InverseInertia(const MassProperties& mass, DirectX::FXMVECTOR rotation, DirectX::FXMVECTOR v);

struct AppliedImpulse {
    DirectX::XMFLOAT3 point{};   // world
    DirectX::XMFLOAT3 impulse{}; // N s
};

// The data of a car; +z is ahead, +x right. The defaults are those published for the Lamborghini
// Huracan LP 610-4. Its weight is not here: that comes from the voxels it is made of.
struct CarSpec {
    struct Wheel {
        DirectX::XMFLOAT3 hub{}; // middle of the wheel when the car stands still, local
        f32 radius = 0.34f;
        f32 inertia = 1.3f; // kg m^2, with brake disc and shafts
        bool front = false;
    };
    std::array<Wheel, 4> wheels{}; // front left, front right, rear left, rear right

    // Engine torque (N m) over speed (1/min): 560 N m at 6500, 449 kW at 8250.
    std::array<std::array<f32, 2>, 7> torque{{{0, 300}, {1000, 350}, {3000, 440}, {5000, 510}, {6500, 560}, {8250, 520}, {8700, 480}}};
    f32 maxRpm = 8500.0f, idleRpm = 1000.0f, launchRpm = 4500.0f;
    std::array<f32, 7> gears{14.0f, 10.97f, 8.6f, 6.74f, 5.28f, 4.14f, 3.24f}; // with the final drive
    f32 reverseGear = 11.5f;
    f32 efficiency = 0.87f;     // of gearbox and shafts
    f32 frontShare = 0.43f;     // of the torque: four-wheel drive
    f32 shiftSeconds = 0.06f;
    f32 brakeTorque = 4200.0f;  // N m per front wheel at full pedal; the rear gets 60 %
    f32 steerDegrees = 33.0f;

    f32 dragArea = 0.78f;       // m^2: 0.39 x 2.0
    f32 downforceArea = 0.35f;  // m^2
    f32 rollingResistance = 0.013f;

    // Suspension, as frequency and damping ratio of the body on its springs, and its travel.
    f32 rideHertz = 2.1f;
    f32 damping = 0.55f;
    f32 travel = 0.08f; // m, up and down
};

struct CarControls {
    f32 drive = 0.0f; // 1 = ahead, -1 = brake, and back once it stands
    f32 steer = 0.0f; // -1 left .. 1 right
    bool handbrake = false;
};

struct GroundContact {
    f32 distance = 0.0f; // along the ray, meters
    f32 grip = 1.0f;     // coefficient of friction with the tyre
};
// What is under a wheel: a ray from `from` along `down`.
using GroundProbe = std::function<std::optional<GroundContact>(const DirectX::XMFLOAT3& from, const DirectX::XMFLOAT3& down, f32 reach)>;

// Engine, gearbox, brakes, springs and tyres of a car as forces on a rigid body. Everything it does
// follows from these: it accelerates as its engine and grip allow, leans, dives when braking, slides
// when the tyres cannot hold it. The springs carry the car, so its body needs no other contact with the
// road. Works in steps of 2 ms inside each step of the simulation.
class CarDynamics {
public:
    struct WheelState {
        f32 lift = 0.0f;   // of the hub above its rest position, m
        f32 steer = 0.0f;  // rad
        f32 spin = 0.0f;   // rad/s, positive = rolling ahead
        f32 angle = 0.0f;  // rad
        f32 load = 0.0f;   // N on the ground
        f32 slip = 0.0f;   // speed of the tyre over the ground, m/s
        bool lost = false; // broke off
        f32 restLoad = 0.0f;
    };

    CarDynamics(const CarSpec& spec, const MassProperties& mass);

    // Appends the impulses for `dt` seconds.
    void Step(const RigidMotion& motion, const MassProperties& mass, const CarControls& controls, f32 dt, const GroundProbe& probe,
              std::vector<AppliedImpulse>& out);

    [[nodiscard]] const std::array<WheelState, 4>& Wheels() const { return m_wheels; }
    [[nodiscard]] const CarSpec& Spec() const { return m_spec; }
    [[nodiscard]] i32 Gear() const { return m_gear; } // 1.., -1 = reverse
    [[nodiscard]] f32 Rpm() const { return m_rpm; }
    void LoseWheel(size_t i) { m_wheels[i].lost = true; }
    void SetEngineRuns(bool runs) { m_engineRuns = runs; }
    [[nodiscard]] bool EngineRuns() const { return m_engineRuns; }
    // The body around a wheel was pushed in.
    void SetHub(size_t i, const DirectX::XMFLOAT3& hub) { m_spec.wheels[i].hub = hub; }

private:
    [[nodiscard]] f32 EngineTorque(f32 rpm) const;
    void Shift(f32 speed, f32 drive, f32 dt);

    CarSpec m_spec;
    std::array<WheelState, 4> m_wheels{};
    i32 m_gear = 1;
    f32 m_rpm = 0.0f;
    f32 m_shifting = 0.0f; // seconds left
    f32 m_steer = 0.0f;
    bool m_engineRuns = true;
};

} // namespace nova::physics
