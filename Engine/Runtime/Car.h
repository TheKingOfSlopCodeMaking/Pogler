#pragma once

#include <DirectXMath.h>

#include <array>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "Core/Types.h"
#include "Destruction/Crush.h"
#include "Destruction/Rubble.h"
#include "Jobs/JobSystem.h"
#include "Physics/CarDynamics.h"
#include "Physics/PhysicsWorld.h"
#include "Runtime/DebrisPiece.h"

namespace nova {

// A car taken apart: its body and its wheels, ready to be put into the world as often as needed. Made
// once from the voxels of Models/lamborghini.rhai, whose nose points to +z.
struct CarKit {
    struct Wheel {
        voxel::DetachedCluster grid;
        ObjectMeshes meshes;
        DirectX::XMFLOAT3 middle{}; // in its own grid, meters
        physics::BoxDesc box;       // for the simulation, in the car's grid
        u32 mount = 0;              // voxels of the body that hold it
    };
    std::array<Wheel, 4> wheels; // as in CarSpec
    physics::CarSpec spec;
    destruction::CrushBody crush;     // the body and the upper part of the wheels: what can be pressed in
    PreparedPiece body;               // without the wheels; the shape has their boxes
    physics::PhysicsWorld::MassDistribution mass;
    std::vector<u8> isWheelMaterial;  // by material id
    f32 engineMass = 0.0f;            // kg, where the engine is
};
[[nodiscard]] std::shared_ptr<const CarKit> MakeCarKit(voxel::DetachedCluster&& model, const voxel::MaterialRegistry& materials);

// What a collision was like, for the driver.
struct CrashReport {
    f32 kmh = 0.0f;       // before it
    f32 mass = 0.0f;      // kg
    f32 kilojoules = 0.0f;
    f32 peakG = 0.0f;
    u32 cellsPressed = 0; // of the car
    u64 worldVoxels = 0;  // broken out
};

// The car while it drives: motor, wheels and springs (physics::CarDynamics) and what happens where it
// runs into something (destruction::CrushSolver). The body itself is one of the pieces of the
// DebrisSystem, which calls Step() before each step of the simulation. The voxels that are shown and the
// boxes PhysX uses follow the crushed body a moment later, made by a worker (Refresh).
class Car {
public:
    Car(std::shared_ptr<const CarKit> kit, const voxel::MaterialRegistry& materials, const physics::MassProperties& mass);

    void RefreshMaterials(const voxel::MaterialRegistry& materials) { m_solver.RefreshMaterials(materials); }

    physics::CarControls controls;
    bool driven = false;    // someone sits in it
    f32 submerged = 0.0f;   // share of it under water

    struct Motion {
        std::vector<physics::AppliedImpulse> impulses;
        // It ran into the world: during this step the body moves with `during`, and goes on with `after`.
        bool crashed = false;
        DirectX::XMFLOAT3 during{}, after{}, spin{};
    };
    // `solid`: PhysX keeps it out of the world itself (it is slow), so nothing gives way.
    [[nodiscard]] Motion Step(const voxel::VoxelWorld& world, const physics::BodyState& state, const physics::MassProperties& mass, bool solid, f32 dt);

    // Another loose thing hit it at `point` (world) with this much energy.
    void Dent(const physics::BodyState& state, const DirectX::XMFLOAT3& point, f32 joules);
    // Voxels that something else took away: those of `before` that `after` (at `offset` in it) no longer has.
    void TakeAway(const voxel::DetachedCluster& before, const voxel::DetachedCluster& after, voxel::VoxelCoord offset);

    // World voxels it broke out since the last call, and what came off the car itself.
    struct Damage {
        std::vector<voxel::VoxelCoord> voxels;
        DirectX::XMFLOAT3 velocity{}; // m/s
    };
    [[nodiscard]] std::vector<Damage> TakeDamage() { return std::exchange(m_damage, {}); }
    [[nodiscard]] std::vector<destruction::RubbleSource> TakeCrumbs() { return std::exchange(m_crumbs, {}); }

    // The shape after what happened to it, made on a worker.
    struct Refreshed {
        PreparedPiece body;
        physics::PhysicsWorld::MassDistribution mass;
        struct Part { // that nothing holds any more
            voxel::VoxelCoord offset{};
            PreparedPiece piece;
        };
        std::vector<Part> parts;
        std::vector<voxel::ChunkCoord> gone; // chunks of the grid that are empty now
        std::vector<size_t> lostWheels;      // since the last time
    };
    void StartRefresh(jobs::JobSystem& jobs, const voxel::MaterialRegistry& materials);
    [[nodiscard]] std::optional<Refreshed> TakeRefreshed();
    void WaitForJob(jobs::JobSystem& jobs);

    [[nodiscard]] const CarKit& Kit() const { return *m_kit; }
    [[nodiscard]] const physics::CarDynamics& Dynamics() const { return m_dynamics; }
    // Where wheel `i` is relative to the body, `behind` seconds before the last step's end.
    [[nodiscard]] std::pair<DirectX::XMFLOAT3, DirectX::XMFLOAT4> WheelPose(size_t i, f32 behind) const; // its middle, its rotation
    [[nodiscard]] const std::optional<CrashReport>& LastCrash() const { return m_lastCrash; }
    [[nodiscard]] f32 SinceCrash() const { return m_sinceCrash; } // seconds since it was over

private:
    struct RefreshTask {
        destruction::CrushBody body; // copy
        u64 change = 0;
        std::array<bool, 4> lost{};
        std::vector<voxel::ChunkCoord> had;
        voxel::MaterialRegistry materials;
        Refreshed result;
        std::array<u32, 4> mounts{};
        std::array<DirectX::XMFLOAT3, 4> pushed{}; // the wheels, by what is pressed against them (meters)
        f32 engineMass = 0.0f;
        std::shared_ptr<const voxel::DetachedCluster> largest;
        jobs::JobHandle job;
    };
    static void Refresh(RefreshTask& task, const CarKit& kit);
    void NoteCrash(const destruction::CrushSolver::Result& r, const DirectX::XMFLOAT3& velocity, f32 mass, f32 dt);
    void AddCrumbs(const std::vector<destruction::CrushSolver::Crumb>& crumbs);

    std::shared_ptr<const CarKit> m_kit;
    physics::CarDynamics m_dynamics;
    destruction::CrushBody m_body;
    destruction::CrushSolver m_solver;
    std::array<DirectX::XMFLOAT3, 4> m_pushed{};
    std::array<physics::CarDynamics::WheelState, 4> m_wheelsBefore{};
    f32 m_stepSeconds = 1.0f / 60.0f;
    std::vector<Damage> m_damage;
    std::vector<destruction::RubbleSource> m_crumbs;
    std::vector<voxel::ChunkCoord> m_shownChunks;
    u64 m_change = 0, m_shownChange = 0;
    std::unique_ptr<RefreshTask> m_refresh;
    std::optional<CrashReport> m_crash, m_lastCrash; // going on; the one before
    f32 m_sinceTouch = 0.0f, m_sinceCrash = 1.0e6f;
};

} // namespace nova
