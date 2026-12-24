#include "Runtime/Player.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <numbers>
#include <limits>

#include "Core/Log.h"
#include "Destruction/DestructionSystem.h"
#include "Voxel/VoxelConstants.h"
#include "Voxel/VoxelRaycast.h"
#include "Voxel/VoxelWorld.h"
#include "Water/WaterView.h"

using namespace DirectX;

namespace nova {
namespace {

constexpr f32 kVoxel = voxel::kDefaultVoxelSize;
constexpr f64 kPerMeter = 1.0 / static_cast<f64>(kVoxel);

constexpr f32 kBelowWorld = -15.0f; // meters: deeper than any river bed
constexpr f64 kChest = 52.0;       // voxels above the feet
constexpr f64 kHammerReach = 88.0; // from the chest: 2.2 m
constexpr f32 kHammerRadius = 9.0f;
constexpr f64 kAimReach = 1200.0;

constexpr f32 kEyeHeight = 1.55f;
constexpr f32 kShoulder = 0.45f; // the camera looks past the right shoulder
constexpr f32 kAimEyeHeight = 1.82f; // the launcher on the shoulder must not hide the crosshair
constexpr f32 kAimShoulder = 0.62f;
constexpr f64 kRocketAim = 4800.0;   // 120 m
constexpr f32 kRocketRadius = 1.5f;  // meters
constexpr f32 kRocketPower = 1.15f;
constexpr f32 kShakeReach = 28.0f;   // meters
constexpr f32 kMinZoom = 1.6f, kMaxZoom = 7.0f;
constexpr f32 kBoatReach = 2.6f;  // meters from the hull
constexpr f32 kCarReach = 1.3f;   // meters from its box
constexpr f32 kTrailSeconds = 6.0f;

// Models/motorboat.rhai: the driver's hips on the front bench, behind the wheel (voxels).
constexpr XMFLOAT3 kDriver{54.0f, 21.0f, 97.0f};
// Models/lamborghini.rhai (voxels): its box, and the driver's seat on the left.
constexpr XMFLOAT3 kCarSize{84.0f, 48.0f, 180.0f};
constexpr XMFLOAT3 kCarSeat{28.0f, 14.0f, 84.0f};

f32 Near(f64 dt, f32 rate) { return 1.0f - std::exp(-static_cast<f32>(dt) * rate); }
f32 Turn(f32 from, f32 to) { return std::remainder(to - from, XM_2PI); }
voxel::VoxelSpacePoint ToVoxels(const XMFLOAT3& p) { return {p.x * kPerMeter, p.y * kPerMeter, p.z * kPerMeter}; }
voxel::VoxelSpacePoint ToVoxels(FXMVECTOR v) {
    XMFLOAT3 p;
    XMStoreFloat3(&p, v);
    return ToVoxels(p);
}
voxel::VoxelSpacePoint Direction(FXMVECTOR v) { return {XMVectorGetX(v), XMVectorGetY(v), XMVectorGetZ(v)}; }

} // namespace

Player::Player(const voxel::VoxelWorld& world, const water::WaterView& water, DebrisSystem& debris,
               destruction::DestructionSystem& destruction, std::unique_ptr<HeroRig> rig)
    : m_world(world), m_water(water), m_debris(debris), m_destruction(destruction), m_rig(std::move(rig)) {}

CharacterSurroundings Player::Surroundings() const {
    return {
        .solid = [this](i32 x, i32 y, i32 z) { return m_world.GetVoxel({x, y, z}).material != voxel::kAirMaterial; },
        .waterSurface = [this](f64 x, f64 y, f64 z) { return m_water.SurfaceAt(x, y, z); },
        .objectDistance = [this](const voxel::VoxelSpacePoint& from, const voxel::VoxelSpacePoint& direction,
                                 f64 reach) -> std::optional<f64> {
            const auto hit = m_debris.FindObject(from, direction, reach);
            return hit ? std::optional(hit->distance) : std::nullopt;
        },
    };
}

void Player::BackFromBelow() {
    const auto car = m_debris.CarNow();
    if (car && car->position.y < kBelowWorld) {
        if (m_inCar) {
            NOVA_LOG_INFO("Over the edge of the world: another car");
        }
        NewCar(); // whoever sits in it stays in it
    }
    if (!m_inCar && !m_driving && m_motion.Feet()[1] < static_cast<f64>(kBelowWorld) * kPerMeter) {
        NOVA_LOG_INFO("Over the edge of the world: back to the start");
        Place(m_start[0], m_start[1], m_start[2]);
    }
}

void Player::Place(f32 x, f32 z, f32 heading) {
    m_start = {x, z, heading};
    const f64 vx = x * kPerMeter, vz = z * kPerMeter;
    voxel::VoxelSpacePoint feet{vx, 0.0, vz};
    if (const auto ground = voxel::RaycastVoxels(m_world, {vx, 30.0 * kPerMeter, vz}, {0, -1, 0}, 60.0 * kPerMeter)) {
        feet[1] = std::ceil(ground->point[1] - 1e-6);
    }
    const CharacterSurroundings world = Surroundings();
    for (int i = 0; i < 40 && !CharacterMotion::Fits(feet, world); ++i) {
        feet[1] += 1.0;
    }
    m_motion.Place(feet);
    m_yaw = m_heading = heading;
    m_smoothY = static_cast<f32>(feet[1]) * kVoxel;
    m_driving = false;
}

void Player::MoveTo(f32 x, f32 z) {
    const auto start = m_start;
    Place(x, z, m_heading);
    m_start = start;
}

void Player::Unstick() {
    if (Driving()) {
        return;
    }
    const CharacterSurroundings world = Surroundings();
    voxel::VoxelSpacePoint feet = m_motion.Feet();
    if (CharacterMotion::Fits(feet, world)) {
        return;
    }
    for (int i = 0; i < 1600; ++i) { // 40 m
        feet[1] = std::floor(feet[1]) + 1.0;
        if (CharacterMotion::Fits(feet, world)) {
            m_motion.Place(feet);
            m_smoothY = static_cast<f32>(feet[1]) * kVoxel;
            return;
        }
    }
}

void Player::GiveLauncher(std::unique_ptr<RocketLauncher> launcher, f32 x, f32 z, f32 heading) {
    m_launcher = std::move(launcher);
    const auto ground = voxel::RaycastVoxels(m_world, {x * kPerMeter, 30.0 * kPerMeter, z * kPerMeter}, {0, -1, 0}, 60.0 * kPerMeter);
    m_launcher->Place(x, (ground ? static_cast<f32>(ground->point[1]) * kVoxel : 0.0f) + 0.2f, z, heading);
}

XMVECTOR Player::CameraPivot() const {
    const f32 aim = m_pose.aim;
    return XMVectorSet(std::cos(m_yaw) * std::lerp(kShoulder, kAimShoulder, aim), std::lerp(kEyeHeight, kAimEyeHeight, aim),
                       -std::sin(m_yaw) * std::lerp(kShoulder, kAimShoulder, aim), 0);
}

std::optional<voxel::RayHit> Player::FirstHit(const voxel::VoxelSpacePoint& from, const voxel::VoxelSpacePoint& direction, f64 reach) const {
    auto hit = voxel::RaycastVoxels(m_world, from, direction, reach);
    if (const auto loose = m_debris.Raycast(from, direction, hit ? hit->distance : reach)) {
        hit = loose;
    }
    return hit;
}

void Player::GatherLights(std::vector<FlashLight>& out) const {
    if (m_launcher) {
        m_launcher->GatherLights(out);
    }
}

XMVECTOR Player::ViewDirection() const {
    return XMVectorSet(std::sin(m_yaw) * std::cos(m_pitch), std::sin(m_pitch), std::cos(m_yaw) * std::cos(m_pitch), 0.0f);
}

XMFLOAT3 Player::BoatPoint(const DebrisSystem::BoatState& boat, f32 x, f32 y, f32 z) const {
    const XMVECTOR local = XMVectorSet(x * kVoxel - boat.gridShift[0], y * kVoxel - boat.gridShift[1], z * kVoxel - boat.gridShift[2], 0);
    XMFLOAT3 p;
    XMStoreFloat3(&p, XMVectorAdd(XMLoadFloat3(&boat.position), XMVector3Rotate(local, XMLoadFloat4(&boat.rotation))));
    return p;
}

f32 Player::BoatSpeed() const {
    const auto boat = m_debris.Boat();
    return boat ? std::hypot(boat->velocity.x, boat->velocity.z) : 0.0f;
}

bool Player::BoatInReach() const {
    const auto boat = m_debris.Boat();
    if (!boat) {
        return false;
    }
    const auto& f = m_motion.Feet();
    const XMVECTOR feet = XMVectorSet(static_cast<f32>(f[0]) * kVoxel, static_cast<f32>(f[1]) * kVoxel, static_cast<f32>(f[2]) * kVoxel, 0);
    XMFLOAT3 p;
    XMStoreFloat3(&p, XMVector3InverseRotate(XMVectorSubtract(feet, XMLoadFloat3(&boat->position)), XMLoadFloat4(&boat->rotation)));
    const water::BoatHull& hull = *boat->hull;
    const f32 dx = std::max({hull.min.x - p.x, p.x - hull.max.x, 0.0f});
    const f32 dz = std::max({hull.min.z - p.z, p.z - hull.max.z, 0.0f});
    return std::hypot(dx, dz) < kBoatReach && std::abs(p.y - 0.4f) < 3.0f;
}

void Player::EnterOrLeaveBoat() {
    if (!m_driving) {
        if (BoatInReach()) {
            m_driving = true;
            m_swing = -1.0;
            m_controls = {};
            NOVA_LOG_INFO("In the boat: W/S throttle, A/D steer, E leaves it");
        }
        return;
    }
    m_driving = false;
    m_controls = {};
    m_debris.SetBoatControls({});
    const auto boat = m_debris.Boat();
    if (!boat) {
        return;
    }
    // Onto the nearest firm ground beside the boat, else to stand in it.
    const auto seat = ToVoxels(BoatPoint(*boat, kDriver.x, kDriver.y, kDriver.z));
    const auto best = GroundBeside([&](f32 side, f32 out, f32 z) { return ToVoxels(BoatPoint(*boat, 40.0f + side * out, 10.0f, z)); }, 48.0f, 110.0f, seat);
    voxel::VoxelSpacePoint feet = best.value_or(seat);
    if (!best) {
        feet = ToVoxels(BoatPoint(*boat, 40.0f, 9.0f, 76.0f)); // between the benches
        feet[1] += 2.0;
    }
    m_motion.Place(feet);
    m_smoothY = static_cast<f32>(feet[1]) * kVoxel;
    NOVA_LOG_INFO("Out of the boat{}", best ? "" : ", standing in it");
}

std::optional<voxel::VoxelSpacePoint> Player::GroundBeside(const Beside& at, f32 nearest, f32 farthest, const voxel::VoxelSpacePoint& seat) const {
    const CharacterSurroundings world = Surroundings();
    std::optional<voxel::VoxelSpacePoint> best;
    f64 bestDistance = std::numeric_limits<f64>::max();
    for (const f32 side : {-1.0f, 1.0f}) {
        for (f32 out = nearest; out <= farthest; out += 12.0f) {
            for (f32 z = 30.0f; z <= 170.0f; z += 20.0f) {
                const auto from = at(side, out, z);
                const auto ground = voxel::RaycastVoxels(m_world, {from[0], from[1] + 80.0, from[2]}, {0, -1, 0}, 100.0);
                if (!ground || ground->normal[1] != 1) {
                    continue;
                }
                const voxel::VoxelSpacePoint feet{from[0], std::ceil(ground->point[1] - 1e-6), from[2]};
                const f64 distance = std::hypot(feet[0] - seat[0], feet[1] - seat[1], feet[2] - seat[2]);
                if (distance < bestDistance && CharacterMotion::Fits(feet, world)) {
                    best = feet;
                    bestDistance = distance;
                }
            }
        }
    }
    return best;
}

// ---- The car

XMFLOAT3 Player::CarPoint(const DebrisSystem::CarState& car, f32 x, f32 y, f32 z) {
    XMFLOAT3 p;
    XMStoreFloat3(&p, XMVectorAdd(XMLoadFloat3(&car.position),
                                  XMVector3Rotate(XMVectorSet(x * kVoxel, y * kVoxel, z * kVoxel, 0), XMLoadFloat4(&car.rotation))));
    return p;
}

void Player::GiveCar(std::shared_ptr<const CarKit> kit, f32 x, f32 z, f32 heading) {
    const auto ground = voxel::RaycastVoxels(m_world, {x * kPerMeter, 30.0 * kPerMeter, z * kPerMeter}, {0, -1, 0}, 60.0 * kPerMeter);
    const f32 mx = 0.5f * kCarSize.x * kVoxel, mz = 0.5f * kCarSize.z * kVoxel;
    m_carKit = std::move(kit);
    m_carHeading = heading;
    m_carPlace = {x - (std::cos(heading) * mx + std::sin(heading) * mz), (ground ? static_cast<f32>(ground->point[1]) * kVoxel : 0.0f) + 0.01f,
                  z - (std::cos(heading) * mz - std::sin(heading) * mx)};
    NewCar();
}

void Player::NewCar() {
    if (!m_carKit) {
        return;
    }
    if (!m_debris.SpawnCar(m_carKit, m_carPlace, m_carHeading)) {
        NOVA_LOG_WARN("The car could not be put on the road");
        m_inCar = false;
    }
    m_carControls = {};
    m_carVelocity = {};
}

bool Player::CarInReach() const {
    const auto car = m_debris.CarNow();
    if (!car) {
        return false;
    }
    const auto& f = m_motion.Feet();
    const XMVECTOR feet = XMVectorSet(static_cast<f32>(f[0]) * kVoxel, static_cast<f32>(f[1]) * kVoxel, static_cast<f32>(f[2]) * kVoxel, 0);
    XMFLOAT3 p;
    XMStoreFloat3(&p, XMVectorScale(XMVector3InverseRotate(XMVectorSubtract(feet, XMLoadFloat3(&car->position)), XMLoadFloat4(&car->rotation)), 1.0f / kVoxel));
    const auto outside = [](f32 v, f32 size) { return std::max({-v, v - size, 0.0f}); };
    return std::hypot(outside(p.x, kCarSize.x), outside(p.z, kCarSize.z)) * kVoxel < kCarReach && std::abs(p.y) * kVoxel < 2.0f;
}

void Player::EnterOrLeaveCar() {
    const auto car = m_debris.CarNow();
    if (!m_inCar) {
        m_inCar = car.has_value();
        m_swing = -1.0;
        m_carControls = {};
        m_carVelocity = car ? car->velocity : XMFLOAT3{};
        m_sinceEntered = 0.0f;
        m_sinceLook = 10.0f; // the camera may swing in behind it
        NOVA_LOG_INFO("In the car: W gas, S brake and reverse, A/D steer, Space handbrake, R new car, E leaves it");
        return;
    }
    m_inCar = false;
    m_carControls = {};
    m_debris.SetCarControls({}, false);
    if (!car) {
        return;
    }
    const auto seat = ToVoxels(CarPoint(*car, kCarSeat.x, kCarSeat.y, kCarSeat.z));
    const auto best = GroundBeside([&](f32 side, f32 out, f32 z) { return ToVoxels(CarPoint(*car, 0.5f * kCarSize.x + side * out, 8.0f, z)); }, 54.0f, 114.0f, seat);
    voxel::VoxelSpacePoint feet = best.value_or(ToVoxels(CarPoint(*car, 0.5f * kCarSize.x, kCarSize.y + 3.0f, 80.0f))); // else onto its roof
    m_motion.Place(feet);
    m_smoothY = static_cast<f32>(feet[1]) * kVoxel;
    NOVA_LOG_INFO("Out of the car{}", best ? "" : ", onto its roof");
}

void Player::DriveCar(f64 dt, const PlayerInput& input) {
    const auto car = m_debris.CarNow();
    const f32 step = static_cast<f32>(dt);
    m_sinceEntered += step;
    m_carControls.drive += std::clamp(input.forward - m_carControls.drive, -6.0f * step, 6.0f * step);
    // Hands take a moment to turn the wheel, and less to let go of it.
    const f32 rate = (std::abs(input.right) < 0.1f ? 5.0f : 3.0f) * step;
    m_carControls.steer += std::clamp(input.right - m_carControls.steer, -rate, rate);
    m_carControls.handbrake = input.jump;
    m_debris.SetCarControls(m_carControls, true);
    m_motion.Place(ToVoxels(CarPoint(*car, kCarSeat.x, kCarSeat.y, kCarSeat.z))); // where he is, should the car vanish
    // Being thrown about.
    const XMFLOAT3& v = car->velocity;
    const f32 jolt = std::hypot(v.x - m_carVelocity.x, v.y - m_carVelocity.y, v.z - m_carVelocity.z);
    if (jolt > 1.2f) {
        m_shake = std::min(m_shake + 0.07f * jolt, 1.0f);
    }
    m_carVelocity = v;
}

std::string Player::CarHint() const {
    const auto car = m_debris.CarNow();
    if (!car) {
        return {};
    }
    const Car& c = *car->car;
    if (c.LastCrash() && c.SinceCrash() < 7.0f) {
        const CrashReport& r = *c.LastCrash();
        return std::format("Crash: {:.0f} km/h, {:.0f} kg  -  {:.0f} kJ, {:.0f} g", r.kmh, r.mass, r.kilojoules, r.peakG);
    }
    if (m_sinceEntered < 7.0f) {
        return "[W] gas   [S] brake   [A] [D] steer   [Space] handbrake   [R] new car   [E] out";
    }
    const f32 kmh = std::hypot(car->velocity.x, car->velocity.y, car->velocity.z) * 3.6f;
    if (!c.Dynamics().EngineRuns()) {
        return std::format("{:.0f} km/h     the engine is dead     [R] new car", kmh);
    }
    const i32 gear = c.Dynamics().Gear();
    return std::format("{:.0f} km/h     {}", kmh, gear < 0 ? std::string("R") : gear == 0 ? std::string("N") : std::to_string(gear));
}

void Player::Update(f64 dt, const PlayerInput& input) {
    m_yaw = std::remainder(m_yaw + input.yaw, XM_2PI);
    m_pitch = std::clamp(m_pitch + input.pitch, -1.35f, 1.2f);
    m_distance = std::clamp(m_distance * std::pow(0.88f, input.zoom), kMinZoom, kMaxZoom);
    m_sinceLook = input.yaw != 0.0f || input.pitch != 0.0f ? 0.0f : m_sinceLook + static_cast<f32>(dt);
    m_sincePickUp += dt;
    if (input.use) {
        if (LauncherInReach()) {
            m_launcher->PickUp();
            m_weapon = Weapon::Launcher;
            m_swing = -1.0;
            m_sincePickUp = 0.0;
            NOVA_LOG_INFO("Rocket launcher: LMB fires (rockets never run out) | 1 hammer | 2 rocket launcher");
        } else if (m_inCar || (!m_driving && CarInReach())) {
            EnterOrLeaveCar();
        } else {
            EnterOrLeaveBoat();
        }
    }
    if (input.newCar && !m_driving) {
        NewCar();
    }
    if (input.weapon == 1) {
        m_weapon = Weapon::Hammer;
    } else if (input.weapon == 2 && m_launcher && m_launcher->Carried()) {
        m_weapon = Weapon::Launcher;
        m_swing = -1.0;
    }
    if (m_driving && !m_debris.Boat()) { // wrecked under its driver
        m_driving = false;
        const auto feet = m_motion.Feet();
        m_motion.Place({feet[0], feet[1] + 20.0, feet[2]});
    }
    if (m_inCar && !m_debris.CarNow()) {
        m_inCar = false;
        const auto feet = m_motion.Feet();
        m_motion.Place({feet[0], feet[1] + 20.0, feet[2]});
    }
    if (m_driving) {
        Drive(dt, input);
    } else if (m_inCar) {
        DriveCar(dt, input);
    } else {
        Walk(dt, input);
    }
    BackFromBelow();
    UpdateLauncher(dt);
    UpdateTrail(dt);
}

void Player::UpdateLauncher(f64 dt) {
    m_shake *= std::exp(-static_cast<f32>(dt) * 5.0f);
    if (!m_launcher) {
        return;
    }
    const auto blasts = m_launcher->Update(
        dt, [this](const auto& from, const auto& direction, f64 reach) { return FirstHit(from, direction, reach); },
        [this](f64 x, f64 y, f64 z) { return m_water.SurfaceAt(x, y, z); },
        [this](const voxel::VoxelSpacePoint& from) -> std::optional<f64> {
            const auto ground = voxel::RaycastVoxels(m_world, {from[0], from[1] + 4.0, from[2]}, {0, -1, 0}, 60.0 * kPerMeter);
            return ground ? std::optional(ground->point[1]) : std::nullopt;
        });
    for (const RocketFlight::Blast& blast : blasts) {
        // A little inside what it hit.
        m_destruction.Explode({blast.point[0] - blast.out[0] * 5.0, blast.point[1] - blast.out[1] * 5.0, blast.point[2] - blast.out[2] * 5.0},
                              kRocketRadius / kVoxel, kRocketPower);
        m_launcher->ShowBlast(blast, kRocketRadius);
        const auto& feet = m_motion.Feet();
        const f64 distance = std::hypot(blast.point[0] - feet[0], blast.point[1] - feet[1], blast.point[2] - feet[2]) * static_cast<f64>(kVoxel);
        const f32 closeness = std::max(1.0f - static_cast<f32>(distance) / kShakeReach, 0.0f);
        m_shake = std::min(m_shake + closeness * closeness, 1.0f);
    }
}

void Player::Shoot() {
    if (!m_launcher || !m_launcher->Loaded() || m_pose.aim < 0.9f) { // still taking it off the back
        return;
    }
    const auto& feet = m_motion.Feet();
    XMFLOAT3 offset;
    XMStoreFloat3(&offset, CameraPivot());
    const voxel::VoxelSpacePoint pivot{feet[0] + offset.x * kPerMeter, feet[1] + offset.y * kPerMeter, feet[2] + offset.z * kPerMeter};
    const auto view = Direction(ViewDirection());
    const auto aimed = FirstHit(pivot, view, kRocketAim);
    const f64 range = aimed ? aimed->distance : kRocketAim;
    const auto toward = [](const voxel::VoxelSpacePoint& from, const voxel::VoxelSpacePoint& to) {
        const f64 length = std::max(std::hypot(to[0] - from[0], to[1] - from[1], to[2] - from[2]), 1e-6);
        return std::pair{voxel::VoxelSpacePoint{(to[0] - from[0]) / length, (to[1] - from[1]) / length, (to[2] - from[2]) / length}, length};
    };
    voxel::VoxelSpacePoint muzzle = ToVoxels(PointOn(m_launcher->Transform(), launcher::kMuzzle));
    // The muzzle may be inside a wall the character stands at.
    const voxel::VoxelSpacePoint neck{feet[0], feet[1] + 60.0, feet[2]};
    if (const auto [direction, length] = toward(neck, muzzle); const auto wall = FirstHit(neck, direction, length)) {
        const f64 t = std::max(wall->distance - 1.0, 0.0);
        muzzle = {neck[0] + direction[0] * t, neck[1] + direction[1] * t, neck[2] + direction[2] * t};
    }
    // What is hardly farther than the muzzle cannot be aimed at from the side.
    auto direction = view;
    if (range > 90.0) {
        direction = toward(muzzle, {pivot[0] + view[0] * range, pivot[1] + view[1] * range, pivot[2] + view[2] * range}).first;
    }
    if (m_launcher->Fire(muzzle, direction)) {
        m_shots.push_back({muzzle, direction});
        m_shake = std::min(m_shake + 0.22f, 1.0f);
    }
}

void Player::Drive(f64 dt, const PlayerInput& input) {
    const f32 ramp = static_cast<f32>(dt) * 1.6f;
    m_controls.throttle += std::clamp(input.forward - m_controls.throttle, -ramp, ramp);
    m_controls.steer += std::clamp(input.right - m_controls.steer, -2.0f * ramp, 2.0f * ramp);
    m_debris.SetBoatControls(m_controls);
    const auto boat = m_debris.Boat();
    const auto seat = ToVoxels(BoatPoint(*boat, kDriver.x, kDriver.y - 21.0f, kDriver.z));
    m_motion.Place(seat); // where he is, should the boat vanish
}

void Player::Walk(f64 dt, const PlayerInput& input) {
    CharacterInput move;
    const f32 length = std::max(1.0f, std::hypot(input.forward, input.right));
    const f32 f = input.forward / length, r = input.right / length;
    move.moveX = static_cast<f64>(std::sin(m_yaw) * f + std::cos(m_yaw) * r);
    move.moveZ = static_cast<f64>(std::cos(m_yaw) * f - std::sin(m_yaw) * r);
    move.sprint = input.sprint;
    move.jump = input.jump;

    // What it stands on carries it along.
    const auto& feet = m_motion.Feet();
    if (m_motion.OnObject()) {
        if (const auto under = m_debris.FindObject({feet[0], feet[1] + 14.0, feet[2]}, {0, -1, 0}, 20.0)) {
            const XMFLOAT3 at{static_cast<f32>(feet[0]) * kVoxel, static_cast<f32>(feet[1]) * kVoxel, static_cast<f32>(feet[2]) * kVoxel};
            const XMFLOAT3 v = m_debris.VelocityAt(under->object, at).value_or(XMFLOAT3{});
            m_motion.SetCarrier({v.x * kPerMeter, v.y * kPerMeter, v.z * kPerMeter});
        }
    }
    m_motion.Update(dt, move, Surroundings());
    if (m_motion.TakePush()) { // leans on loose things in the way
        for (const f64 height : {15.0, 38.0, 62.0}) {
            const voxel::VoxelSpacePoint from{feet[0], feet[1] + height, feet[2]};
            if (const auto ahead = m_debris.FindObject(from, {move.moveX, 0.0, move.moveZ}, 16.0)) {
                const f32 impulse = 350.0f * static_cast<f32>(dt);
                m_debris.Push(ahead->object, {static_cast<f32>(move.moveX) * impulse, 0.0f, static_cast<f32>(move.moveZ) * impulse},
                              {static_cast<f32>(from[0]) * kVoxel, static_cast<f32>(from[1]) * kVoxel, static_cast<f32>(from[2]) * kVoxel});
                break;
            }
        }
    }

    // The hammer.
    if (m_swing >= 0.0) {
        m_swing += dt;
        if (!m_struck && m_swing >= static_cast<f64>(kHammerStrikeSeconds)) {
            m_struck = true;
            Strike();
        }
        if (m_swing >= static_cast<f64>(kHammerSwingSeconds)) {
            m_swing = -1.0;
        }
    }
    const auto state = m_motion.CurrentState();
    const bool aiming = m_weapon == Weapon::Launcher && (state == CharacterMotion::State::Ground || state == CharacterMotion::State::Air);
    if (aiming && input.strike) {
        Shoot();
    }
    if (m_weapon == Weapon::Hammer && m_swing < 0.0 && input.strike && state != CharacterMotion::State::Climbing) {
        m_swing = 0.0;
        m_struck = false;
    }

    // Faces where it runs, or what it hits.
    if (m_swing >= 0.0 || aiming) {
        m_heading += Turn(m_heading, m_yaw) * Near(dt, 22.0f);
    } else if (std::hypot(move.moveX, move.moveZ) > 0.1) {
        m_heading += Turn(m_heading, static_cast<f32>(std::atan2(move.moveX, move.moveZ))) * Near(dt, 12.0f);
    }
}

void Player::Strike() {
    // At what the crosshair shows, if the arm reaches it.
    const auto& feet = m_motion.Feet();
    const XMVECTOR view = ViewDirection();
    const auto direction = Direction(view);
    const voxel::VoxelSpacePoint chest{feet[0], feet[1] + kChest, feet[2]};
    const XMVECTOR right = XMVectorSet(std::cos(m_yaw), 0, -std::sin(m_yaw), 0);
    const auto shoulder = Direction(XMVectorScale(right, kShoulder / kVoxel));
    const f64 eye = static_cast<f64>(kEyeHeight) * kPerMeter;
    const voxel::VoxelSpacePoint pivot{feet[0] + shoulder[0], feet[1] + eye, feet[2] + shoulder[2]};
    const auto first = [&](const voxel::VoxelSpacePoint& from, const voxel::VoxelSpacePoint& to, f64 reach) { return FirstHit(from, to, reach); };
    voxel::VoxelSpacePoint target{pivot[0] + direction[0] * 80.0, pivot[1] + direction[1] * 80.0, pivot[2] + direction[2] * 80.0};
    if (const auto aimed = first(pivot, direction, kAimReach)) {
        target = aimed->point;
    }
    voxel::VoxelSpacePoint swing{target[0] - chest[0], target[1] - chest[1], target[2] - chest[2]};
    const f64 length = std::hypot(swing[0], swing[1], swing[2]);
    if (length < 1e-3) {
        return;
    }
    for (f64& s : swing) {
        s /= length;
    }
    // A swing sweeps an arc: something thin (a lamp post) beside the exact line is hit as well.
    for (const f64 degrees : {0.0, -6.0, 6.0, -12.0, 12.0, -18.0, 18.0, -24.0, 24.0}) {
        const f64 a = degrees * std::numbers::pi / 180.0;
        const voxel::VoxelSpacePoint turned{swing[0] * std::cos(a) + swing[2] * std::sin(a), swing[1],
                                            swing[2] * std::cos(a) - swing[0] * std::sin(a)};
        if (const auto hit = first(chest, turned, kHammerReach)) {
            m_destruction.Strike({hit->point[0] + turned[0] * 1.5, hit->point[1] + turned[1] * 1.5, hit->point[2] + turned[2] * 1.5}, turned,
                                  kHammerRadius, 1.0f);
            return;
        }
    }
}

void Player::UpdateTrail(f64 dt) {
    for (TrailPoint& p : m_trail) {
        p.age += static_cast<f32>(dt) / kTrailSeconds;
    }
    while (!m_trail.empty() && m_trail.back().age >= 1.0f) {
        m_trail.pop_back();
    }
    m_trailTimer += static_cast<f32>(dt);
    const f32 speed = BoatSpeed();
    if (m_trailTimer >= kTrailSeconds / static_cast<f32>(RiverRenderer::kTrailPoints) && speed > 0.7f) {
        m_trailTimer = 0.0f;
        const XMFLOAT3 stern = BoatPoint(*m_debris.Boat(), 40.0f, 6.0f, 16.0f);
        m_trail.push_front({stern.x, stern.z, 0.0f, std::clamp(speed / 7.0f, 0.0f, 1.0f)});
        if (m_trail.size() > RiverRenderer::kTrailPoints) {
            m_trail.pop_back();
        }
    }
}

void Player::DressRiver(RiverLook& river, const XMFLOAT3& camera) const {
    if (const auto boat = m_debris.Boat()) {
        const water::BoatHull& h = *boat->hull;
        const XMMATRIX toLocal = XMMatrixTranslation(camera.x - boat->position.x, camera.y - boat->position.y, camera.z - boat->position.z) *
                                 XMMatrixRotationQuaternion(XMQuaternionConjugate(XMLoadFloat4(&boat->rotation)));
        const XMMATRIX toBox = XMMatrixTranslation(-0.5f * (h.min.x + h.max.x), -h.min.y, -0.5f * (h.min.z + h.max.z)) *
                               XMMatrixScaling(2.0f / (h.max.x - h.min.x), 1.0f / (h.max.y - h.min.y), 2.0f / (h.max.z - h.min.z));
        XMStoreFloat4x4(&river.toHull.emplace(), toLocal * toBox);
    }
    for (const TrailPoint& p : m_trail) {
        river.trail.push_back({p.x, p.z, p.age, p.strength});
    }
}

void Player::Show(f64 dt, Camera* camera) {
    const auto boat = m_driving ? m_debris.Boat() : std::nullopt;
    const auto car = m_inCar ? m_debris.CarNow() : std::nullopt;
    m_action.time += static_cast<f32>(dt);
    m_action.lookPitch = m_pitch;
    m_action.launcher = m_weapon == Weapon::Launcher;
    m_action.sinceShot = m_launcher ? m_launcher->SinceShot() : 1.0e6f;
    m_action.moveYaw = 0.0f;
    XMFLOAT3 hips{};
    XMFLOAT4 orientation{};
    XMVECTOR pivot = XMVectorZero();
    f32 distance = m_distance;
    if (boat) {
        m_action.kind = HeroAction::Kind::Sit;
        m_action.speed = 0.0f;
        m_action.swing = -1.0f;
        hips = BoatPoint(*boat, kDriver.x, kDriver.y, kDriver.z);
        orientation = boat->rotation;
        const XMVECTOR ahead = XMVector3Rotate(XMVectorSet(0, 0, 1, 0), XMLoadFloat4(&orientation));
        m_heading = std::atan2(XMVectorGetX(ahead), XMVectorGetZ(ahead));
        // The camera swings in behind the boat when it is left alone.
        if (m_sinceLook > 1.2f && BoatSpeed() > 1.0f) {
            m_yaw += Turn(m_yaw, m_heading) * Near(dt, 1.8f);
        }
        const XMFLOAT3 middle = BoatPoint(*boat, 40.0f, 62.0f, 105.0f);
        pivot = XMLoadFloat3(&middle);
        distance = m_distance * 1.9f;
    } else if (car) {
        m_action.kind = HeroAction::Kind::Sit;
        m_action.speed = 0.0f;
        m_action.swing = -1.0f;
        hips = CarPoint(*car, kCarSeat.x, kCarSeat.y, kCarSeat.z);
        orientation = car->rotation;
        const XMVECTOR ahead = XMVector3Rotate(XMVectorSet(0, 0, 1, 0), XMLoadFloat4(&orientation));
        m_heading = std::atan2(XMVectorGetX(ahead), XMVectorGetZ(ahead));
        // The camera follows the way it moves, which is not always the way it points.
        const f32 speed = std::hypot(car->velocity.x, car->velocity.z);
        const f32 forward = XMVectorGetX(XMVector3Dot(ahead, XMLoadFloat3(&car->velocity)));
        if (m_sinceLook > 0.9f) {
            const f32 toward = speed > 4.0f && forward > 0.0f ? std::atan2(car->velocity.x, car->velocity.z) : m_heading;
            m_yaw += Turn(m_yaw, toward) * Near(dt, speed > 4.0f ? 4.5f : 2.0f);
        }
        const XMFLOAT3 middle = CarPoint(*car, 0.5f * kCarSize.x, 0.0f, 84.0f);
        pivot = XMVectorSet(middle.x, middle.y + 1.45f, middle.z, 0);
        distance = m_distance * 1.9f;
    } else {
        const auto& feet = m_motion.Feet();
        const auto& v = m_motion.Velocity();
        const f32 speed = static_cast<f32>(std::hypot(v[0], v[2])) * kVoxel;
        const f32 y = static_cast<f32>(feet[1]) * kVoxel;
        m_smoothY += (y - m_smoothY) * Near(dt, 18.0f);
        if (std::abs(y - m_smoothY) > 0.4f) {
            m_smoothY = y + std::copysign(0.4f, m_smoothY - y);
        }
        switch (m_motion.CurrentState()) {
        case CharacterMotion::State::Ground: m_action.kind = HeroAction::Kind::Ground; break;
        case CharacterMotion::State::Air: m_action.kind = HeroAction::Kind::Air; break;
        case CharacterMotion::State::Swimming: m_action.kind = HeroAction::Kind::Swim; break;
        case CharacterMotion::State::Climbing: m_action.kind = HeroAction::Kind::Climb; break;
        }
        m_action.speed = speed;
        f32 steps = 1.0f;
        if (m_action.launcher && speed > 0.3f) { // it faces its target: the legs go aside or backwards
            f32 along = Turn(m_heading, static_cast<f32>(std::atan2(v[0], v[2])));
            if (std::abs(along) > XM_PIDIV2 + 0.1f) {
                along = std::remainder(along + XM_PI, XM_2PI);
                steps = -1.0f;
            }
            m_action.moveYaw = along;
        }
        m_action.stride = std::remainder(m_action.stride + steps * static_cast<f32>(dt) * speed / (0.95f + 0.38f * speed) * XM_2PI, XM_2PI);
        m_action.swing = static_cast<f32>(m_swing);
        hips = {static_cast<f32>(feet[0]) * kVoxel, m_smoothY, static_cast<f32>(feet[2]) * kVoxel};
        XMStoreFloat4(&orientation, XMQuaternionRotationRollPitchYaw(0.0f, m_heading, 0.0f));
        pivot = XMVectorAdd(XMLoadFloat3(&hips), CameraPivot());
    }
    m_action.lookYaw = Turn(m_heading, m_yaw);
    if (std::abs(m_action.lookYaw) > 1.9f) {
        m_action.lookYaw = 0.0f; // does not look over its shoulder at the camera
    }
    // Quick with the hammer and the recoil; the launcher comes off the back a little slower.
    const f32 rate = m_swing >= 0.0 || (m_pose.aim > 0.97f && m_action.launcher) ? 40.0f : 16.0f;
    const f32 aimed = m_pose.aim;
    m_pose = Blend(m_pose, PoseFor(m_action), Near(dt, rate));
    if (const f32 step = static_cast<f32>(dt) * 4.0f; std::abs(m_pose.aim - aimed) > step) {
        m_pose.aim = aimed + std::copysign(step, m_pose.aim - aimed);
    }
    if (!boat && !car) {
        hips.y += m_action.kind == HeroAction::Kind::Ground ? m_pose.hipHeight : kHeroHipHeight;
        if (m_action.kind == HeroAction::Kind::Swim) { // stretched out, the head stays above the water
            hips.y += (1.0f - std::cos(m_pose.lean)) * 26.0f * kVoxel;
        }
    }

    m_look = {.action = m_action, .hips = hips, .orientation = orientation, .carriesLauncher = m_launcher && m_launcher->Carried(),
              .inBoat = boat.has_value(), .inCar = car.has_value()};

    bool visible = true;
    XMFLOAT3 lens{0.0f, 1.0e6f, 0.0f}; // smoke makes room for it
    if (camera) {
        const XMVECTOR view = ViewDirection();
        // Not through walls: neither beside the shoulder nor behind.
        const XMVECTOR head = boat || car ? pivot : XMVectorSet(hips.x, m_smoothY + kEyeHeight, hips.z, 0);
        m_shakeTime += static_cast<f32>(dt);
        const f32 shake = m_shake * 0.035f;
        // How far a ball the size of the camera gets from a point (center and rim rays).
        const auto free = [&](FXMVECTOR from, FXMVECTOR n, f32 reach) {
            constexpr f32 kBall = 0.12f;
            const XMVECTOR u = XMVector3Normalize(XMVector3Cross(n, std::abs(XMVectorGetY(n)) < 0.9f ? XMVectorSet(0, 1, 0, 0) : XMVectorSet(1, 0, 0, 0)));
            const XMVECTOR w = XMVector3Cross(n, u);
            f32 best = reach;
            for (const auto& [a, b] : {std::pair{0.0f, 0.0f}, {1.0f, 0.0f}, {-1.0f, 0.0f}, {0.0f, 1.0f}, {0.0f, -1.0f}}) {
                const XMVECTOR start = XMVectorAdd(from, XMVectorAdd(XMVectorScale(u, a * kBall), XMVectorScale(w, b * kBall)));
                if (const auto wall = voxel::RaycastVoxels(m_world, ToVoxels(start), Direction(n), (reach + kBall) * kPerMeter)) {
                    best = std::min(best, std::max(static_cast<f32>(wall->distance) * kVoxel - kBall, 0.0f));
                }
                const auto keepOut = [&](const std::optional<voxel::RayHit>& hull) {
                    if (hull) {
                        best = std::min(best, std::max(static_cast<f32>(hull->distance) * kVoxel - kBall, 0.0f));
                    }
                };
                if (!boat) { // else sitting in it
                    keepOut(m_debris.RaycastBoat(ToVoxels(start), Direction(n), (reach + kBall) * kPerMeter));
                }
                if (!car) {
                    keepOut(m_debris.RaycastCar(ToVoxels(start), Direction(n), (reach + kBall) * kPerMeter));
                }
            }
            return best;
        };
        const XMVECTOR side = XMVectorSubtract(pivot, head);
        if (const f32 length = XMVectorGetX(XMVector3Length(side)); length > 1e-3f) {
            const XMVECTOR n = XMVectorScale(side, 1.0f / length);
            pivot = XMVectorAdd(head, XMVectorScale(n, free(head, n, length)));
        }
        const f32 room = free(pivot, XMVectorNegate(view), distance);
        // In at once, out slowly.
        m_cameraDistance = room < m_cameraDistance ? room : m_cameraDistance + (room - m_cameraDistance) * Near(dt, 5.0f);
        XMFLOAT3 eye, from;
        XMStoreFloat3(&from, pivot);
        XMStoreFloat3(&eye, XMVectorSubtract(pivot, XMVectorScale(view, m_cameraDistance)));
        const auto at = ToVoxels(eye);
        if (const auto surface = m_water.SurfaceAt(at[0], at[1], at[2]); surface && from.y > *surface * kVoxel) {
            eye.y = std::max(eye.y, *surface * kVoxel + 0.12f); // stays above the water
        }
        camera->SetPosition(eye);
        lens = eye;
        camera->SetYawPitch(m_yaw + shake * std::sin(m_shakeTime * 47.0f), m_pitch + shake * std::sin(m_shakeTime * 61.0f + 1.0f));
        visible = m_cameraDistance > 0.55f || boat;
    }
    visible = visible && !car; // behind dark glass
    if (visible) {
        m_rig->Show(hips, orientation, m_pose);
    } else {
        m_rig->Hide();
    }
    if (m_launcher && car && m_launcher->Carried()) {
        hips.y -= 1000.0f;
    }
    m_particles.clear();
    if (m_launcher) {
        m_launcher->Show(HeroRig::PlaceLauncher(hips, orientation, m_pose), lens, m_particles);
    }
}

bool Player::CarUsed() const {
    const auto car = m_debris.CarNow();
    return car && std::hypot(car->position.x - m_carPlace.x, car->position.z - m_carPlace.z) > 1.5f;
}

} // namespace nova
