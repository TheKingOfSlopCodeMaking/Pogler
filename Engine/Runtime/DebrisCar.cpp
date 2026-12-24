// The part of the DebrisSystem that drives the car: one of its pieces, moved by its own wheels (Car).
#include <algorithm>
#include <cmath>
#include <limits>

#include "Core/Log.h"
#include "Physics/PhysicsWorld.h"
#include "Renderer/Renderer.h"
#include "Runtime/DebrisSystem.h"
#include "Runtime/WorldSystem.h"
#include "Voxel/Fracture.h"
#include "Voxel/VoxelConstants.h"

using namespace DirectX;

namespace nova {
namespace {

constexpr f32 kVoxel = voxel::kDefaultVoxelSize;
constexpr f32 kGhostSpeed = 2.0f;      // m/s: from here on the CrushSolver decides what stops it,
constexpr f32 kSolidSpeed = 1.0f;      // below this PhysX
constexpr f32 kDentJoules = 150.0f;
constexpr u32 kCarGroup = 0x8000'0000;
constexpr u32 kPartGroupSteps = 30;    // what falls off passes through the car for this long
constexpr f32 kStillSpeed = 0.04f;     // m/s
constexpr u32 kStillSteps = 40;
constexpr f64 kSamePlace = 6.0;        // meters: a new car takes the place of the old one

f32 Length(const XMFLOAT3& v) { return XMVectorGetX(XMVector3Length(XMLoadFloat3(&v))); }

} // namespace

size_t DebrisSystem::CarIndex() const {
    const auto it = std::ranges::find_if(m_pieces, &Piece::car);
    return static_cast<size_t>(it - m_pieces.begin());
}

bool DebrisSystem::SpawnCar(std::shared_ptr<const CarKit> kit, const XMFLOAT3& position, f32 heading) {
    FinishStepNow();
    if (m_car) {
        const XMFLOAT3 old = m_pieces[CarIndex()].currentPosition;
        if (std::hypot(old.x - position.x, old.y - position.y, old.z - position.z) < kSamePlace) {
            RemovePiece(CarIndex());
        } else {
            AbandonCar();
        }
    }
    physics::DynamicBodyDesc desc;
    desc.position = position;
    XMStoreFloat4(&desc.rotation, XMQuaternionRotationRollPitchYaw(0.0f, heading, 0.0f));
    desc.group = kCarGroup; // together with what falls off it, for a moment
    PreparedPiece body = kit->body;
    if (!CreatePreparedPiece(std::move(body), {0, 0, 0}, desc, 0)) {
        return false;
    }
    Piece& piece = m_pieces.back();
    piece.car = true;
    piece.breakSpeed = std::numeric_limits<f32>::max();
    m_physics.SetDamping(piece.body, 0.0f, 0.05f);
    m_physics.SetMass(piece.body, kit->mass);
    piece.mass = kit->mass.mass;
    m_car = std::make_unique<Car>(std::move(kit), m_materials, m_physics.GetMassProperties(piece.body));
    m_carGhost = m_carReady = false;
    m_carStill = 0;
    m_carAfter.reset();
    for (size_t i = 0; i < 4; ++i) {
        for (const auto& [coord, mesh] : m_car->Kit().wheels[i].meshes) {
            voxel::ChunkMeshData copy = mesh;
            m_renderer.UploadObjectMesh(kCarWheelIds + i, coord, std::move(copy));
        }
    }
    NOVA_LOG_INFO("Car: {:.0f} kg, {} voxels", piece.mass, piece.voxels->voxelCount);
    return true;
}

std::optional<DebrisSystem::CarState> DebrisSystem::CarNow() const {
    if (!m_car) {
        return std::nullopt;
    }
    const Piece& piece = m_pieces[CarIndex()];
    CarState state;
    XMStoreFloat3(&state.position, XMVectorLerp(XMLoadFloat3(&piece.previousPosition), XMLoadFloat3(&piece.currentPosition), m_renderAlpha));
    XMStoreFloat4(&state.rotation, XMQuaternionNormalize(XMQuaternionSlerp(XMLoadFloat4(&piece.previousRotation),
                                                                           XMLoadFloat4(&piece.currentRotation), m_renderAlpha)));
    state.velocity = piece.lastVelocity;
    state.mass = piece.mass;
    state.car = m_car.get();
    return state;
}

void DebrisSystem::SetCarControls(const physics::CarControls& controls, bool driven) {
    if (m_car) {
        m_car->controls = controls;
        m_car->driven = driven;
    }
}

// Removes the wheels' objects and the car itself; its body stays or goes, as the caller likes.
void DebrisSystem::DropCar() {
    if (!m_car) {
        return;
    }
    m_car->WaitForJob(m_jobs);
    for (size_t i = 0; i < 4; ++i) {
        m_renderer.RemoveObject(kCarWheelIds + i);
    }
    m_car.reset();
    m_carAfter.reset();
}

// A wheel that nothing holds: a piece like others.
void DebrisSystem::LoosenWheel(size_t i, const physics::BodyState& state) {
    m_renderer.RemoveObject(kCarWheelIds + i);
    const CarKit::Wheel& wheel = m_car->Kit().wheels[i];
    const auto [middle, turn] = m_car->WheelPose(i, 0.0f);
    const XMVECTOR body = XMLoadFloat4(&state.rotation);
    const XMVECTOR rotation = XMQuaternionNormalize(XMQuaternionMultiply(XMLoadFloat4(&turn), body));
    const XMVECTOR arm = XMVectorSubtract(XMVectorAdd(XMLoadFloat3(&state.position), XMVector3Rotate(XMLoadFloat3(&middle), body)), XMLoadFloat3(&state.centerOfMass));
    const XMVECTOR axle = XMVector3Rotate(XMVectorSet(1, 0, 0, 0), rotation);
    physics::DynamicBodyDesc desc;
    XMStoreFloat3(&desc.position, XMVectorSubtract(XMVectorAdd(XMLoadFloat3(&state.centerOfMass), arm), XMVector3Rotate(XMLoadFloat3(&wheel.middle), rotation)));
    XMStoreFloat4(&desc.rotation, rotation);
    XMStoreFloat3(&desc.linearVelocity, XMVectorAdd(XMLoadFloat3(&state.linearVelocity), XMVector3Cross(XMLoadFloat3(&state.angularVelocity), arm)));
    XMStoreFloat3(&desc.angularVelocity, XMVectorAdd(XMLoadFloat3(&state.angularVelocity), XMVectorScale(axle, m_car->Dynamics().Wheels()[i].spin)));
    voxel::DetachedCluster grid = wheel.grid;
    desc.group = kCarGroup;
    if (CreatePiece(std::move(grid), {0, 0, 0}, desc, 1)) {
        m_pieces.back().groupSteps = kPartGroupSteps;
        m_pieces.back().breakSpeed = std::numeric_limits<f32>::max(); // rubber
    }
}

// The car is only a wreck from now on: debris like everything else.
void DebrisSystem::AbandonCar() {
    const size_t index = CarIndex();
    const physics::BodyState state = m_physics.GetState(m_pieces[index].body);
    m_physics.LeaveGroup(m_pieces[index].body); // and is no ghost any more
    m_physics.SetDamping(m_pieces[index].body, 0.05f, 0.3f);
    const PreparedPiece whole = PreparePiece(voxel::DetachedCluster(*m_pieces[index].voxels), m_materials);
    m_physics.ReplaceBoxes(m_pieces[index].body, whole.shape);
    Piece& piece = m_pieces[index];
    piece.car = false;
    piece.mass = m_physics.GetMass(piece.body);
    piece.breakSpeed = voxel::BreakSpeed(piece.strength, piece.mass);
    piece.ignoreNextImpact = true;
    SetAnchor(piece);
    for (size_t i = 0; i < 4; ++i) {
        if (!m_car->Dynamics().Wheels()[i].lost) {
            LoosenWheel(i, state); // (may move m_pieces)
        }
    }
    DropCar();
}

// Weapons took voxels out of the car. It stays the car, in the same grid, while the largest part is most
// of it; returns that part.
const DebrisSystem::FractureTask::Fragment* DebrisSystem::CarAfterDamage(const FractureTask& task) {
    const FractureTask::Fragment* largest = nullptr;
    for (const FractureTask::Fragment& fragment : task.fragments) {
        if (!largest || fragment.prepared.grid->voxelCount > largest->prepared.grid->voxelCount) {
            largest = &fragment;
        }
    }
    if (!largest || largest->prepared.grid->voxelCount * 2 < m_car->Kit().body.grid->voxelCount) {
        NOVA_LOG_INFO("The car is wrecked");
        return nullptr;
    }
    m_car->TakeAway(*task.voxels, *largest->prepared.grid, largest->offset);
    return largest;
}

// Between two steps, before the colliders are looked at.
void DebrisSystem::PollCar() {
    if (!m_car) {
        return;
    }
    if (std::optional<Car::Refreshed> r = m_car->TakeRefreshed()) {
        Piece& piece = m_pieces[CarIndex()];
        const physics::BodyState state = m_physics.GetState(piece.body);
        m_physics.ReplaceBoxes(piece.body, r->body.shape);
        m_physics.SetMass(piece.body, r->mass);
        for (const voxel::ChunkCoord& c : r->gone) {
            m_renderer.RemoveObjectMesh(piece.renderId, c);
        }
        for (auto& [coord, mesh] : r->body.meshes) {
            m_renderer.UploadObjectMesh(piece.renderId, coord, std::move(mesh));
        }
        piece.voxels = std::move(r->body.grid);
        piece.buoyancySamples = std::move(r->body.buoyancySamples);
        piece.volumePerSample = r->body.volumePerSample;
        piece.mass = m_physics.GetMass(piece.body);
        const u32 generation = piece.generation + 1;
        const voxel::VoxelCoord color = piece.colorOrigin;
        for (const size_t wheel : r->lostWheels) {
            NOVA_LOG_INFO("The car lost a wheel ({})", wheel);
            LoosenWheel(wheel, state);
        }
        const XMVECTOR rotation = XMLoadFloat4(&state.rotation), omega = XMLoadFloat3(&state.angularVelocity);
        for (Car::Refreshed::Part& part : r->parts) {
            const XMVECTOR corner = XMVector3Rotate(XMVectorSet(part.offset.x * kVoxel, part.offset.y * kVoxel, part.offset.z * kVoxel, 0), rotation);
            const XMVECTOR at = XMVectorAdd(XMLoadFloat3(&state.position), corner);
            physics::DynamicBodyDesc desc;
            XMStoreFloat3(&desc.position, at);
            desc.rotation = state.rotation;
            XMStoreFloat3(&desc.linearVelocity, XMVectorAdd(XMLoadFloat3(&state.linearVelocity),
                                                            XMVector3Cross(omega, XMVectorSubtract(at, XMLoadFloat3(&state.centerOfMass)))));
            desc.angularVelocity = state.angularVelocity;
            desc.group = kCarGroup;
            if (CreatePreparedPiece(std::move(part.piece), {color.x + part.offset.x, color.y + part.offset.y, color.z + part.offset.z}, desc, generation)) {
                m_pieces.back().groupSteps = kPartGroupSteps;
            }
        }
    }
    m_car->StartRefresh(m_jobs, m_materials);

    // What rests in its way must be able to give way.
    const Piece& piece = m_pieces[CarIndex()];
    if (Length(piece.lastVelocity) > 0.5f) {
        const XMVECTOR middle = XMVectorAdd(XMLoadFloat3(&piece.currentPosition), XMVector3Rotate(XMLoadFloat3(&piece.localCenter), XMLoadFloat4(&piece.currentRotation)));
        const XMVECTOR end = XMVectorAdd(middle, XMVectorScale(XMLoadFloat3(&piece.lastVelocity), 3.0f * m_physics.FixedTimestep()));
        const XMVECTOR reach = XMVectorReplicate(piece.boundingRadius * 0.9f);
        XMFLOAT3 lo, hi;
        XMStoreFloat3(&lo, XMVectorSubtract(XMVectorMin(middle, end), reach));
        XMStoreFloat3(&hi, XMVectorAdd(XMVectorMax(middle, end), reach));
        DisturbInBox(lo, hi);
    }
}

// The last thing before a step.
void DebrisSystem::StepCar() {
    if (!m_car) {
        return;
    }
    Piece& piece = m_pieces[CarIndex()];
    // It waits where the world is not there yet.
    const bool loaded = m_worldSystem.IsColumnLoaded(piece.currentPosition.x, piece.currentPosition.z, 5.0f);
    if (piece.held == loaded) {
        piece.held = !loaded;
        m_physics.SetHeld(piece.body, piece.held);
    }
    if (piece.held) {
        return;
    }
    const physics::BodyState state = m_physics.GetState(piece.body);
    if (!state.active && !m_car->driven) {
        return; // parked
    }
    const f32 speed = Length(state.linearVelocity) + Length(state.angularVelocity) * 0.5f * piece.boundingRadius;
    m_carStill = speed < kStillSpeed && !m_car->driven ? m_carStill + 1 : 0;
    if (m_carStill > kStillSteps) {
        m_carStill = 0;
        m_physics.PutToSleep(piece.body);
        return;
    }
    const bool ghost = !m_carReady || speed > (m_carGhost ? kSolidSpeed : kGhostSpeed);
    if (ghost != m_carGhost) {
        m_carGhost = ghost;
        m_physics.SetGhost(piece.body, ghost);
    }
    const f32 dt = m_physics.FixedTimestep();
    const Car::Motion motion = m_car->Step(m_world, state, m_physics.GetMassProperties(piece.body), !ghost, dt);
    if (motion.crashed) {
        m_physics.SetVelocity(piece.body, {motion.during.x, motion.during.y + 9.81f * dt, motion.during.z}, motion.spin);
        m_carAfter = CarCrash{motion.during, motion.after};
    } else {
        for (const physics::AppliedImpulse& i : motion.impulses) {
            m_physics.AddImpulse(piece.body, i.impulse, i.point);
        }
    }
    for (destruction::RubbleSource& crumbs : m_car->TakeCrumbs()) {
        m_rubble.push_back(std::move(crumbs));
    }
}

// After a step in which it ran into the world: it goes on as fast as it was at the end of that, and with
// what other things did to it in the step.
void DebrisSystem::FinishCarStep() {
    if (!m_car) {
        return;
    }
    const Piece& piece = m_pieces[CarIndex()];
    physics::BodyState state = m_physics.GetState(piece.body);
    if (!state.valid) {
        return;
    }
    for (const physics::ContactImpact& c : m_physics.Impacts()) {
        if (c.bIsStatic || (c.a != piece.body && c.b != piece.body)) {
            continue;
        }
        const f32 other = m_physics.GetMass(c.a == piece.body ? c.b : c.a);
        if (other <= 0.0f) {
            continue;
        }
        // Lost by both together; each takes half.
        const f32 joules = 0.5f * c.impulse * c.impulse * (piece.mass + other) / (2.0f * piece.mass * other);
        if (joules > kDentJoules) {
            m_car->Dent(state, c.point, joules);
        }
    }
    if (m_carAfter) {
        const auto& [during, after] = *m_carAfter;
        const XMFLOAT3& v = state.linearVelocity;
        m_physics.SetVelocity(piece.body, {v.x - during.x + after.x, v.y - during.y + after.y, v.z - during.z + after.z}, state.angularVelocity);
        m_carAfter.reset();
    }
}

void DebrisSystem::ShowWheels(const XMFLOAT3& position, const XMFLOAT4& rotation) {
    const XMVECTOR body = XMLoadFloat4(&rotation);
    const f32 behind = (1.0f - m_renderAlpha) * m_physics.FixedTimestep();
    for (size_t i = 0; i < 4; ++i) {
        m_carWheels[i].reset();
        if (m_car->Dynamics().Wheels()[i].lost) {
            continue;
        }
        const auto [middle, turn] = m_car->WheelPose(i, behind);
        const XMVECTOR q = XMQuaternionNormalize(XMQuaternionMultiply(XMLoadFloat4(&turn), body));
        const XMVECTOR corner = XMVectorSubtract(XMVectorAdd(XMLoadFloat3(&position), XMVector3Rotate(XMLoadFloat3(&middle), body)),
                                                 XMVector3Rotate(XMLoadFloat3(&m_car->Kit().wheels[i].middle), q));
        XMFLOAT3 p;
        XMFLOAT4 r;
        XMStoreFloat3(&p, corner);
        XMStoreFloat4(&r, q);
        m_carWheels[i] = ObjectTransform{{p.x, p.y, p.z}, r, {}};
        m_renderer.SetObjectTransform(kCarWheelIds + i, *m_carWheels[i]);
    }
}

} // namespace nova
