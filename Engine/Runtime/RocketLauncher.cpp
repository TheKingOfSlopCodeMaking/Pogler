#include "Runtime/RocketLauncher.h"

#include <algorithm>
#include <cmath>
#include <string_view>

#include "Interop/ModelFile.h"
#include "Renderer/Renderer.h"
#include "Runtime/DebrisSystem.h"
#include "Voxel/Model.h"
#include "Voxel/VoxelConstants.h"

using namespace DirectX;

namespace nova {
namespace {

constexpr f32 kVoxel = voxel::kDefaultVoxelSize;
constexpr f64 kPerMeter = 1.0 / static_cast<f64>(kVoxel);
constexpr i32 kCell = 24;
constexpr f32 kNose = 36.0f;            // of the rocket in its cell
constexpr f32 kNozzle = 8.0f;
constexpr f32 kLyingHeight = 0.11f;     // of the axis above the ground, on its side
constexpr f32 kReach = 1.7f;            // meters
constexpr f64 kStartSpeed = 14.0 * kPerMeter, kTopSpeed = 48.0 * kPerMeter, kThrust = 90.0 * kPerMeter;
constexpr f64 kTrailStep = 0.2 * kPerMeter;
// While it is loaded the rocket slides in from the front.
constexpr f32 kSlideStart = 0.42f, kSlideEnd = 0.88f, kSlideLength = 13.0f;

XMFLOAT3 ToMeters(const voxel::VoxelSpacePoint& p) {
    return {static_cast<f32>(p[0]) * kVoxel, static_cast<f32>(p[1]) * kVoxel, static_cast<f32>(p[2]) * kVoxel};
}
XMFLOAT3 Direction(const voxel::VoxelSpacePoint& p) { return {static_cast<f32>(p[0]), static_cast<f32>(p[1]), static_cast<f32>(p[2])}; }
voxel::VoxelSpacePoint Along(const voxel::VoxelSpacePoint& p, const voxel::VoxelSpacePoint& d, f64 t) {
    return {p[0] + d[0] * t, p[1] + d[1] * t, p[2] + d[2] * t};
}

// Where the corner of a part's grid is when its voxel point `anchor` is at `at` (meters).
ObjectTransform Anchored(FXMVECTOR at, const XMFLOAT3& anchor, FXMVECTOR rotation, i32 cell) {
    XMFLOAT3 corner;
    XMStoreFloat3(&corner, XMVectorSubtract(at, XMVector3Rotate(XMVectorScale(XMLoadFloat3(&anchor), kVoxel), rotation)));
    ObjectTransform t;
    t.position = {corner.x, corner.y, corner.z};
    XMStoreFloat4(&t.rotation, XMQuaternionNormalize(rotation));
    t.colorOrigin = {cell * kCell, 0, 0};
    return t;
}

const ObjectTransform kHidden{{0.0, -1000.0, 0.0}, {0, 0, 0, 1}, {}};

} // namespace

XMFLOAT3 PointOn(const ObjectTransform& part, const XMFLOAT3& voxels) {
    XMFLOAT3 p;
    XMStoreFloat3(&p, XMVector3Rotate(XMVectorScale(XMLoadFloat3(&voxels), kVoxel), XMLoadFloat4(&part.rotation)));
    return {static_cast<f32>(part.position[0]) + p.x, static_cast<f32>(part.position[1]) + p.y, static_cast<f32>(part.position[2]) + p.z};
}

bool RocketFlight::Launch(const voxel::VoxelSpacePoint& from, const voxel::VoxelSpacePoint& direction) {
    if (m_rockets.size() >= kMaxRockets) {
        return false;
    }
    m_rockets.push_back({from, direction, kStartSpeed});
    return true;
}

std::vector<RocketFlight::Blast> RocketFlight::Update(f64 dt, const FirstHit& firstHit, const WaterSurface& surface, FireEffects& effects) {
    std::vector<Blast> blasts;
    std::erase_if(m_rockets, [&](Rocket& r) {
        r.age += dt;
        r.speed = std::min(r.speed + kThrust * dt, kTopSpeed);
        f64 step = r.speed * dt;
        std::optional<Blast> blast;
        if (const auto hit = firstHit(r.position, r.direction, step)) {
            step = hit->distance;
            blast = Blast{hit->point, {static_cast<f64>(hit->normal[0]), static_cast<f64>(hit->normal[1]), static_cast<f64>(hit->normal[2])}, false};
            if (hit->normal == std::array<i32, 3>{}) {
                blast->out = {-r.direction[0], -r.direction[1], -r.direction[2]};
            }
        }
        const voxel::VoxelSpacePoint end = Along(r.position, r.direction, step);
        if (const auto top = surface(end[0], end[1], end[2]); top && r.direction[1] < 0.0 && r.position[1] > static_cast<f64>(*top) &&
                                                              end[1] <= static_cast<f64>(*top)) {
            step = (static_cast<f64>(*top) - r.position[1]) / r.direction[1];
            blast = Blast{Along(r.position, r.direction, step), {0.0, 1.0, 0.0}, true};
        }
        if (!blast && r.age >= kMaxSeconds) {
            blast = Blast{end, {0.0, 1.0, 0.0}, false};
        }
        const XMFLOAT3 direction = Direction(r.direction);
        for (r.sinceTrail += step; r.sinceTrail >= kTrailStep; r.sinceTrail -= kTrailStep) {
            // The nozzle is behind the nose.
            effects.Trail(ToMeters(Along(r.position, r.direction, step - r.sinceTrail - static_cast<f64>(kNose - kNozzle))), direction);
        }
        r.position = Along(r.position, r.direction, step);
        if (blast) {
            blasts.push_back(*blast);
        }
        return blast.has_value();
    });
    return blasts;
}

Result<std::unique_ptr<RocketLauncher>> RocketLauncher::Create(const std::filesystem::path& path, voxel::MaterialRegistry& materials,
                                                                Renderer& renderer, RenderObjectId firstId) {
    auto model = interop::LoadModel(path);
    if (!model) {
        return std::unexpected(model.error());
    }
    if (model->size[0] != 2 * kCell) {
        return MakeError("{}: a launcher and its rocket stand in two cells of 24 voxels (see Models/rocket_launcher.rhai)", path.string());
    }
    const auto ids = voxel::RegisterModelPalette(materials, *model);
    if (!ids) {
        return std::unexpected(ids.error());
    }
    constexpr std::array<std::string_view, FireEffects::kPaints> kNames{"fire_white", "fire_yellow", "fire_orange", "fire_red",
                                                                         "smoke_dark", "smoke_grey",  "smoke_light", "spray"};
    std::array<voxel::MaterialId, FireEffects::kPaints> paints{};
    for (size_t i = 0; i < kNames.size(); ++i) {
        const auto found = std::ranges::find(model->palette, kNames[i], &voxel::ModelColor::name);
        if (found == model->palette.end()) {
            return MakeError("{}: the material '{}' is missing", path.string(), kNames[i]);
        }
        paints[i] = (*ids)[static_cast<size_t>(found - model->palette.begin()) + 1];
    }
    std::unique_ptr<RocketLauncher> made(new RocketLauncher(renderer, firstId, paints));
    for (size_t object = 0; object < kObjects; ++object) {
        const i32 cell = object == 0 ? 0 : 1;
        const voxel::DetachedCluster grid =
            voxel::CutFromModel(*model, *ids, {cell * kCell, 0, 0},
                                {(cell + 1) * kCell, static_cast<i32>(model->size[1]), static_cast<i32>(model->size[2])});
        for (auto& [coord, mesh] : MeshGrid(grid)) {
            renderer.UploadObjectMesh(firstId + object, coord, std::move(mesh));
        }
        renderer.SetObjectTransform(firstId + object, kHidden);
    }
    return made;
}

RocketLauncher::~RocketLauncher() {
    for (size_t object = 0; object < kObjects; ++object) {
        m_renderer.RemoveObject(m_firstId + object);
    }
}

void RocketLauncher::Place(f32 x, f32 y, f32 z, f32 heading) {
    m_place = {x, y, z};
    m_heading = heading;
    m_fall = 0.0f;
    m_carried = false;
}

bool RocketLauncher::InReach(const voxel::VoxelSpacePoint& feet) const {
    const XMFLOAT3 f = ToMeters(feet);
    return !m_carried && std::hypot(f.x - m_place.x, f.z - m_place.z) < kReach && std::abs(f.y - m_place.y) < 1.5f;
}

std::vector<RocketFlight::Blast> RocketLauncher::Update(f64 dt, const RocketFlight::FirstHit& firstHit,
                                                        const RocketFlight::WaterSurface& surface, const Support& support) {
    m_sinceShot += static_cast<f32>(dt);
    if (!m_carried) { // rests on the ground, falls when that is gone, floats
        const voxel::VoxelSpacePoint at{m_place.x * kPerMeter, m_place.y * kPerMeter, m_place.z * kPerMeter};
        const auto below = support(at);
        const auto top = surface(at[0], at[1], at[2]);
        f32 rest = below ? static_cast<f32>(*below) * kVoxel + kLyingHeight : -1.0e6f;
        if (top) {
            rest = std::max(rest, *top * kVoxel + 0.02f);
        }
        m_fall += 9.8f * static_cast<f32>(dt);
        m_place.y -= m_fall * static_cast<f32>(dt);
        if (m_place.y <= rest) {
            m_place.y = std::min(rest, m_place.y + m_fall * static_cast<f32>(dt) + 1.5f * static_cast<f32>(dt)); // lifted gently
            m_fall = 0.0f;
        }
    }
    m_effects.Update(dt);
    return m_flight.Update(dt, firstHit, surface, m_effects);
}

bool RocketLauncher::Fire(const voxel::VoxelSpacePoint& from, const voxel::VoxelSpacePoint& direction, bool always) {
    if ((!Loaded() && !always) || !m_flight.Launch(from, direction)) {
        return false;
    }
    m_sinceShot = 0.0f;
    m_effects.Launch(PointOn(m_transform, launcher::kMuzzle), PointOn(m_transform, launcher::kTail), Direction(direction));
    return true;
}

void RocketLauncher::ShowBlast(const RocketFlight::Blast& blast, f32 radiusMeters) {
    m_effects.Explosion(ToMeters(blast.point), Direction(blast.out), radiusMeters, blast.water);
}

void RocketLauncher::Show(const ObjectTransform& carried, const XMFLOAT3& camera, std::vector<RubbleInstance>& particles) {
    if (m_carried) {
        m_transform = carried;
    } else { // on its side, the scope up
        const XMVECTOR lying = XMQuaternionMultiply(XMQuaternionRotationAxis(XMVectorSet(0, 0, 1, 0), -XM_PIDIV2),
                                                    XMQuaternionRotationAxis(XMVectorSet(0, 1, 0, 0), m_heading));
        m_transform = Anchored(XMLoadFloat3(&m_place), {12.0f, 14.0f, 20.0f}, lying, 0);
    }
    m_renderer.SetObjectTransform(m_firstId, m_transform);

    // The next rocket slides into the tube.
    const f32 load = m_sinceShot / launcher::kReloadSeconds;
    ObjectTransform loaded = kHidden;
    if (load >= kSlideStart) {
        const f32 t = std::clamp((load - kSlideStart) / (kSlideEnd - kSlideStart), 0.0f, 1.0f);
        const XMFLOAT3 corner = PointOn(m_transform, {0.0f, 0.0f, launcher::kLoadedShift + kSlideLength * (1.0f - t) * (1.0f - t)});
        loaded = {{corner.x, corner.y, corner.z}, m_transform.rotation, {kCell, 0, 0}};
    }
    m_renderer.SetObjectTransform(m_firstId + 1, loaded);

    const auto rockets = m_flight.Rockets();
    for (size_t i = 0; i < RocketFlight::kMaxRockets; ++i) {
        ObjectTransform t = kHidden;
        if (i < rockets.size()) {
            const XMFLOAT3 at = ToMeters(rockets[i].position), d = Direction(rockets[i].direction);
            const XMVECTOR turn = XMQuaternionMultiply(
                XMQuaternionRotationAxis(XMVectorSet(0, 0, 1, 0), static_cast<f32>(rockets[i].age) * 9.0f), // spins
                XMQuaternionMultiply(XMQuaternionRotationAxis(XMVectorSet(1, 0, 0, 0), -std::asin(std::clamp(d.y, -1.0f, 1.0f))),
                                     XMQuaternionRotationAxis(XMVectorSet(0, 1, 0, 0), std::atan2(d.x, d.z))));
            t = Anchored(XMLoadFloat3(&at), {12.0f, 14.0f, kNose}, turn, 1);
        }
        m_renderer.SetObjectTransform(m_firstId + 2 + i, t);
    }
    m_effects.Gather(camera, particles);
}

void RocketLauncher::GatherLights(std::vector<FlashLight>& out) const {
    m_effects.GatherLights(out);
    for (const RocketFlight::Rocket& r : m_flight.Rockets()) {
        out.push_back({ToMeters(Along(r.position, r.direction, -static_cast<f64>(kNose))), 6.0f, {9.0f, 5.0f, 2.0f}});
    }
    std::ranges::sort(out, std::ranges::greater{}, [](const FlashLight& l) { return l.color.x * l.radius; });
}

} // namespace nova
