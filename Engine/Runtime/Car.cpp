#include "Runtime/Car.h"

#include <algorithm>
#include <cmath>
#include <unordered_map>

#include "Core/Log.h"
#include "Voxel/Fracture.h"
#include "Voxel/Materials.h"
#include "Voxel/VoxelConstants.h"
#include "Voxel/VoxelRaycast.h"
#include "Voxel/VoxelWorld.h"

using namespace DirectX;

namespace nova {
namespace {

constexpr f32 kVoxel = voxel::kDefaultVoxelSize;
constexpr f32 kGravity = 9.81f;

// Models/lamborghini.rhai, in voxels: `axle(137, 10); axle(32, 11);`, the wheels 26 and more off the middle.
constexpr f32 kMiddle = 42.0f, kHubHeight = 13.5f, kFrontAxle = 137.0f, kRearAxle = 32.0f;
constexpr f32 kWheelRadius = 13.6f, kWheelInside = 25.9f, kFrontWidth = 10.0f, kRearWidth = 11.0f;
// The lowest part of the wheels takes no part in crashes: it stands on the road.
constexpr f32 kFootShare = 0.45f;
constexpr f32 kMountLeft = 0.45f;  // a wheel breaks off when less than this much of what held it is left
constexpr f32 kEngineLeft = 0.6f;  // the engine stops
constexpr f32 kCrashJoules = 300.0f;
constexpr f32 kCrashOver = 0.4f;   // seconds without touching anything
constexpr u64 kSmallestPart = 6;   // voxels

struct Box {
    std::array<i32, 3> min, max; // max exclusive
};
// The arm and the spring that hold wheel `i`; the engine.
Box MountBox(size_t i) {
    const i32 z = static_cast<i32>(i < 2 ? kFrontAxle : kRearAxle);
    return i % 2 == 0 ? Box{{18, 8, z - 5}, {28, 20, z + 5}} : Box{{56, 8, z - 5}, {66, 20, z + 5}};
}
constexpr Box kEngineBox{{31, 9, 24}, {53, 24, 50}};

template <typename Fn> void ForCells(const voxel::DetachedCluster& g, const Box& b, Fn&& fn) {
    for (i32 y = std::max(b.min[1], 0); y < std::min(b.max[1], g.size[1]); ++y) {
        for (i32 z = std::max(b.min[2], 0); z < std::min(b.max[2], g.size[2]); ++z) {
            for (i32 x = std::max(b.min[0], 0); x < std::min(b.max[0], g.size[0]); ++x) {
                if (const size_t cell = g.Index(x, y, z); g.materials[cell] != voxel::kAirMaterial) {
                    fn(cell, x, y, z);
                }
            }
        }
    }
}
Box Whole(const voxel::DetachedCluster& g) { return {{0, 0, 0}, g.size}; }

u32 CountMount(const voxel::DetachedCluster& g, size_t wheel) {
    u32 n = 0;
    ForCells(g, MountBox(wheel), [&](size_t, i32, i32, i32) { ++n; });
    return n;
}

f32 EngineMass(const destruction::CrushBody& body) {
    f32 sum = 0.0f;
    ForCells(body.grid, kEngineBox, [&](size_t cell, i32, i32, i32) { sum += body.mass[cell]; });
    return sum;
}

// The car without its wheels, as it is shown.
voxel::DetachedCluster WithoutWheels(const voxel::DetachedCluster& g, const std::vector<u8>& isWheel) {
    voxel::DetachedCluster out = g;
    for (voxel::MaterialId& m : out.materials) {
        if (m != voxel::kAirMaterial && isWheel[m] != 0) {
            m = voxel::kAirMaterial;
            --out.voxelCount;
        }
    }
    return out;
}

// Of every voxel by itself, and the wheels that are on. (What the few boxes of the shape would give is not
// quite in the middle, and the car would pull to one side.)
physics::PhysicsWorld::MassDistribution Weigh(const destruction::CrushBody& body, const CarKit& kit, const std::array<bool, 4>& lost,
                                              const std::array<XMFLOAT3, 4>& pushed) {
    f64 sum = 0.0, first[3]{}, second[6]{};
    const auto add = [&](f64 m, const std::array<f64, 3>& p) {
        sum += m;
        for (size_t a = 0; a < 3; ++a) {
            first[a] += m * p[a];
            second[a] += m * p[a] * p[a];
        }
        second[3] += m * p[0] * p[1];
        second[4] += m * p[0] * p[2];
        second[5] += m * p[1] * p[2];
    };
    constexpr f64 v = static_cast<f64>(kVoxel);
    ForCells(body.grid, Whole(body.grid), [&](size_t cell, i32 x, i32 y, i32 z) {
        if (kit.isWheelMaterial[body.grid.materials[cell]] == 0) {
            add(static_cast<f64>(body.mass[cell]), {(x + 0.5) * v, (y + 0.5) * v, (z + 0.5) * v});
        }
    });
    f64 own[3]{};
    for (size_t i = 0; i < 4; ++i) {
        if (lost[i]) {
            continue;
        }
        const physics::BoxDesc& b = kit.wheels[i].box;
        const f64 m = static_cast<f64>(8.0f * b.halfExtents.x * b.halfExtents.y * b.halfExtents.z * b.density);
        add(m, {static_cast<f64>(b.center.x + pushed[i].x), static_cast<f64>(b.center.y), static_cast<f64>(b.center.z + pushed[i].z)});
        const f64 r2 = static_cast<f64>(kWheelRadius * kVoxel) * static_cast<f64>(kWheelRadius * kVoxel);
        own[0] += 0.6 * m * r2;
        own[1] += 0.35 * m * r2;
        own[2] += 0.35 * m * r2;
    }
    physics::PhysicsWorld::MassDistribution out;
    if (sum <= 0.0) {
        return out;
    }
    const f64 c[3]{first[0] / sum, first[1] / sum, first[2] / sum};
    f64 q[6]; // second moments around the center
    for (size_t a = 0; a < 3; ++a) {
        q[a] = second[a] - sum * c[a] * c[a];
    }
    q[3] = second[3] - sum * c[0] * c[1];
    q[4] = second[4] - sum * c[0] * c[2];
    q[5] = second[5] - sum * c[1] * c[2];
    out.mass = static_cast<f32>(sum);
    out.center = {static_cast<f32>(c[0]), static_cast<f32>(c[1]), static_cast<f32>(c[2])};
    out.inertia = {static_cast<f32>(q[1] + q[2] + own[0]), static_cast<f32>(q[0] + q[2] + own[1]), static_cast<f32>(q[0] + q[1] + own[2]),
                   static_cast<f32>(-q[3]), static_cast<f32>(-q[4]), static_cast<f32>(-q[5])};
    return out;
}

physics::BoxDesc Moved(physics::BoxDesc box, const XMFLOAT3& by) {
    box.center = {box.center.x + by.x, box.center.y + by.y, box.center.z + by.z};
    return box;
}

} // namespace

std::shared_ptr<const CarKit> MakeCarKit(voxel::DetachedCluster&& model, const voxel::MaterialRegistry& materials) {
    auto kit = std::make_shared<CarKit>();
    kit->isWheelMaterial.assign(materials.Count(), 0);
    voxel::DetachedCluster upper = model;
    upper.min = {0, 0, 0};
    for (size_t i = 0; i < 4; ++i) {
        CarKit::Wheel& wheel = kit->wheels[i];
        const bool front = i < 2, left = i % 2 == 0;
        const f32 axle = front ? kFrontAxle : kRearAxle;
        const f32 outer = kWheelInside + (front ? kFrontWidth : kRearWidth) + 0.6f;
        const f32 hubX = kMiddle + (left ? -1.0f : 1.0f) * 0.5f * (kWheelInside + outer - 0.5f);
        // Its voxels, in a grid of their own.
        const i32 x0 = static_cast<i32>(std::floor(left ? kMiddle - outer : kMiddle + kWheelInside));
        const i32 x1 = static_cast<i32>(std::ceil(left ? kMiddle - kWheelInside : kMiddle + outer));
        const Box around{{x0, 0, static_cast<i32>(axle - kWheelRadius) - 1}, {x1, static_cast<i32>(kHubHeight + kWheelRadius) + 2, static_cast<i32>(axle + kWheelRadius) + 2}};
        voxel::DetachedCluster& g = wheel.grid;
        g.size = {around.max[0] - around.min[0], around.max[1] - around.min[1], around.max[2] - around.min[2]};
        g.materials.assign(static_cast<size_t>(g.size[0]) * static_cast<size_t>(g.size[1]) * static_cast<size_t>(g.size[2]), voxel::kAirMaterial);
        f32 mass = 0.0f;
        ForCells(model, around, [&](size_t cell, i32 x, i32 y, i32 z) {
            const f32 dy = static_cast<f32>(y) + 0.5f - kHubHeight, dz = static_cast<f32>(z) + 0.5f - axle;
            const f32 out = std::abs(static_cast<f32>(x) + 0.5f - kMiddle);
            if (dy * dy + dz * dz > (kWheelRadius + 0.4f) * (kWheelRadius + 0.4f) || out < kWheelInside || out > outer) {
                return;
            }
            const voxel::MaterialId m = model.materials[cell];
            kit->isWheelMaterial[m] = 1;
            g.materials[g.Index(x - around.min[0], y - around.min[1], z - around.min[2])] = m;
            ++g.voxelCount;
            const voxel::MaterialDesc* d = materials.Find(m);
            mass += (d ? d->density : 1000.0f) * kVoxel * kVoxel * kVoxel;
            if (dy < -kFootShare * kWheelRadius) {
                upper.materials[cell] = voxel::kAirMaterial;
                --upper.voxelCount;
            }
        });
        const XMFLOAT3 hub{hubX * kVoxel, kHubHeight * kVoxel, axle * kVoxel};
        wheel.middle = {hub.x - static_cast<f32>(around.min[0]) * kVoxel, hub.y - static_cast<f32>(around.min[1]) * kVoxel,
                        hub.z - static_cast<f32>(around.min[2]) * kVoxel};
        wheel.box = {hub, {0.5f * (front ? kFrontWidth : kRearWidth) * kVoxel, 0.22f, 0.22f}};
        wheel.box.density = mass / (8.0f * wheel.box.halfExtents.x * wheel.box.halfExtents.y * wheel.box.halfExtents.z);
        wheel.meshes = MeshGrid(g);
        kit->spec.wheels[i].hub = hub;
        kit->spec.wheels[i].radius = kWheelRadius * kVoxel;
        kit->spec.wheels[i].front = front;
    }
    // (A cell can only be told from the wheels by its material once parts of them moved.)
    kit->crush = destruction::CrushBody(std::move(upper), materials);
    voxel::DetachedCluster body = WithoutWheels(kit->crush.grid, kit->isWheelMaterial);
    for (size_t i = 0; i < 4; ++i) {
        kit->wheels[i].mount = CountMount(body, i);
    }
    kit->engineMass = EngineMass(kit->crush);
    kit->body = PreparePiece(std::move(body), materials);
    for (const CarKit::Wheel& wheel : kit->wheels) {
        kit->body.shape.push_back(wheel.box);
    }
    kit->mass = Weigh(kit->crush, *kit, {}, {});
    return kit;
}

Car::Car(std::shared_ptr<const CarKit> kit, const voxel::MaterialRegistry& materials, const physics::MassProperties& mass)
    : m_kit(std::move(kit)), m_dynamics(m_kit->spec, mass), m_body(m_kit->crush), m_solver(materials) {
    for (const auto& [coord, mesh] : m_kit->body.meshes) {
        m_shownChunks.push_back(coord);
    }
}

Car::Motion Car::Step(const voxel::VoxelWorld& world, const physics::BodyState& state, const physics::MassProperties& mass, bool solid, f32 dt) {
    Motion motion;
    m_stepSeconds = dt;
    m_wheelsBefore = m_dynamics.Wheels();
    m_dynamics.SetEngineRuns(submerged < 0.6f && m_dynamics.EngineRuns());
    const physics::CarControls idle{.handbrake = true};
    const physics::RigidMotion now{state.position, state.rotation, state.centerOfMass, state.linearVelocity, state.angularVelocity};
    m_dynamics.Step(now, mass, driven ? controls : idle, dt,
                    [&](const XMFLOAT3& from, const XMFLOAT3& down, f32 reach) -> std::optional<physics::GroundContact> {
                        const auto hit = voxel::RaycastVoxels(world, {static_cast<f64>(from.x) / kVoxel, static_cast<f64>(from.y) / kVoxel, static_cast<f64>(from.z) / kVoxel},
                                                              {down.x, down.y, down.z}, static_cast<f64>(reach / kVoxel));
                        if (!hit || hit->normal == std::array<i32, 3>{}) { // inside something: the body's business
                            return std::nullopt;
                        }
                        return physics::GroundContact{static_cast<f32>(hit->distance) * kVoxel, m_solver.Friction(hit->value.material)};
                    },
                    motion.impulses);

    m_sinceTouch += dt;
    m_sinceCrash += dt;
    if (m_crash && m_sinceTouch > kCrashOver) {
        const CrashReport& c = *m_crash;
        NOVA_LOG_INFO("Crash: {:.0f} km/h with {:.0f} kg: {:.0f} kJ went into bending and breaking, at most {:.0f} g | {} cells of the car "
                      "pressed in, {} voxels of the world broken out", c.kmh, c.mass, c.kilojoules, c.peakG, c.cellsPressed, c.worldVoxels);
        m_lastCrash = std::exchange(m_crash, std::nullopt);
        m_sinceCrash = 0.0f;
    }
    if (solid) {
        return motion;
    }

    // Where all of that takes it, unless something is in the way.
    XMVECTOR v = XMVectorAdd(XMLoadFloat3(&state.linearVelocity), XMVectorSet(0, -kGravity * dt, 0, 0));
    XMVECTOR w = XMLoadFloat3(&state.angularVelocity);
    const XMVECTOR center = XMLoadFloat3(&state.centerOfMass), rotation = XMLoadFloat4(&state.rotation);
    for (const physics::AppliedImpulse& i : motion.impulses) {
        const XMVECTOR j = XMLoadFloat3(&i.impulse);
        v = XMVectorAdd(v, XMVectorScale(j, 1.0f / mass.mass));
        w = XMVectorAdd(w, physics::InverseInertia(mass, rotation, XMVector3Cross(XMVectorSubtract(XMLoadFloat3(&i.point), center), j)));
    }
    destruction::CrushMotion m;
    m.position = state.position;
    m.rotation = state.rotation;
    m.centerOfMass = state.centerOfMass;
    XMStoreFloat3(&m.velocity, v);
    XMStoreFloat3(&m.angularVelocity, w);
    m.mass = mass.mass;
    m.inertia = mass.inertia;
    m.inertiaFrame = mass.frame;
    const XMFLOAT3 before = m.velocity;
    destruction::CrushSolver::Result r = m_solver.Step(world, m_body, m, dt);
    if (!r.touched) {
        return motion;
    }
    motion.crashed = true;
    XMStoreFloat3(&motion.during, XMVectorScale(XMLoadFloat3(&r.travelled), 1.0f / dt));
    motion.after = m.velocity;
    motion.spin = m.angularVelocity;
    m_change += r.deformed ? 1u : 0u;
    NoteCrash(r, before, mass.mass, dt);
    if (!r.broken.voxels.empty()) {
        Damage damage{.velocity = r.broken.velocity};
        damage.voxels.reserve(r.broken.voxels.size());
        for (const auto& [voxel, material] : r.broken.voxels) {
            damage.voxels.push_back(voxel);
        }
        m_damage.push_back(std::move(damage));
    }
    AddCrumbs(r.crumbs);
    return motion;
}

void Car::NoteCrash(const destruction::CrushSolver::Result& r, const XMFLOAT3& velocity, f32 mass, f32 dt) {
    if (!m_crash) {
        if (r.energy < kCrashJoules) {
            return; // scrapes along
        }
        m_crash = CrashReport{.kmh = XMVectorGetX(XMVector3Length(XMLoadFloat3(&velocity))) * 3.6f, .mass = mass};
    }
    m_sinceTouch = r.energy > 1.0f * dt * mass ? 0.0f : m_sinceTouch;
    m_crash->kilojoules += r.energy / 1000.0f;
    m_crash->peakG = std::max(m_crash->peakG, r.deceleration / kGravity);
    m_crash->cellsPressed += r.cellsPressed;
    m_crash->worldVoxels += r.broken.voxels.size();
}

void Car::AddCrumbs(const std::vector<destruction::CrushSolver::Crumb>& crumbs) {
    if (crumbs.empty()) {
        return;
    }
    std::array<i32, 3> low{INT32_MAX, INT32_MAX, INT32_MAX}, high{INT32_MIN, INT32_MIN, INT32_MIN};
    const auto cellOf = [](const XMFLOAT3& p) {
        return std::array<i32, 3>{static_cast<i32>(std::floor(p.x / kVoxel)), static_cast<i32>(std::floor(p.y / kVoxel)), static_cast<i32>(std::floor(p.z / kVoxel))};
    };
    XMVECTOR speed = XMVectorZero();
    for (const auto& c : crumbs) {
        const auto at = cellOf(c.position);
        for (size_t a = 0; a < 3; ++a) {
            low[a] = std::min(low[a], at[a]);
            high[a] = std::max(high[a], at[a]);
        }
        speed = XMVectorAdd(speed, XMLoadFloat3(&c.velocity));
    }
    auto grid = std::make_shared<voxel::DetachedCluster>();
    grid->size = {high[0] - low[0] + 1, high[1] - low[1] + 1, high[2] - low[2] + 1};
    grid->materials.assign(static_cast<size_t>(grid->size[0]) * static_cast<size_t>(grid->size[1]) * static_cast<size_t>(grid->size[2]), voxel::kAirMaterial);
    for (const auto& c : crumbs) {
        const auto at = cellOf(c.position);
        voxel::MaterialId& m = grid->materials[grid->Index(at[0] - low[0], at[1] - low[1], at[2] - low[2])];
        grid->voxelCount += m == voxel::kAirMaterial ? 1u : 0u;
        m = c.material;
    }
    speed = XMVectorScale(speed, 1.0f / (static_cast<f32>(crumbs.size()) * kVoxel));
    m_crumbs.push_back({.voxels = std::move(grid),
                        .origin = {static_cast<f32>(low[0]), static_cast<f32>(low[1]), static_cast<f32>(low[2])},
                        .velocity = {XMVectorGetX(speed), XMVectorGetY(speed), XMVectorGetZ(speed)},
                        .colorOrigin = {low[0], low[1], low[2]}});
}

void Car::Dent(const physics::BodyState& state, const XMFLOAT3& point, f32 joules) {
    const XMVECTOR rotation = XMLoadFloat4(&state.rotation);
    const XMVECTOR at = XMVector3InverseRotate(XMVectorSubtract(XMLoadFloat3(&point), XMLoadFloat3(&state.position)), rotation);
    const XMVECTOR in = XMVectorSubtract(XMVector3InverseRotate(XMVectorSubtract(XMLoadFloat3(&state.centerOfMass), XMLoadFloat3(&state.position)), rotation), at);
    destruction::CrushMotion m;
    m.position = state.position;
    m.rotation = state.rotation;
    m.velocity = state.linearVelocity;
    const auto r = m_solver.Dent(m_body, {XMVectorGetX(at) / kVoxel, XMVectorGetY(at) / kVoxel, XMVectorGetZ(at) / kVoxel},
                                 {XMVectorGetX(in), XMVectorGetY(in), XMVectorGetZ(in)}, joules, m);
    m_change += r.deformed ? 1u : 0u;
    AddCrumbs(r.crumbs);
}

void Car::TakeAway(const voxel::DetachedCluster& before, const voxel::DetachedCluster& after, voxel::VoxelCoord offset) {
    voxel::DetachedCluster& g = m_body.grid;
    ForCells(before, Whole(before), [&](size_t cell, i32 x, i32 y, i32 z) {
        const i32 ax = x - offset.x, ay = y - offset.y, az = z - offset.z;
        const bool kept = ax >= 0 && ay >= 0 && az >= 0 && ax < after.size[0] && ay < after.size[1] && az < after.size[2] &&
                          after.materials[after.Index(ax, ay, az)] != voxel::kAirMaterial;
        if (!kept && g.materials[cell] != voxel::kAirMaterial) {
            g.materials[cell] = voxel::kAirMaterial;
            m_body.mass[cell] = m_body.crush[cell] = 0.0f;
            --g.voxelCount;
        }
    });
    m_solver.Refresh();
    ++m_change;
}

void Car::StartRefresh(jobs::JobSystem& jobs, const voxel::MaterialRegistry& materials) {
    if (m_refresh || m_shownChange == m_change) {
        return;
    }
    m_refresh = std::make_unique<RefreshTask>();
    m_refresh->body = m_body;
    m_refresh->change = m_change;
    m_refresh->had = m_shownChunks;
    m_refresh->materials = materials;
    for (size_t i = 0; i < 4; ++i) {
        m_refresh->lost[i] = m_dynamics.Wheels()[i].lost;
    }
    m_refresh->job = jobs.Submit([task = m_refresh.get(), kit = m_kit] { Refresh(*task, *kit); }, {}, jobs::JobPriority::High);
}

void Car::Refresh(RefreshTask& task, const CarKit& kit) {
    voxel::DetachedCluster& g = task.body.grid;
    voxel::DetachedCluster shown = WithoutWheels(g, kit.isWheelMaterial);
    // What nothing holds any more falls off.
    std::vector<voxel::DetachedCluster> parts = voxel::SplitIntoFragments(shown, 1, 0);
    const auto largest = std::ranges::max_element(parts, {}, &voxel::DetachedCluster::voxelCount);
    for (voxel::DetachedCluster& part : parts) {
        if (&part == &*largest || part.voxelCount < kSmallestPart) {
            continue; // (a few loose cells stay where they are)
        }
        const voxel::VoxelCoord offset = part.min;
        std::vector<f32> mass(part.materials.size(), 0.0f);
        ForCells(part, Whole(part), [&](size_t cell, i32 x, i32 y, i32 z) {
            const size_t of = g.Index(offset.x + x, offset.y + y, offset.z + z);
            mass[cell] = task.body.mass[of];
            shown.materials[of] = g.materials[of] = voxel::kAirMaterial;
            --shown.voxelCount;
            --g.voxelCount;
        });
        part.min = {0, 0, 0};
        task.result.parts.push_back({offset, PreparePiece(std::move(part), task.materials, mass)});
    }

    // The wheels: held by enough? And pushed out of what is pressed against them.
    std::array<std::array<i32, 4>, 4> lane; // left, right, back, front ends of the car at each wheel
    for (size_t i = 0; i < 4; ++i) {
        task.mounts[i] = CountMount(shown, i);
        const XMFLOAT3& hub = kit.spec.wheels[i].hub;
        const i32 hx = static_cast<i32>(hub.x / kVoxel), hz = static_cast<i32>(hub.z / kVoxel);
        lane[i] = {INT32_MAX, INT32_MIN, INT32_MAX, INT32_MIN};
        ForCells(g, {{hx - 4, 10, 0}, {hx + 4, 26, g.size[2]}}, [&](size_t, i32, i32, i32 z) {
            lane[i][2] = std::min(lane[i][2], z);
            lane[i][3] = std::max(lane[i][3], z + 1);
        });
        ForCells(g, {{0, 10, hz - 8}, {g.size[0], 26, hz + 8}}, [&](size_t, i32 x, i32, i32) {
            lane[i][0] = std::min(lane[i][0], x);
            lane[i][1] = std::max(lane[i][1], x + 1);
        });
        XMFLOAT3 push{};
        if (lane[i][3] > lane[i][2]) {
            push.z = std::min(static_cast<f32>(lane[i][3]) * kVoxel - (hub.z + kit.spec.wheels[i].radius), 0.0f) +
                     std::max(static_cast<f32>(lane[i][2]) * kVoxel - (hub.z - kit.spec.wheels[i].radius), 0.0f);
        }
        if (lane[i][1] > lane[i][0]) {
            const f32 half = kit.wheels[i].box.halfExtents.x;
            push.x = i % 2 == 0 ? std::max(static_cast<f32>(lane[i][0]) * kVoxel - (hub.x - half) - kVoxel, 0.0f)
                                : std::min(static_cast<f32>(lane[i][1]) * kVoxel - (hub.x + half) + kVoxel, 0.0f);
        }
        task.pushed[i] = push;
        if (!task.lost[i] && static_cast<f32>(task.mounts[i]) < kMountLeft * static_cast<f32>(kit.wheels[i].mount)) {
            task.result.lostWheels.push_back(i);
            task.lost[i] = true;
        }
    }
    task.engineMass = EngineMass(task.body);

    task.result.body = PreparePiece(std::move(shown), task.materials, task.body.mass);
    for (size_t i = 0; i < 4; ++i) {
        if (!task.lost[i]) {
            task.result.body.shape.push_back(Moved(kit.wheels[i].box, task.pushed[i]));
        }
    }
    task.result.mass = Weigh(task.body, kit, task.lost, task.pushed);
    for (const voxel::ChunkCoord& c : task.had) {
        if (std::ranges::none_of(task.result.body.meshes, [&](const auto& m) { return m.first == c; })) {
            task.result.gone.push_back(c);
        }
    }
}

std::optional<Car::Refreshed> Car::TakeRefreshed() {
    if (!m_refresh || !m_refresh->job.IsComplete()) {
        return std::nullopt;
    }
    const std::unique_ptr<RefreshTask> task = std::move(m_refresh);
    m_shownChange = task->change;
    m_shownChunks.clear();
    for (const auto& [coord, mesh] : task->result.body.meshes) {
        m_shownChunks.push_back(coord);
    }
    for (const Refreshed::Part& part : task->result.parts) { // no longer the car's
        const voxel::DetachedCluster& p = *part.piece.grid;
        ForCells(p, Whole(p), [&](size_t, i32 x, i32 y, i32 z) {
            const size_t cell = m_body.grid.Index(part.offset.x + x, part.offset.y + y, part.offset.z + z);
            if (m_body.grid.materials[cell] != voxel::kAirMaterial) {
                m_body.grid.materials[cell] = voxel::kAirMaterial;
                m_body.mass[cell] = m_body.crush[cell] = 0.0f;
                --m_body.grid.voxelCount;
            }
        });
        m_solver.Refresh();
    }
    m_pushed = task->pushed;
    for (size_t i = 0; i < 4; ++i) {
        const XMFLOAT3& hub = m_kit->spec.wheels[i].hub;
        m_dynamics.SetHub(i, {hub.x + m_pushed[i].x, hub.y, hub.z + m_pushed[i].z});
    }
    for (const size_t i : task->result.lostWheels) {
        m_dynamics.LoseWheel(i);
        // Its cells in the body go with it.
        const Box around{{i % 2 == 0 ? 0 : static_cast<i32>(kMiddle), 0, static_cast<i32>((i < 2 ? kFrontAxle : kRearAxle) - 2.0f * kWheelRadius)},
                         {i % 2 == 0 ? static_cast<i32>(kMiddle) : m_body.grid.size[0], m_body.grid.size[1],
                          static_cast<i32>((i < 2 ? kFrontAxle : kRearAxle) + 2.0f * kWheelRadius)}};
        ForCells(m_body.grid, around, [&](size_t cell, i32, i32, i32) {
            if (m_kit->isWheelMaterial[m_body.grid.materials[cell]] != 0) {
                m_body.grid.materials[cell] = voxel::kAirMaterial;
                m_body.mass[cell] = m_body.crush[cell] = 0.0f;
                --m_body.grid.voxelCount;
            }
        });
        m_solver.Refresh();
    }
    if (task->engineMass < kEngineLeft * m_kit->engineMass && m_dynamics.EngineRuns()) {
        m_dynamics.SetEngineRuns(false);
        NOVA_LOG_INFO("The engine of the car is destroyed");
    }
    return std::move(task->result);
}

void Car::WaitForJob(jobs::JobSystem& jobs) {
    if (m_refresh) {
        jobs.Wait(m_refresh->job);
    }
}

std::pair<XMFLOAT3, XMFLOAT4> Car::WheelPose(size_t i, f32 behind) const {
    const auto &now = m_dynamics.Wheels()[i], &before = m_wheelsBefore[i];
    const f32 t = std::clamp(behind / m_stepSeconds, 0.0f, 1.0f);
    const XMFLOAT3& hub = m_dynamics.Spec().wheels[i].hub;
    const XMFLOAT3 middle{hub.x, hub.y + std::lerp(now.lift, before.lift, t), hub.z};
    XMFLOAT4 rotation;
    XMStoreFloat4(&rotation, XMQuaternionMultiply(XMQuaternionRotationAxis(XMVectorSet(1, 0, 0, 0), now.angle - now.spin * behind),
                                                  XMQuaternionRotationAxis(XMVectorSet(0, 1, 0, 0), std::lerp(now.steer, before.steer, t))));
    return {middle, rotation};
}

} // namespace nova
