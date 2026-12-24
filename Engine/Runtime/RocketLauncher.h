#pragma once

#include <DirectXMath.h>

#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include "Core/Error.h"
#include "Core/Types.h"
#include "Renderer/ObjectTransform.h"
#include "Runtime/FireEffects.h"
#include "Voxel/Materials.h"
#include "Voxel/VoxelRaycast.h"

namespace nova {

class Renderer;

// Models/rocket_launcher.rhai: both parts point to +z in cells of 24 voxels, their axis at x = 12, y = 14.
namespace launcher {
inline constexpr DirectX::XMFLOAT3 kRest{12.0f, 11.0f, 18.0f};     // lies on the shoulder
inline constexpr DirectX::XMFLOAT3 kTrigger{12.0f, 7.5f, 27.5f};   // right hand
inline constexpr DirectX::XMFLOAT3 kFrontGrip{12.0f, 7.5f, 34.5f}; // left hand
inline constexpr DirectX::XMFLOAT3 kMuzzle{12.0f, 14.0f, 41.0f};
inline constexpr DirectX::XMFLOAT3 kTail{12.0f, 14.0f, 0.0f};
inline constexpr f32 kLoadedShift = 18.0f; // the rocket's cell in the launcher's, when it is loaded
inline constexpr f32 kReloadSeconds = 0.95f;
} // namespace launcher

// A point of a placed part, given in its voxels.
[[nodiscard]] DirectX::XMFLOAT3 PointOn(const ObjectTransform& part, const DirectX::XMFLOAT3& voxels);

// Rockets in the air: where they fly and what they hit first. Positions are in voxels.
class RocketFlight {
public:
    static constexpr size_t kMaxRockets = 6;
    static constexpr f64 kMaxSeconds = 5.0; // then it blows itself up

    struct Rocket {
        voxel::VoxelSpacePoint position{}; // of its nose
        voxel::VoxelSpacePoint direction{};
        f64 speed = 0.0; // voxels per second
        f64 age = 0.0;
        f64 sinceTrail = 0.0; // voxels
    };
    struct Blast {
        voxel::VoxelSpacePoint point{};
        voxel::VoxelSpacePoint out{}; // away from what was hit
        bool water = false;
    };
    using FirstHit = std::function<std::optional<voxel::RayHit>(const voxel::VoxelSpacePoint& from, const voxel::VoxelSpacePoint& direction, f64 reach)>;
    using WaterSurface = std::function<std::optional<f32>(f64 x, f64 y, f64 z)>;

    bool Launch(const voxel::VoxelSpacePoint& from, const voxel::VoxelSpacePoint& direction);
    [[nodiscard]] std::vector<Blast> Update(f64 deltaSeconds, const FirstHit& firstHit, const WaterSurface& surface, FireEffects& effects);
    [[nodiscard]] std::span<const Rocket> Rockets() const { return m_rockets; }

private:
    std::vector<Rocket> m_rockets;
};

// The rocket launcher: lies somewhere until it is picked up, then is loaded without end. Draws itself,
// its rockets and their fire.
class RocketLauncher {
public:
    static Result<std::unique_ptr<RocketLauncher>> Create(const std::filesystem::path& model, voxel::MaterialRegistry& materials,
                                                          Renderer& renderer, RenderObjectId firstId);
    ~RocketLauncher();
    RocketLauncher(const RocketLauncher&) = delete;
    RocketLauncher& operator=(const RocketLauncher&) = delete;

    // Lays it down (meters, radians); it falls onto what is below.
    void Place(f32 x, f32 y, f32 z, f32 heading);
    void PickUp() { m_carried = true; }
    [[nodiscard]] bool Carried() const { return m_carried; }
    [[nodiscard]] bool InReach(const voxel::VoxelSpacePoint& feet) const;

    // `support`: height (voxels) of what is below a point, for the launcher on the ground.
    using Support = std::function<std::optional<f64>(const voxel::VoxelSpacePoint& from)>;
    [[nodiscard]] std::vector<RocketFlight::Blast> Update(f64 deltaSeconds, const RocketFlight::FirstHit& firstHit,
                                                          const RocketFlight::WaterSurface& surface, const Support& support);
    [[nodiscard]] bool Loaded() const { return m_sinceShot >= launcher::kReloadSeconds; }
    [[nodiscard]] f32 SinceShot() const { return m_sinceShot; }
    // From the launcher's present place; false while it is being loaded (`always`: someone else says it was).
    bool Fire(const voxel::VoxelSpacePoint& from, const voxel::VoxelSpacePoint& direction, bool always = false);
    void ShowBlast(const RocketFlight::Blast& blast, f32 radiusMeters);

    // `carried`: where the character has it (ignored while it lies on the ground).
    // Appends its fire and smoke to `particles`.
    void Show(const ObjectTransform& carried, const DirectX::XMFLOAT3& camera, std::vector<RubbleInstance>& particles);
    [[nodiscard]] const ObjectTransform& Transform() const { return m_transform; }
    void GatherLights(std::vector<FlashLight>& out) const;

private:
    RocketLauncher(Renderer& renderer, RenderObjectId firstId, const std::array<voxel::MaterialId, FireEffects::kPaints>& paints)
        : m_renderer(renderer), m_firstId(firstId), m_effects(paints) {}
    // Objects: the launcher, the loaded rocket, the flying ones.
    static constexpr size_t kObjects = 2 + RocketFlight::kMaxRockets;

    Renderer& m_renderer;
    RenderObjectId m_firstId;
    FireEffects m_effects;
    RocketFlight m_flight;
    ObjectTransform m_transform;

    DirectX::XMFLOAT3 m_place{}; // its axis, while it lies
    f32 m_heading = 0.0f;
    f32 m_fall = 0.0f; // m/s
    bool m_carried = false;
    f32 m_sinceShot = 1.0e6f;
};

} // namespace nova
