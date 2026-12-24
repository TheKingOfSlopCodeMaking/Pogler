#include "Physics/PhysicsWorld.h"

#include <PxPhysicsAPI.h>

#include <algorithm>
#include <cstdint>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "Core/Assert.h"
#include "Core/Log.h"
#include "Core/Time.h"

using namespace DirectX;

namespace nova::physics {
namespace {

// --- Process-wide PhysX objects (foundation + SDK), reference counted --------------------------
// PhysX allows one foundation per process; every PhysicsWorld shares it and owns its own scene.

class LogErrorCallback final : public physx::PxErrorCallback {
public:
    void reportError(physx::PxErrorCode::Enum code, const char* message, const char* file, int line) override {
        switch (code) {
        case physx::PxErrorCode::eDEBUG_INFO:
            NOVA_LOG_DEBUG("[PhysX] {} ({}:{})", message, file, line);
            break;
        case physx::PxErrorCode::eDEBUG_WARNING:
        case physx::PxErrorCode::ePERF_WARNING:
            NOVA_LOG_WARN("[PhysX] {} ({}:{})", message, file, line);
            break;
        default:
            NOVA_LOG_ERROR("[PhysX] error {}: {} ({}:{})", static_cast<int>(code), message, file, line);
            break;
        }
    }
};

std::mutex g_sdkMutex;
int g_sdkUsers = 0;
physx::PxDefaultAllocator g_allocator;
LogErrorCallback g_errorCallback;
physx::PxFoundation* g_foundation = nullptr;
physx::PxPhysics* g_physics = nullptr;

bool AcquireSdk() {
    std::lock_guard lock(g_sdkMutex);
    if (g_sdkUsers == 0) {
        g_foundation = PxCreateFoundation(PX_PHYSICS_VERSION, g_allocator, g_errorCallback);
        if (!g_foundation) {
            return false;
        }
        g_physics = PxCreatePhysics(PX_PHYSICS_VERSION, *g_foundation, physx::PxTolerancesScale(), false, nullptr);
        if (!g_physics) {
            g_foundation->release();
            g_foundation = nullptr;
            return false;
        }
    }
    ++g_sdkUsers;
    return true;
}

void ReleaseSdk() {
    std::lock_guard lock(g_sdkMutex);
    if (--g_sdkUsers == 0) {
        g_physics->release();
        g_physics = nullptr;
        g_foundation->release();
        g_foundation = nullptr;
    }
}

// Every pair collides, with continuous collision detection so small fast debris cannot tunnel
// through 2.5 cm walls between steps. (Static-static pairs never reach the filter.)
// word0: DynamicBodyDesc::group
physx::PxFilterFlags CollisionFilter(physx::PxFilterObjectAttributes kindA, physx::PxFilterData a,
                                     physx::PxFilterObjectAttributes kindB, physx::PxFilterData b,
                                     physx::PxPairFlags& pairFlags, const void*, physx::PxU32) {
    if (a.word0 != 0 && a.word0 == b.word0) {
        return physx::PxFilterFlag::eSUPPRESS;
    }
    // word1: a ghost (SetGhost)
    if ((a.word1 != 0 && physx::PxGetFilterObjectType(kindB) == physx::PxFilterObjectType::eRIGID_STATIC) ||
        (b.word1 != 0 && physx::PxGetFilterObjectType(kindA) == physx::PxFilterObjectType::eRIGID_STATIC)) {
        return physx::PxFilterFlag::eSUPPRESS;
    }
    pairFlags = physx::PxPairFlag::eCONTACT_DEFAULT | physx::PxPairFlag::eDETECT_CCD_CONTACT |
                physx::PxPairFlag::eNOTIFY_THRESHOLD_FORCE_FOUND | physx::PxPairFlag::eNOTIFY_CONTACT_POINTS;
    return physx::PxFilterFlag::eDEFAULT;
}

void SetGroup(const physx::PxRigidActor& actor, u32 group) {
    std::vector<physx::PxShape*> shapes(actor.getNbShapes());
    actor.getShapes(shapes.data(), static_cast<physx::PxU32>(shapes.size()));
    for (physx::PxShape* shape : shapes) {
        shape->setSimulationFilterData(physx::PxFilterData(group, 0, 0, 0));
    }
}

// PhysX defaults (2 cm contact offset) are tuned for meter-scale objects; at 2.5 cm voxels that
// would make resting debris hover almost a whole voxel above the ground.
constexpr f32 kContactOffset = 0.005f;
constexpr f32 kRestOffset = 0.0f;
constexpr float kLinearDamping = 0.05f;
constexpr float kAngularDamping = 0.4f;
constexpr float kDepenetrationSpeed = 1.0f; // m/s

// Contacts are reported when they push a body harder than this acceleration (gravity is 9.81):
// at 60 steps per second, a velocity change of 1 m/s within one step.
constexpr f32 kImpactAcceleration = 60.0f;

physx::PxVec3 ToPx(const XMFLOAT3& v) {
    return {v.x, v.y, v.z};
}
XMFLOAT3 FromPx(const physx::PxVec3& v) {
    return {v.x, v.y, v.z};
}

// Actors carry their BodyId + 1 in userData (0 = none).
BodyId BodyOf(const physx::PxActor* actor) {
    return static_cast<BodyId>(reinterpret_cast<std::uintptr_t>(actor->userData)) - 1u;
}

// Collects hard contacts while fetchResults() runs (on the thread that called Step()).
class ContactCollector final : public physx::PxSimulationEventCallback {
public:
    std::vector<ContactImpact> impacts;

    void onContact(const physx::PxContactPairHeader& header, const physx::PxContactPair* pairs, physx::PxU32 count) override {
        if (header.flags & (physx::PxContactPairHeaderFlag::eREMOVED_ACTOR_0 | physx::PxContactPairHeaderFlag::eREMOVED_ACTOR_1)) {
            return;
        }
        f32 total = 0.0f;
        physx::PxVec3 weighted(0.0f);
        physx::PxContactPairPoint points[64];
        for (physx::PxU32 i = 0; i < count; ++i) {
            const physx::PxU32 n = pairs[i].extractContacts(points, 64);
            for (physx::PxU32 p = 0; p < n; ++p) {
                const f32 impulse = points[p].impulse.magnitude();
                total += impulse;
                weighted += points[p].position * impulse;
            }
        }
        if (!(total > 0.0f)) {
            return;
        }
        const physx::PxActor* a = header.actors[0];
        const physx::PxActor* b = header.actors[1];
        if (!a->is<physx::PxRigidDynamic>()) {
            std::swap(a, b);
        }
        impacts.push_back({BodyOf(a), BodyOf(b), b->is<physx::PxRigidDynamic>() == nullptr, FromPx(weighted / total), total});
    }
    void onConstraintBreak(physx::PxConstraintInfo*, physx::PxU32) override {}
    void onWake(physx::PxActor**, physx::PxU32) override {}
    void onSleep(physx::PxActor**, physx::PxU32) override {}
    void onTrigger(physx::PxTriggerPair*, physx::PxU32) override {}
    void onAdvance(const physx::PxRigidBody* const*, const physx::PxTransform*, const physx::PxU32) override {}
};

} // namespace

struct PhysicsWorld::Impl {
    ContactCollector contacts;
    physx::PxDefaultCpuDispatcher* dispatcher = nullptr;
    physx::PxScene* scene = nullptr;
    physx::PxMaterial* material = nullptr;
    // BodyId -> actor. Released slots go on the free list and are reused.
    std::vector<physx::PxRigidActor*> actors;
    std::vector<BodyId> freeSlots;
    u32 bodyCount = 0;
    Stopwatch stepClock;
    f64 lastStepMs = 0.0;
    std::vector<physx::PxRigidDynamic*> dynamics; // those of `actors` that move
    struct Motion {
        physx::PxVec3 linear, angular;
    };
    std::unordered_map<BodyId, Motion> held; // see SetHeld

    physx::PxRigidActor* Find(BodyId id) const {
        return id < actors.size() ? actors[id] : nullptr;
    }
    BodyId Store(physx::PxRigidActor* actor) {
        ++bodyCount;
        BodyId id;
        if (!freeSlots.empty()) {
            id = freeSlots.back();
            freeSlots.pop_back();
            actors[id] = actor;
        } else {
            id = static_cast<BodyId>(actors.size());
            actors.push_back(actor);
        }
        actor->userData = reinterpret_cast<void*>(static_cast<std::uintptr_t>(id) + 1u);
        return id;
    }
    void AttachBoxes(physx::PxRigidActor& actor, std::span<const BoxDesc> boxes) const {
        for (const BoxDesc& b : boxes) {
            // Not for scene queries (rays go through the voxels): keeping their tree would cost time
            // with every collider that comes or goes.
            physx::PxShape* shape = physx::PxRigidActorExt::createExclusiveShape(actor, physx::PxBoxGeometry(ToPx(b.halfExtents)),
                                                                                 *material, physx::PxShapeFlag::eSIMULATION_SHAPE);
            shape->setLocalPose(physx::PxTransform(ToPx(b.center)));
            shape->setContactOffset(kContactOffset);
            shape->setRestOffset(kRestOffset);
        }
    }
};

Result<std::unique_ptr<PhysicsWorld>> PhysicsWorld::Create(const Settings& settings) {
    if (!(settings.fixedTimestep > 0.0f)) {
        return MakeError("Physics timestep must be positive");
    }
    if (!AcquireSdk()) {
        return MakeError("PhysX SDK initialization failed (PxCreateFoundation / PxCreatePhysics)");
    }

    auto impl = std::make_unique<Impl>();
    const u32 threads =
        settings.threadCount != 0 ? settings.threadCount : std::max(1u, std::thread::hardware_concurrency() / 2);
    impl->dispatcher = physx::PxDefaultCpuDispatcherCreate(threads);

    physx::PxSceneDesc sceneDesc(g_physics->getTolerancesScale());
    sceneDesc.gravity = physx::PxVec3(0.0f, -9.81f, 0.0f);
    sceneDesc.cpuDispatcher = impl->dispatcher;
    sceneDesc.filterShader = CollisionFilter;
    sceneDesc.simulationEventCallback = &impl->contacts;

    // Stabilization damps the small residual motion of bodies resting in piles (shattered debris
    // jittered against its neighbours for many seconds and never fell asleep without it).
    sceneDesc.flags |= physx::PxSceneFlag::eENABLE_STABILIZATION;
    impl->scene = g_physics->createScene(sceneDesc);
    if (!impl->scene) {
        impl->dispatcher->release();
        ReleaseSdk();
        return MakeError("PhysX scene creation failed");
    }
    // Rough voxel surfaces: fairly high friction, almost no bounce.
    impl->material = g_physics->createMaterial(0.8f, 0.7f, 0.05f);

    NOVA_LOG_INFO("Physics: NVIDIA PhysX {}.{}.{} (CPU), {} worker threads, fixed step {:.1f} Hz",
                  PX_PHYSICS_VERSION_MAJOR, PX_PHYSICS_VERSION_MINOR, PX_PHYSICS_VERSION_BUGFIX, threads,
                  1.0f / settings.fixedTimestep);
    return std::unique_ptr<PhysicsWorld>(new PhysicsWorld(settings, std::move(impl)));
}

PhysicsWorld::PhysicsWorld(Settings settings, std::unique_ptr<Impl> impl)
    : m_settings(settings), m_impl(std::move(impl)) {}

PhysicsWorld::~PhysicsWorld() {
    if (!m_impl) {
        return;
    }
    for (physx::PxRigidActor* actor : m_impl->actors) {
        if (actor) {
            m_impl->scene->removeActor(*actor);
            actor->release();
        }
    }
    m_impl->material->release();
    m_impl->scene->release();
    m_impl->dispatcher->release();
    m_impl.reset();
    ReleaseSdk();
}

BodyId PhysicsWorld::CreateStatic(std::span<const BoxDesc> boxes, const XMFLOAT3& position) {
    return AddStatic(PrepareStatic(boxes, position));
}

PhysicsWorld::PreparedStatic::~PreparedStatic() {
    if (m_actor) {
        static_cast<physx::PxRigidStatic*>(m_actor)->release();
    }
}

PhysicsWorld::PreparedStatic PhysicsWorld::PrepareStatic(std::span<const BoxDesc> boxes, const XMFLOAT3& position) const {
    PreparedStatic prepared;
    if (!boxes.empty()) {
        // Objects of the SDK may be created on any thread; only the scene belongs to one.
        physx::PxRigidStatic* actor = g_physics->createRigidStatic(physx::PxTransform(ToPx(position)));
        m_impl->AttachBoxes(*actor, boxes);
        prepared.m_actor = actor;
    }
    return prepared;
}

BodyId PhysicsWorld::AddStatic(PreparedStatic&& prepared) {
    if (!prepared.m_actor) {
        return kInvalidBody;
    }
    if (m_impl->bodyCount >= m_settings.maxBodies) {
        NOVA_LOG_WARN("Physics: body limit reached ({} bodies)", m_settings.maxBodies);
        return kInvalidBody;
    }
    auto* actor = static_cast<physx::PxRigidStatic*>(std::exchange(prepared.m_actor, nullptr));
    m_impl->scene->addActor(*actor);
    return m_impl->Store(actor);
}

BodyId PhysicsWorld::CreateDynamic(std::span<const BoxDesc> boxes, const DynamicBodyDesc& desc) {
    if (boxes.empty()) {
        return kInvalidBody;
    }
    if (m_impl->bodyCount >= m_settings.maxBodies) {
        NOVA_LOG_WARN("Physics: body limit reached ({} bodies)", m_settings.maxBodies);
        return kInvalidBody;
    }
    physx::PxQuat rotation(desc.rotation.x, desc.rotation.y, desc.rotation.z, desc.rotation.w);
    rotation.normalize();
    physx::PxRigidDynamic* actor = g_physics->createRigidDynamic(physx::PxTransform(ToPx(desc.position), rotation));
    m_impl->AttachBoxes(*actor, boxes);

    // Mass, inertia and center of mass from per-box densities (one density per shape, in order).
    std::vector<physx::PxReal> densities;
    densities.reserve(boxes.size());
    for (const BoxDesc& b : boxes) {
        densities.push_back(b.density);
    }
    physx::PxRigidBodyExt::updateMassAndInertia(*actor, densities.data(), static_cast<physx::PxU32>(densities.size()));

    actor->setLinearVelocity(ToPx(desc.linearVelocity));
    actor->setAngularVelocity(ToPx(desc.angularVelocity));
    // Speculative contacts rather than swept CCD: in piles of shattered debris the sweep sometimes
    // gave a body a NaN pose, which its contacts then spread to every piece around it.
    actor->setRigidBodyFlag(physx::PxRigidBodyFlag::eENABLE_SPECULATIVE_CCD, desc.continuousCollision);
    actor->setSolverIterationCounts(8, 2);
    // Rubble: a little air drag, noticeable rolling resistance, and it settles (sleeps) once its
    // mass-normalized kinetic energy stays below 0.01 J/kg (about 14 cm/s).
    actor->setLinearDamping(kLinearDamping);
    actor->setAngularDamping(kAngularDamping);
    actor->setSleepThreshold(0.01f);
    actor->setStabilizationThreshold(0.01f);
    // Pieces can start out overlapping their neighbours by up to a voxel (simplified shapes): part
    // them gently instead of shooting them away.
    actor->setMaxDepenetrationVelocity(kDepenetrationSpeed);
    actor->setContactReportThreshold(actor->getMass() * kImpactAcceleration);
    if (desc.group != 0) {
        SetGroup(*actor, desc.group);
    }
    m_impl->scene->addActor(*actor);
    m_impl->dynamics.push_back(actor);
    return m_impl->Store(actor);
}

void PhysicsWorld::RemoveBody(BodyId id) {
    physx::PxRigidActor* actor = m_impl->Find(id);
    if (!actor) {
        return;
    }
    if (auto* dynamic = actor->is<physx::PxRigidDynamic>()) {
        std::erase(m_impl->dynamics, dynamic);
        m_impl->held.erase(id);
    }
    m_impl->scene->removeActor(*actor);
    actor->release();
    m_impl->actors[id] = nullptr;
    m_impl->freeSlots.push_back(id);
    --m_impl->bodyCount;
}

std::span<const ContactImpact> PhysicsWorld::Impacts() const {
    return m_impl->contacts.impacts;
}

void PhysicsWorld::Step() {
    BeginStep();
    m_impl->scene->fetchResults(true);
}

void PhysicsWorld::BeginStep() {
    m_impl->contacts.impacts.clear();
    m_impl->stepClock = Stopwatch();
    m_impl->scene->simulate(m_settings.fixedTimestep);
}

bool PhysicsWorld::FinishStep(f64 maxWaitMs) {
    Stopwatch clock;
    while (!m_impl->scene->checkResults(false)) {
        if (clock.Elapsed() * 1000.0 >= maxWaitMs) {
            return false;
        }
        std::this_thread::yield();
    }
    m_impl->lastStepMs = m_impl->stepClock.Elapsed() * 1000.0;
    m_impl->scene->fetchResults(true);
    return true;
}

PhysicsWorld::StepStats PhysicsWorld::LastStep() const {
    physx::PxSimulationStatistics s;
    m_impl->scene->getSimulationStatistics(s);
    return {m_impl->lastStepMs, s.nbActiveDynamicBodies, s.nbDiscreteContactPairsTotal, s.nbNewPairs};
}

BodyState PhysicsWorld::GetState(BodyId id) const {
    BodyState state;
    const physx::PxRigidActor* actor = m_impl->Find(id);
    if (!actor) {
        return state;
    }
    // The actor pose is the body's local origin (the center of mass is a separate local pose).
    const physx::PxTransform pose = actor->getGlobalPose();
    state.valid = pose.isFinite();
    state.position = FromPx(pose.p);
    state.rotation = {pose.q.x, pose.q.y, pose.q.z, pose.q.w};
    if (const auto* dynamic = actor->is<physx::PxRigidDynamic>()) {
        state.linearVelocity = FromPx(dynamic->getLinearVelocity());
        state.angularVelocity = FromPx(dynamic->getAngularVelocity());
        state.centerOfMass = FromPx(pose.transform(dynamic->getCMassLocalPose().p));
        state.active = !dynamic->isSleeping();
        if (const auto it = m_impl->held.find(id); it != m_impl->held.end()) {
            state.linearVelocity = FromPx(it->second.linear);
            state.angularVelocity = FromPx(it->second.angular);
            state.active = true;
        }
    }
    return state;
}

void PhysicsWorld::LeaveGroup(BodyId id) {
    if (physx::PxRigidActor* actor = m_impl->Find(id)) {
        SetGroup(*actor, 0);
        m_impl->scene->resetFiltering(*actor);
    }
}

void PhysicsWorld::SetHeld(BodyId id, bool held) {
    physx::PxRigidActor* actor = m_impl->Find(id);
    auto* dynamic = actor ? actor->is<physx::PxRigidDynamic>() : nullptr;
    const auto it = m_impl->held.find(id);
    if (!dynamic || held == (it != m_impl->held.end())) {
        return;
    }
    if (held) {
        m_impl->held.emplace(id, Impl::Motion{dynamic->getLinearVelocity(), dynamic->getAngularVelocity()});
        dynamic->setRigidBodyFlag(physx::PxRigidBodyFlag::eKINEMATIC, true);
    } else {
        dynamic->setRigidBodyFlag(physx::PxRigidBodyFlag::eKINEMATIC, false);
        dynamic->setLinearVelocity(it->second.linear);
        dynamic->setAngularVelocity(it->second.angular);
        dynamic->wakeUp();
        m_impl->held.erase(it);
    }
}

void PhysicsWorld::PutToSleep(BodyId id) {
    physx::PxRigidActor* actor = m_impl->Find(id);
    if (auto* dynamic = actor ? actor->is<physx::PxRigidDynamic>() : nullptr; dynamic && !m_impl->held.contains(id)) {
        dynamic->putToSleep();
    }
}

f32 PhysicsWorld::GetMass(BodyId id) const {
    const physx::PxRigidActor* actor = m_impl->Find(id);
    const auto* dynamic = actor ? actor->is<physx::PxRigidDynamic>() : nullptr;
    return dynamic ? dynamic->getMass() : 0.0f;
}

void PhysicsWorld::SetCalm(BodyId id, bool calm) {
    physx::PxRigidActor* actor = m_impl->Find(id);
    if (auto* dynamic = actor ? actor->is<physx::PxRigidDynamic>() : nullptr) {
        dynamic->setLinearDamping(calm ? 3.0f : kLinearDamping);
        dynamic->setAngularDamping(calm ? 5.0f : kAngularDamping);
        dynamic->setMaxDepenetrationVelocity(calm ? 0.1f : kDepenetrationSpeed);
    }
}

MassProperties PhysicsWorld::GetMassProperties(BodyId id) const {
    const physx::PxRigidActor* actor = m_impl->Find(id);
    const auto* dynamic = actor ? actor->is<physx::PxRigidDynamic>() : nullptr;
    if (!dynamic) {
        return {};
    }
    const physx::PxTransform frame = dynamic->getCMassLocalPose();
    return {dynamic->getMass(), FromPx(frame.p), FromPx(dynamic->getMassSpaceInertiaTensor()), {frame.q.x, frame.q.y, frame.q.z, frame.q.w}};
}

void PhysicsWorld::SetMass(BodyId id, const MassDistribution& mass) {
    physx::PxRigidActor* actor = m_impl->Find(id);
    auto* dynamic = actor ? actor->is<physx::PxRigidDynamic>() : nullptr;
    if (!dynamic || mass.mass <= 0.0f) {
        return;
    }
    const auto& i = mass.inertia;
    physx::PxQuat axes;
    const physx::PxVec3 diagonal = physx::PxDiagonalize(
        physx::PxMat33(physx::PxVec3(i[0], i[3], i[4]), physx::PxVec3(i[3], i[1], i[5]), physx::PxVec3(i[4], i[5], i[2])), axes);
    dynamic->setMass(mass.mass);
    dynamic->setCMassLocalPose(physx::PxTransform(ToPx(mass.center), axes.getNormalized()));
    dynamic->setMassSpaceInertiaTensor(diagonal);
    dynamic->setContactReportThreshold(mass.mass * kImpactAcceleration);
}

void PhysicsWorld::ReplaceBoxes(BodyId id, std::span<const BoxDesc> boxes) {
    physx::PxRigidActor* actor = m_impl->Find(id);
    auto* dynamic = actor ? actor->is<physx::PxRigidDynamic>() : nullptr;
    if (!dynamic || boxes.empty()) {
        return;
    }
    std::vector<physx::PxShape*> old(dynamic->getNbShapes());
    dynamic->getShapes(old.data(), static_cast<physx::PxU32>(old.size()));
    const physx::PxFilterData filter = old.empty() ? physx::PxFilterData{} : old.front()->getSimulationFilterData();
    for (physx::PxShape* shape : old) {
        dynamic->detachShape(*shape);
    }
    m_impl->AttachBoxes(*dynamic, boxes);
    std::vector<physx::PxReal> densities;
    std::vector<physx::PxShape*> shapes(dynamic->getNbShapes());
    dynamic->getShapes(shapes.data(), static_cast<physx::PxU32>(shapes.size()));
    for (physx::PxShape* shape : shapes) {
        shape->setSimulationFilterData(filter);
    }
    for (const BoxDesc& b : boxes) {
        densities.push_back(b.density);
    }
    physx::PxRigidBodyExt::updateMassAndInertia(*dynamic, densities.data(), static_cast<physx::PxU32>(densities.size()));
    dynamic->setContactReportThreshold(dynamic->getMass() * kImpactAcceleration);
}

void PhysicsWorld::SetGhost(BodyId id, bool ghost) {
    physx::PxRigidActor* actor = m_impl->Find(id);
    if (!actor) {
        return;
    }
    std::vector<physx::PxShape*> shapes(actor->getNbShapes());
    actor->getShapes(shapes.data(), static_cast<physx::PxU32>(shapes.size()));
    for (physx::PxShape* shape : shapes) {
        physx::PxFilterData filter = shape->getSimulationFilterData();
        filter.word1 = ghost ? 1 : 0;
        shape->setSimulationFilterData(filter);
    }
    m_impl->scene->resetFiltering(*actor);
}

void PhysicsWorld::SetVelocity(BodyId id, const XMFLOAT3& linear, const XMFLOAT3& angular) {
    physx::PxRigidActor* actor = m_impl->Find(id);
    if (const auto it = m_impl->held.find(id); it != m_impl->held.end()) {
        it->second = {ToPx(linear), ToPx(angular)};
    } else if (auto* dynamic = actor ? actor->is<physx::PxRigidDynamic>() : nullptr) {
        dynamic->setLinearVelocity(ToPx(linear));
        dynamic->setAngularVelocity(ToPx(angular));
    }
}

void PhysicsWorld::Move(BodyId id, const XMFLOAT3& by) {
    if (physx::PxRigidActor* actor = m_impl->Find(id)) {
        physx::PxTransform pose = actor->getGlobalPose();
        pose.p += ToPx(by);
        actor->setGlobalPose(pose);
    }
}

void PhysicsWorld::SetDamping(BodyId id, f32 linear, f32 angular) {
    physx::PxRigidActor* actor = m_impl->Find(id);
    if (auto* dynamic = actor ? actor->is<physx::PxRigidDynamic>() : nullptr) {
        dynamic->setLinearDamping(linear);
        dynamic->setAngularDamping(angular);
    }
}

void PhysicsWorld::AddImpulse(BodyId id, const XMFLOAT3& impulse, const XMFLOAT3& worldPoint) {
    physx::PxRigidActor* actor = m_impl->Find(id);
    if (const auto it = m_impl->held.find(id); it != m_impl->held.end()) {
        it->second.linear += ToPx(impulse) * actor->is<physx::PxRigidDynamic>()->getInvMass();
    } else if (auto* dynamic = actor ? actor->is<physx::PxRigidDynamic>() : nullptr) {
        physx::PxRigidBodyExt::addForceAtPos(*dynamic, ToPx(impulse), ToPx(worldPoint), physx::PxForceMode::eIMPULSE);
    }
}

void PhysicsWorld::ActivateBodiesInBox(const XMFLOAT3& min, const XMFLOAT3& max) {
    const physx::PxBounds3 box(ToPx(min), ToPx(max));
    for (physx::PxRigidDynamic* dynamic : m_impl->dynamics) {
        if (dynamic->isSleeping() && !m_impl->held.contains(BodyOf(dynamic)) && dynamic->getWorldBounds().intersects(box)) {
            dynamic->wakeUp();
        }
    }
}

u32 PhysicsWorld::BodyCount() const {
    return m_impl->bodyCount;
}

u32 PhysicsWorld::ActiveBodyCount() const {
    return static_cast<u32>(std::count_if(m_impl->dynamics.begin(), m_impl->dynamics.end(),
                                          [](const physx::PxRigidDynamic* dynamic) { return !dynamic->isSleeping(); }));
}

} // namespace nova::physics
