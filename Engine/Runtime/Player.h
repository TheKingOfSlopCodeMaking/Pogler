#pragma once

#include <DirectXMath.h>

#include <deque>
#include <functional>
#include <string>
#include <utility>
#include <memory>

#include "Core/Types.h"
#include "Graphics/Camera.h"
#include "Renderer/RiverRenderer.h"
#include "Runtime/CharacterMotion.h"
#include "Runtime/DebrisSystem.h"
#include "Runtime/HeroRig.h"
#include "Runtime/PlayScript.h"
#include "Runtime/RocketLauncher.h"

namespace nova::destruction {
class DestructionSystem;
}

namespace nova {

// The character the player controls, seen from behind: runs, jumps, swims, climbs, swings the hammer
// and drives the boat and the car. Ties CharacterMotion (where it is), HeroRig (what it looks like) and the
// third-person camera together.
class Player {
public:
    Player(const voxel::VoxelWorld& world, const water::WaterView& water, DebrisSystem& debris,
           destruction::DestructionSystem& destruction, std::unique_ptr<HeroRig> rig);

    // Puts the character on the highest ground at a place (meters, radians).
    void Place(f32 x, f32 z, f32 heading);

    // Lays the rocket launcher on the highest ground at a place; E picks it up.
    void GiveLauncher(std::unique_ptr<RocketLauncher> launcher, f32 x, f32 z, f32 heading);

    // Puts the car on the highest ground at a place; R puts another one there.
    void GiveCar(std::shared_ptr<const CarKit> kit, f32 x, f32 z, f32 heading);

    // Before the physics step: moves, strikes, shoots, steers.
    void Update(f64 deltaSeconds, const PlayerInput& input);
    // After it: shows the body and moves the camera (only if the camera follows the character).
    void Show(f64 deltaSeconds, Camera* camera);

    // Somewhere else, onto what is highest there (meters); not while driving.
    void MoveTo(f32 x, f32 z);
    // Something was built where the character stands: up, out of it.
    void Unstick();

    // How others see the character, as last shown.
    struct Look {
        HeroAction action;
        DirectX::XMFLOAT3 hips{};
        DirectX::XMFLOAT4 orientation{0, 0, 0, 1};
        bool carriesLauncher = false;
        bool inBoat = false, inCar = false;
    };
    [[nodiscard]] const Look& CurrentLook() const { return m_look; }
    // Rockets fired since the last call (voxels).
    struct Shot {
        voxel::VoxelSpacePoint from{}, direction{};
    };
    [[nodiscard]] std::vector<Shot> TakeShots() { return std::exchange(m_shots, {}); }
    // Fire and smoke of the launcher, as last shown; the owner hands them to the renderer.
    [[nodiscard]] std::vector<RubbleInstance>& Particles() { return m_particles; }
    // The first solid thing along a ray: the world, debris, the boat.
    [[nodiscard]] std::optional<voxel::RayHit> FirstHit(const voxel::VoxelSpacePoint& from, const voxel::VoxelSpacePoint& direction, f64 reach) const;
    // The car is not where it was put any more.
    [[nodiscard]] bool CarUsed() const;

    [[nodiscard]] bool Driving() const { return m_driving || m_inCar; }
    [[nodiscard]] bool InCar() const { return m_inCar; }
    [[nodiscard]] bool CarInReach() const;
    [[nodiscard]] std::string CarHint() const; // speed and gear, or what the last crash was like
    [[nodiscard]] bool BoatInReach() const;
    [[nodiscard]] bool LauncherInReach() const { return !Driving() && m_launcher && m_launcher->InReach(m_motion.Feet()); }
    [[nodiscard]] bool LauncherInHands() const { return m_weapon == Weapon::Launcher; }
    [[nodiscard]] f64 SincePickUp() const { return m_sincePickUp; } // seconds
    void GatherLights(std::vector<FlashLight>& out) const;
    [[nodiscard]] const CharacterMotion& Motion() const { return m_motion; }
    [[nodiscard]] f32 BoatSpeed() const; // m/s
    // Keeps the river out of the boat and draws the foam behind it.
    void DressRiver(RiverLook& river, const DirectX::XMFLOAT3& camera) const;

private:
    [[nodiscard]] CharacterSurroundings Surroundings() const;
    void Walk(f64 dt, const PlayerInput& input);
    void Drive(f64 dt, const PlayerInput& input);
    void Strike();
    void Shoot();
    void UpdateLauncher(f64 dt);
    // What the camera turns around, relative to the feet: past the right shoulder, higher over the launcher.
    [[nodiscard]] DirectX::XMVECTOR CameraPivot() const;
    void EnterOrLeaveBoat();
    void EnterOrLeaveCar();
    void NewCar();
    void DriveCar(f64 dt, const PlayerInput& input);
    [[nodiscard]] static DirectX::XMFLOAT3 CarPoint(const DebrisSystem::CarState& car, f32 x, f32 y, f32 z); // model voxels -> world
    // The place to stand on beside a vehicle that is nearest to `seat`; `at` gives a point to its left (-1) or
    // right, `out` voxels from its middle.
    using Beside = std::function<voxel::VoxelSpacePoint(f32 side, f32 out, f32 z)>;
    [[nodiscard]] std::optional<voxel::VoxelSpacePoint> GroundBeside(const Beside& at, f32 from, f32 to, const voxel::VoxelSpacePoint& seat) const;
    void UpdateTrail(f64 dt);
    [[nodiscard]] DirectX::XMVECTOR ViewDirection() const;
    [[nodiscard]] DirectX::XMFLOAT3 BoatPoint(const DebrisSystem::BoatState& boat, f32 x, f32 y, f32 z) const; // model voxels -> world

    const voxel::VoxelWorld& m_world;
    const water::WaterView& m_water;
    DebrisSystem& m_debris;
    destruction::DestructionSystem& m_destruction;
    std::unique_ptr<HeroRig> m_rig;
    void BackFromBelow(); // off the edge of the world: starts again where it began

    CharacterMotion m_motion;
    std::array<f32, 3> m_start{}; // x, z, heading

    f32 m_yaw = 0.0f, m_pitch = -0.15f; // of the camera
    f32 m_distance = 3.0f;
    f32 m_heading = 0.0f;               // of the body
    f32 m_sinceLook = 0.0f;
    f32 m_smoothY = 0.0f;               // feet, for the camera and the body on steps
    f32 m_cameraDistance = 3.0f;
    HeroAction m_action;
    HeroPose m_pose;
    Look m_look;
    std::vector<Shot> m_shots;
    std::vector<RubbleInstance> m_particles;
    enum class Weapon : u8 { Hammer, Launcher };
    Weapon m_weapon = Weapon::Hammer;
    std::unique_ptr<RocketLauncher> m_launcher;
    f64 m_sincePickUp = 1.0e6;
    f32 m_shake = 0.0f; // of the camera, 0..1
    f32 m_shakeTime = 0.0f;
    f64 m_swing = -1.0;
    bool m_struck = false;
    bool m_driving = false;
    water::BoatControls m_controls;
    bool m_inCar = false;
    physics::CarControls m_carControls;
    std::shared_ptr<const CarKit> m_carKit;
    DirectX::XMFLOAT3 m_carPlace{}; // meters: where its grid starts
    f32 m_carHeading = 0.0f;
    DirectX::XMFLOAT3 m_carVelocity{}; // in the last frame
    f32 m_sinceEntered = 0.0f;
    struct TrailPoint {
        f32 x, z, age, strength;
    };
    std::deque<TrailPoint> m_trail; // newest first
    f32 m_trailTimer = 0.0f;
};

} // namespace nova
