#pragma once

#include <DirectXMath.h>

#include <memory>
#include <span>
#include <utility>

#include "Core/Error.h"
#include "Core/Types.h"
#include "Physics/CarDynamics.h"

namespace nova::physics {

// One box of a compound collision shape, in the body's local space (meters).
struct BoxDesc {
    DirectX::XMFLOAT3 center{};
    DirectX::XMFLOAT3 halfExtents{};
    f32 density = 1000.0f; // kg/m^3 (dynamic bodies: mass and center of mass come from these)
};

using BodyId = u32;
inline constexpr BodyId kInvalidBody = 0xFFFFFFFFu;

struct BodyState {
    bool valid = true; // false: the simulation lost the body (its pose is not a number); remove it
    DirectX::XMFLOAT3 position{};               // world position of the body's local origin
    DirectX::XMFLOAT4 rotation{0, 0, 0, 1};     // quaternion (x, y, z, w)
    DirectX::XMFLOAT3 linearVelocity{};
    DirectX::XMFLOAT3 angularVelocity{};        // rad/s, world space
    DirectX::XMFLOAT3 centerOfMass{};           // world space
    bool active = false;                        // false = asleep (at rest)
};

// A hard hit during the last step: the contact force between two bodies rose above the threshold.
struct ContactImpact {
    BodyId a = kInvalidBody; // always a dynamic body
    BodyId b = kInvalidBody;
    bool bIsStatic = false;
    DirectX::XMFLOAT3 point{}; // world space, average of the contact points weighted by impulse
    f32 impulse = 0.0f;        // N*s, sum over the contact points
};

struct DynamicBodyDesc {
    DirectX::XMFLOAT3 position{};
    DirectX::XMFLOAT4 rotation{0, 0, 0, 1};
    DirectX::XMFLOAT3 linearVelocity{};
    DirectX::XMFLOAT3 angularVelocity{};
    f32 friction = 0.7f;
    f32 restitution = 0.05f;
    // Continuous collision detection: stops small fast bodies tunnelling through thin walls, but
    // is expensive for compounds of many boxes (large debris), so it is opt-in per body.
    bool continuousCollision = true;
    // Bodies of the same group (not 0) pass through each other until one of them leaves it.
    u32 group = 0;
};

// Rigid-body simulation (NVIDIA PhysX 5 behind this interface; no PhysX types leak out).
//
// Units: meters, kilograms, seconds; gravity -9.81 m/s^2 along Y.
// Simulation advances in fixed steps (Step()), independent of the frame rate; the caller
// accumulates frame time and interpolates rendering between steps.
// Thread safety: call from one thread (the main thread). PhysX parallelizes each step
// internally on its own CPU dispatcher threads.
class PhysicsWorld {
public:
    struct Settings {
        u32 maxBodies = 16384;
        u32 threadCount = 0;          // PhysX dispatcher threads; 0 = hardware threads / 2
        f32 fixedTimestep = 1.0f / 60.0f;
    };

    static Result<std::unique_ptr<PhysicsWorld>> Create(const Settings& settings);
    ~PhysicsWorld();

    PhysicsWorld(const PhysicsWorld&) = delete;
    PhysicsWorld& operator=(const PhysicsWorld&) = delete;

    // Immovable collision (world chunks). Returns kInvalidBody if `boxes` is empty.
    BodyId CreateStatic(std::span<const BoxDesc> boxes, const DirectX::XMFLOAT3& position);

    // The same in two parts: the slow one on any thread, at any time during the world's life, and
    // AddStatic where the other calls are made. One that is not added is released with its owner,
    // which must happen before the world goes.
    class PreparedStatic {
    public:
        PreparedStatic() = default;
        PreparedStatic(PreparedStatic&& other) noexcept : m_actor(std::exchange(other.m_actor, nullptr)) {}
        PreparedStatic& operator=(PreparedStatic&& other) noexcept {
            std::swap(m_actor, other.m_actor);
            return *this;
        }
        ~PreparedStatic();

    private:
        friend class PhysicsWorld;
        void* m_actor = nullptr;
    };
    [[nodiscard]] PreparedStatic PrepareStatic(std::span<const BoxDesc> boxes, const DirectX::XMFLOAT3& position) const;
    BodyId AddStatic(PreparedStatic&& prepared); // kInvalidBody if it was made of no boxes
    // Simulated body (debris). Mass, inertia and center of mass come from the box densities.
    BodyId CreateDynamic(std::span<const BoxDesc> boxes, const DynamicBodyDesc& desc);
    void RemoveBody(BodyId id);

    // Advances the simulation by one fixed timestep.
    void Step();
    // The same in two halves, so that the caller can go on while PhysX's threads work. Between
    // BeginStep() and a successful FinishStep() no other method may be called.
    void BeginStep();
    // True once the step is done and its results are in; waits for it at most `maxWaitMs`.
    [[nodiscard]] bool FinishStep(f64 maxWaitMs);
    // What the last step had to do.
    struct StepStats {
        f64 ms = 0.0;          // from BeginStep() until it was found done
        u32 activeBodies = 0;
        u32 shapePairs = 0;    // boxes close enough to one another to be looked at
        u32 newPairs = 0;
    };
    [[nodiscard]] StepStats LastStep() const;
    // Hard hits of the last Step(): contacts that stopped a body's motion by about 1 m/s or more.
    [[nodiscard]] std::span<const ContactImpact> Impacts() const;

    [[nodiscard]] BodyState GetState(BodyId id) const;
    [[nodiscard]] f32 GetMass(BodyId id) const;
    // A calm body loses its speed quickly and is pushed out of others gently: what creeps in a pile
    // comes to rest.
    void SetCalm(BodyId id, bool calm);
    [[nodiscard]] MassProperties GetMassProperties(BodyId id) const;
    // Where the mass of a body really is, instead of what follows from its boxes.
    struct MassDistribution {
        f32 mass = 0.0f;               // kg
        DirectX::XMFLOAT3 center{};    // in the body's frame, meters
        std::array<f32, 6> inertia{};  // xx yy zz xy xz yz of the tensor around the center, kg m^2
    };
    void SetMass(BodyId id, const MassDistribution& mass);
    // Another shape (and with it another mass) for a body that changed its form; it goes on moving.
    void ReplaceBoxes(BodyId id, std::span<const BoxDesc> boxes);
    // A ghost passes through what cannot move: someone else keeps it out of the ground and the walls.
    void SetGhost(BodyId id, bool ghost);
    void SetVelocity(BodyId id, const DirectX::XMFLOAT3& linear, const DirectX::XMFLOAT3& angular);
    void Move(BodyId id, const DirectX::XMFLOAT3& by);
    void SetDamping(BodyId id, f32 linear, f32 angular);
    void AddImpulse(BodyId id, const DirectX::XMFLOAT3& impulse, const DirectX::XMFLOAT3& worldPoint);
    // Wakes sleeping dynamic bodies overlapping the box (e.g. after the ground under them changed).
    void ActivateBodiesInBox(const DirectX::XMFLOAT3& min, const DirectX::XMFLOAT3& max);
    // Forces a dynamic body asleep (it wakes again when something hits it or it is pushed).
    void PutToSleep(BodyId id);
    void LeaveGroup(BodyId id);
    // Stops a dynamic body where it is, as if time stood still for it alone; released, it goes on as
    // before. Its state shows the motion it will go on with, and pushes meanwhile add to that.
    void SetHeld(BodyId id, bool held);

    [[nodiscard]] u32 BodyCount() const;
    [[nodiscard]] u32 ActiveBodyCount() const;
    [[nodiscard]] f32 FixedTimestep() const { return m_settings.fixedTimestep; }

private:
    struct Impl;
    PhysicsWorld(Settings settings, std::unique_ptr<Impl> impl);

    Settings m_settings;
    std::unique_ptr<Impl> m_impl;
};

} // namespace nova::physics
