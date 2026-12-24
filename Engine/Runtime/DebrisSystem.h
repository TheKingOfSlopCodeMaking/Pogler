#pragma once

#include <DirectXMath.h>

#include <memory>
#include <optional>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "Core/Types.h"
#include "Destruction/DestructionSystem.h"
#include "Destruction/PieceDamage.h"
#include "Destruction/Rubble.h"
#include "Interop/StructureAnalyzer.h"
#include "Runtime/Car.h"
#include "Runtime/DebrisPiece.h"
#include "Runtime/MassChecks.h"
#include "Runtime/StructureChecks.h"
#include "Jobs/JobSystem.h"
#include "Physics/PhysicsWorld.h"
#include "Renderer/ObjectTransform.h"
#include "Voxel/Connectivity.h"
#include "Voxel/ChunkMesher.h"
#include "Voxel/Coordinates.h"
#include "Voxel/Materials.h"
#include "Voxel/VoxelRaycast.h"
#include "Water/BoatHull.h"
#include "Water/Buoyancy.h"

namespace nova {

class Renderer;
class WorldSystem;

namespace voxel {
class MaterialRegistry;
class VoxelWorld;
} // namespace voxel
namespace water {
class WaterView;
}

struct DebrisStats {
    u32 pieces = 0;
    u32 activePieces = 0; // moving (not asleep)
    u32 colliders = 0;    // static chunk colliders currently in the physics world
    u64 piecesSpawned = 0;
    u64 voxelsDetached = 0;
    u64 dustVoxels = 0;   // in parts that became rubble instead of pieces
    f64 lastStructureCheckMs = 0.0;   // worker thread: decode + Rust analysis
    f64 lastCaptureMs = 0.0;          // main thread: copying the chunks around the damage
    f64 lastApplyMs = 0.0;            // main thread: turning the result into debris
    u64 structureChecks = 0;
    u64 staleResults = 0;             // results discarded because the world changed meanwhile
    u64 piecesFromStress = 0;    // overhangs that broke under their own weight
    u64 piecesFromLoad = 0;      // parts too heavy for what was left under them
    u64 massLooks = 0;           // at the whole world
    u64 masses = 0;              // found falling by them
    u64 massVoxels = 0;
    u64 worldImpacts = 0;        // hits hard enough to damage what the debris fell on
    u64 fractures = 0;           // pieces that shattered on impact
    u64 fragmentsSpawned = 0;    // pieces created by fractures
    u32 piecesInWater = 0;       // pieces at least partly under water
    u64 piecesDamaged = 0;       // times a blast or the laser took voxels out of a piece
    u64 voxelsShotOff = 0;       // voxels removed that way
};

// One debris piece, for tools and the editor.
struct DebrisPieceInfo {
    u32 id = 0;
    u64 voxels = 0;
    f32 massKg = 0.0f;
    bool moving = false;
    u32 generation = 0;
    DirectX::XMFLOAT3 center{}; // world, meters (bounding box center)
    f32 radius = 0.0f;          // bounding sphere, meters
};

// Structural collapse and rigid-body debris.
//
// After each destruction event:
//  1. Structural checks, off the main thread (StructureChecks): the chunks around the damage are
//     shared with a worker job, where the Rust structure analyzer looks for components cut loose from
//     everything that holds them (detached), parts reaching too far from their supports
//     (overstressed) and parts too heavy for what is left under them (overloaded). The first takes
//     milliseconds, the rest a few hundred, so there are two lines of checks: a quick one, after
//     which what is cut loose falls at once, and one for the rest. The world goes on changing
//     meanwhile: a part that lost more voxels is made again from what is left of it, on a worker too;
//     after a Build event the check is repeated.
//     Neither knows more than the surroundings of the damage. What is wrong at the scale of whole
//     buildings - a wing without its ground floor, a dome on one post - is found by looks at a coarse
//     graph of everything that is loaded (MassChecks, voxel::SupportGraph). Such a mass comes out of the
//     world in blocks along chunk borders, whose bodies are let go all at once.
//  2. Each such cluster is removed from the voxel world and becomes one rigid body (never one
//     body per voxel): its collision shape is a compound of boxes from a greedy box decomposition,
//     with per-material density, so mass and center of mass are physical. It is rendered from its
//     own small voxel mesh, moved by the body's transform. Blasts push pieces away from the center.
//  3. Static collision for the voxel world is built only where debris is: chunks around each piece
//     get a box-compound collider, rebuilt when the chunk changes (VoxelWorld::Version), with
//     sleeping pieces woken up when the ground under them changes.
//  4. Fracture: a piece whose velocity changes abruptly in one step (it hit the ground or another
//     piece) by more than its break speed shatters into Voronoi fragments (voxel::SplitIntoFragments)
//     that inherit its motion, smaller ones around the point of impact. The heavier the piece, the
//     lower its break speed, and the more fragments its impact energy makes: a falling tower top
//     breaks apart while a small metal crate bounces. The fragments are prepared by a worker job;
//     the piece stays whole for the few steps that takes.
//  5. Impacts on the world: where a heavy piece hits the voxel world, the energy it loses digs a
//     crater (TakeWorldImpacts, applied by the owner through DestructionSystem::Impact), which can
//     in turn bring down what it fell on.
//  6. Debris is as destructible as the world: explosions and cuts take voxels out of every piece they
//     reach, by the same material rule (destruction::DamagePiece). A worker job carves the piece's
//     grid, splits it into what still hangs together and prepares those parts; they replace the piece
//     and keep its motion. Hits arriving meanwhile are handed on to the parts.
//
// Main thread only. Debris is not saved with the world (it is transient).
class DebrisSystem {
public:
    static constexpr u32 kMaxPieces = 400;

    DebrisSystem(voxel::VoxelWorld& world, physics::PhysicsWorld& physics, Renderer& renderer,
                 const voxel::MaterialRegistry& materials, const WorldSystem& worldSystem, jobs::JobSystem& jobs,
                 std::array<std::unique_ptr<interop::StructureAnalyzer>, 2> analyzers);
    ~DebrisSystem();

    DebrisSystem(const DebrisSystem&) = delete;
    DebrisSystem& operator=(const DebrisSystem&) = delete;

    void OnDestruction(std::span<const destruction::DestructionEvent> events);
    // Voxels were added somewhere: what was found to be loose may hang on them now.
    void NoteBuilt();
    // True while a structural check or a fracture is queued or running (scripted runs wait for it).
    [[nodiscard]] bool IsAnalyzing() const {
        return !m_cutLoose.IsIdle() || !m_loads.IsIdle() || !m_masses.IsIdle() || !m_rebuilds.empty() || !m_fractures.empty() || !m_worldImpacts.empty() ||
               !m_pendingHits.empty();
    }

    // The first debris voxel along a ray (voxel space, as voxel::RaycastVoxels); `voxel` is the world
    // voxel at the point that was hit.
    [[nodiscard]] std::optional<voxel::RayHit> Raycast(const voxel::VoxelSpacePoint& origin,
                                                       const voxel::VoxelSpacePoint& direction, f64 maxDistance) const;

    // Where debris hit the voxel world hard since the last call, hardest first.
    struct WorldImpact {
        voxel::VoxelSpacePoint center{}; // voxel space
        f32 energy = 0.0f;               // joules lost in the hit
    };
    [[nodiscard]] std::vector<WorldImpact> TakeWorldImpacts() { return std::exchange(m_worldImpacts, {}); }

    // Adds a loose voxel object (not taken from the world) whose local grid starts at world voxel
    // `worldMin`, e.g. a prop dropped into the scene.
    void SpawnObject(voxel::DetachedCluster&& voxels, voxel::VoxelCoord worldMin);

    // The boat: a loose object that floats by its hull and can be driven. It is as destructible as
    // everything else, but does not shatter when it runs into something; it stays the boat while most of
    // it is left. There is at most one. `position` is where the corner of its grid starts, `heading`
    // radians (0 = +z, positive to +x).
    bool SpawnBoat(voxel::DetachedCluster&& voxels, const DirectX::XMFLOAT3& position, f32 heading, water::BoatHull hull);
    void SetBoatControls(const water::BoatControls& controls) { m_boatControls = controls; }
    struct BoatState {
        DirectX::XMFLOAT3 position{}; // of the grid's corner, as last shown
        DirectX::XMFLOAT4 rotation{0, 0, 0, 1};
        DirectX::XMFLOAT3 velocity{};
        const water::BoatHull* hull = nullptr;
        std::array<f32, 3> gridShift{}; // meters: what broke off may have moved the corner of the grid
    };
    [[nodiscard]] std::optional<BoatState> Boat() const;

    // Where a ray meets the boat (voxels), whatever else flies about.
    [[nodiscard]] std::optional<voxel::RayHit> RaycastBoat(const voxel::VoxelSpacePoint& origin, const voxel::VoxelSpacePoint& direction,
                                                           f64 maxDistance) const {
        return RaycastPieces(origin, direction, maxDistance, nullptr, Only::Boat);
    }

    // The car: a loose object on its own wheels (see Car). It is as destructible as everything else and is
    // crushed by what it runs into; it stays the car while most of it is left. There is at most one: the old
    // one is left behind as a wreck. `position` is where the corner of its grid starts, `heading` as above.
    bool SpawnCar(std::shared_ptr<const CarKit> kit, const DirectX::XMFLOAT3& position, f32 heading);
    void SetCarControls(const physics::CarControls& controls, bool driven);
    struct CarState {
        DirectX::XMFLOAT3 position{}; // of the grid's corner, as last shown
        DirectX::XMFLOAT4 rotation{0, 0, 0, 1};
        DirectX::XMFLOAT3 velocity{};
        f32 mass = 0.0f;
        const Car* car = nullptr;
    };
    [[nodiscard]] std::optional<CarState> CarNow() const;
    // Its wheels as last shown (position of the corner of each one's grid); nothing where one is lost.
    [[nodiscard]] const std::array<std::optional<ObjectTransform>, 4>& CarWheels() const { return m_carWheels; }
    // Voxels of the world it broke out since the last call; the owner has to take them out at once.
    [[nodiscard]] std::vector<Car::Damage> TakeCarDamage() { return m_car ? m_car->TakeDamage() : std::vector<Car::Damage>{}; }
    [[nodiscard]] std::optional<voxel::RayHit> RaycastCar(const voxel::VoxelSpacePoint& origin, const voxel::VoxelSpacePoint& direction,
                                                          f64 maxDistance) const {
        return RaycastPieces(origin, direction, maxDistance, nullptr, Only::Car);
    }

    // Which loose object a ray meets first, for things that walk on or into it.
    struct ObjectHit {
        f64 distance = 0.0; // voxels
        RenderObjectId object = 0;
    };
    [[nodiscard]] std::optional<ObjectHit> FindObject(const voxel::VoxelSpacePoint& origin, const voxel::VoxelSpacePoint& direction,
                                                      f64 maxDistance) const;
    // Velocity of a point of an object (meters per second); nothing if it is gone.
    [[nodiscard]] std::optional<DirectX::XMFLOAT3> VelocityAt(RenderObjectId object, const DirectX::XMFLOAT3& worldPoint) const;
    // What crumbled, was shot off or became too small to simulate since the last call.
    [[nodiscard]] std::vector<destruction::RubbleSource> TakeRubble() { return std::exchange(m_rubble, {}); }
    // The pieces as rubble sees them.
    void AppendObstacles(std::vector<destruction::RubbleSimulation::Obstacle>& out) const;
    // Rubble filled air in these chunks (with their versions before that) and changed nothing else. What
    // came to rest on a part that is about to fall is looked at again.
    void NoteFilled(std::span<const std::pair<voxel::ChunkCoord, u64>> chunks);

    void LogProfile() const; // main thread time by kind of work

    // Pushes an object at the next step (N*s).
    void Push(RenderObjectId object, const DirectX::XMFLOAT3& impulse, const DirectX::XMFLOAT3& worldPoint) {
        m_pushes.push_back({object, {worldPoint, impulse}});
    }

    // Removes all debris (not the boat) at the next step, and drops checks in progress.
    void Clear();

    // Water the debris floats in (buoyancy and drag every step); nullptr = none.
    void SetWater(const water::WaterView* water) { m_water = water; }

    // One fixed physics step. PhysX works on it in the background: this call takes in the results of
    // the previous step (poses, impacts, fractures), then prepares (colliders, buoyancy) and starts
    // the next one. Returns false, having done nothing, if the previous step is not finished within
    // `maxWaitMs`; a heavy collapse then runs slower instead of holding up the frame.
    bool FixedStep(f64 maxWaitMs, bool firstOfFrame = true);
    // Pushes interpolated poses to the renderer; alpha in [0, 1] between the last two steps.
    void UpdateRender(f32 alpha);

    [[nodiscard]] const DebrisStats& Stats() const { return m_stats; }
    // Diagnostics: logs every piece that is still awake (size, speed, generation).
    void LogMovingPieces();
    [[nodiscard]] std::vector<DebrisPieceInfo> DescribePieces() const;
    // Re-reads material spans for the structural check after materials were edited.
    // (Applied before the next check starts: a running check job reads the current table.)
    void RefreshMaterials() {
        m_classesDirty = true;
        m_masses.RefreshMaterials();
        if (m_car) {
            m_car->RefreshMaterials(m_materials);
        }
    }

private:
    struct Piece {
        RenderObjectId renderId = 0;
        physics::BodyId body = physics::kInvalidBody;
        voxel::VoxelCoord colorOrigin{};
        f32 boundingRadius = 0.0f;          // meters, around the local box center
        DirectX::XMFLOAT3 localCenter{};    // meters, center of the local bounding box
        DirectX::XMFLOAT3 previousPosition{};
        DirectX::XMFLOAT4 previousRotation{0, 0, 0, 1};
        DirectX::XMFLOAT3 currentPosition{};
        DirectX::XMFLOAT4 currentRotation{0, 0, 0, 1};
        bool active = true;
        u64 spawnStep = 0;
        // Fracture state.
        std::shared_ptr<const voxel::DetachedCluster> voxels; // local grid (min unused)
        u32 generation = 0;              // 0 = broke off the world, 1+ = fragment of a fragment
        f32 breakSpeed = 0.0f;           // m/s of sudden velocity change that shatters it
        f32 mass = 0.0f;                 // kg
        f32 strength = 0.5f;             // mean material strength
        bool fracturing = false;         // its fragments are being prepared
        std::vector<destruction::PieceHit> hits; // blasts and cuts not applied yet, local grid coordinates
        u64 nextWorldImpactStep = 0;     // cooldown between craters
        DirectX::XMFLOAT3 lastVelocity{};
        DirectX::XMFLOAT3 lastAngularVelocity{};
        bool ignoreNextImpact = true;    // velocity changed by us (spawn, blast push), not a hit
        u32 quietSteps = 0;              // consecutive steps barely moving (see FixedStep)
        // Where it was when it last moved noticeably, and its box in the world there. Once it stayed
        // for a while it rests: it is held, until something hits it or what is under it changes.
        // (In a pile everything touches everything, and one moving piece would keep all awake.)
        DirectX::XMFLOAT3 anchorPosition{};
        DirectX::XMFLOAT4 anchorRotation{0, 0, 0, 1};
        DirectX::XMFLOAT3 anchorMin{}, anchorMax{};
        u64 anchorStep = 0;
        u32 slowSteps = 0;               // steps it only crept
        bool calm = false;               // for long enough: see PhysicsWorld::SetCalm
        bool rests = false;
        bool inWater = false;
        bool held = false;               // waits where it is until the ground around it is ready
        // Block of a mass: also waits for the other blocks, and until the ground it was part of is
        // rebuilt without it.
        bool waitsForMass = false;
        u32 waitedSteps = 0;
        u32 groupSteps = 0; // falls together with the rest of its mass, passing through it: for this long
        // Buoyancy: up to 64 body-local sample points spread over the voxels.
        std::vector<DirectX::XMFLOAT3> buoyancySamples;
        f32 volumePerSample = 0.0f;      // m^3
        f32 sleepSubmerged = -1.0f;      // submerged fraction when it fell asleep (-1 = awake)
        bool boat = false;
        bool car = false;
        [[nodiscard]] bool Vehicle() const { return boat || car; }
    };
    enum class Only : u8 { Any, Boat, Car };
    struct ColliderTask;
    struct Collider {
        physics::BodyId body = physics::kInvalidBody;
        bool built = false; // at least once: `body` stands for the chunk (none = air)
        u64 version = 0;    // of the chunk it was built from
        // Up to this version rubble was added to that and nothing else: everything still has its
        // support, and catching up is not urgent.
        u64 supportVersion = 0;
        u64 builtStep = 0;
        u64 lastNeededStep = 0;
        u64 lastPass = 0;
        u64 now = 0; // the version of the chunk, as of `lastPass`
        std::shared_ptr<ColliderTask> task;
    };
    struct ColliderTask { // boxes and body are made in the background
        std::shared_ptr<const voxel::Chunk> chunk;
        u64 version = 0;
        bool wake = false; // something may have lost its support
        u32 boxes = 0;
        physics::PhysicsWorld::PreparedStatic body;
        jobs::JobHandle job;
    };
    // Chunks around a piece: those it can touch in the next step, and those it is heading for.
    struct ColliderRange {
        voxel::ChunkCoord touchedMin{}, touchedMax{};
        voxel::ChunkCoord min{}, max{};
        bool operator==(const ColliderRange&) const = default;
    };


    // throwFromBlast: give the piece an outward push from an explosion (pieces that snap off under
    // their own weight just drop).
    void Spawn(LoosePart& part, const destruction::DestructionEvent& cause, bool throwFromBlast);
    // Creates the rigid body and render meshes of a piece whose local voxel grid starts at
    // desc.position (body origin = local voxel (0,0,0) corner). Returns false if it became dust.
    bool CreatePiece(voxel::DetachedCluster&& voxels, voxel::VoxelCoord colorOrigin,
                     const physics::DynamicBodyDesc& desc, u32 generation);
    void StartFracture(Piece& piece, f32 impactSpeed, const std::optional<DirectX::XMFLOAT3>& worldPoint);
    void PollFractures();
    void HitPieces(const destruction::DestructionEvent& event);
    void StartDamage(Piece& piece);
    void FinishStepNow(); // blocks until the physics world may be used
    void AfterStep();
    void CollectWorldImpacts();
    [[nodiscard]] size_t LeastImportantPiece() const;
    void PushExistingPieces(const destruction::DestructionEvent& explosion);
    bool CreatePreparedPiece(PreparedPiece&& prepared, voxel::VoxelCoord colorOrigin, const physics::DynamicBodyDesc& desc,
                             u32 generation);

    // A piece breaking apart: the worker splits the grid and prepares the fragments.
    struct FractureTask {
        RenderObjectId piece = 0;
        f32 impactSpeed = 0.0f;
        u32 fragmentCount = 0;
        u64 seed = 0;
        std::optional<std::array<f32, 3>> impact; // local grid coordinates
        std::vector<destruction::PieceHit> hits;  // not empty: carve these out instead of shattering
        u64 removed = 0;                          // voxels the hits destroyed
        std::shared_ptr<const voxel::DetachedCluster> voxels;
        voxel::MaterialRegistry materials; // copy: the editor may change the live table meanwhile
        jobs::JobHandle job;

        struct Fragment {
            voxel::VoxelCoord offset{}; // in the parent's grid
            PreparedPiece prepared;
        };
        std::vector<Fragment> fragments; // large enough to simulate
        size_t split = 0;                // fragments before removing dust
        u64 dust = 0;
        std::shared_ptr<voxel::DetachedCluster> crumbs; // what came off as rubble, in the parent's grid
        std::shared_ptr<voxel::DetachedCluster> Crumbs(); // made on demand
        void AddCrumbs(const voxel::DetachedCluster& part);
    };

    // A loose part that changed after its check looked at it: made again from what is left of it, on a worker.
    struct Rebuild {
        std::vector<LoosePart> parts; // it may have come apart
        ChunkVersions versions;       // of the chunks it was made from
        destruction::DestructionEvent around; // to look again there instead, if something was built meanwhile
        destruction::DestructionEvent cause;
        bool thrown = false;
        bool built = false;
        bool dropped = false;
        size_t next = 0;
        jobs::JobHandle job;
    };
    enum class Applied : u8 { NotYet, Done, Repeat };
    void PollStructureChecks();
    Applied ApplyStructureCheck(StructureCheck& check, StructureChecks& line, const Stopwatch& clock);
    // As much as there is time for (some at least); returns how many are done.
    size_t ToRubble(std::span<const voxel::VoxelCoord> voxels, const Stopwatch& clock);
    void ChunksToRubble(std::span<const voxel::VoxelCoord> voxels); // out of the world; sorted chunk by chunk
    void StartRebuild(std::shared_ptr<const voxel::DetachedCluster> whole, const destruction::DestructionEvent& cause, bool thrown);
    void PollRebuilds(const Stopwatch& clock);
    void PollMasses(const Stopwatch& clock);
    void UpdateRest(Piece& piece);
    void SetAnchor(Piece& piece);
    void Disturb(Piece& piece);                                                       // rests no longer
    void DisturbInBox(const DirectX::XMFLOAT3& lo, const DirectX::XMFLOAT3& hi);
    void NoteCutLooseDone(const destruction::DestructionEvent& event);

    // Makes the colliders the pieces need. A piece that touches a chunk whose collider is not ready is
    // held until it is; everything else goes on.
    void UpdateColliders(bool firstOfFrame);
    [[nodiscard]] ColliderRange RangeOf(const Piece& piece) const;
    void PutCollider(voxel::ChunkCoord coord, Collider& collider, ColliderTask& made);
    void ApplyBuoyancy();
    void ApplyBoatForces(const Piece& piece, const physics::BodyState& state);
    [[nodiscard]] std::optional<voxel::RayHit> RaycastPieces(const voxel::VoxelSpacePoint& origin, const voxel::VoxelSpacePoint& direction,
                                                             f64 maxDistance, RenderObjectId* object, Only only = Only::Any) const;
    // The car (DebrisCar.cpp).
    static constexpr RenderObjectId kCarWheelIds = RenderObjectId{1} << 42;
    [[nodiscard]] size_t CarIndex() const;
    void DropCar();
    void LoosenWheel(size_t i, const physics::BodyState& state);
    void AbandonCar();
    [[nodiscard]] const FractureTask::Fragment* CarAfterDamage(const FractureTask& task);
    void PollCar();
    void StepCar();
    void FinishCarStep();
    void ShowWheels(const DirectX::XMFLOAT3& position, const DirectX::XMFLOAT4& rotation);
    std::array<std::optional<ObjectTransform>, 4> m_carWheels;
    void StartCollider(voxel::ChunkCoord coord, Collider& collider);
    void CollectColliders();
    enum class Part : u8 { Capture, Apply, Fractures, Hits, Colliders, Buoyancy, Begin, Wait, After, Render, Count };
    struct PartTime {
        f64 total = 0.0, max = 0.0;
        u64 calls = 0;
    };
    std::array<PartTime, static_cast<size_t>(Part::Count)> m_profile{};
    // How long damage waits until what it cut loose falls, and what holds up the steps.
    Stopwatch m_clock;
    std::unordered_map<u64, f64> m_damagedAt; // event id -> seconds, until its check is done
    std::vector<f32> m_cutLooseDelays, m_fallDelays; // seconds: until the quick check and until the other one
    u64 m_heldByStep = 0;                     // FixedStep calls that found the previous step unfinished
    u64 m_heldPieceSteps = 0;                 // steps a piece waited for the ground around it
    u64 m_collidersMade = 0, m_colliderBoxes = 0;
    u32 m_mostColliderBoxes = 0;
    class Timed;
    void RemovePiece(size_t index);
    void Crumble(const Piece& piece, std::shared_ptr<const voxel::DetachedCluster> voxels); // to rubble, with its motion
    bool m_clear = false;
    std::vector<destruction::RubbleSource> m_rubble;
    std::vector<voxel::ChunkCoord> m_colliderTasks; // in progress
    u64 m_colliderPass = 0;


    voxel::VoxelWorld& m_world;
    physics::PhysicsWorld& m_physics;
    Renderer& m_renderer;
    const voxel::MaterialRegistry& m_materials;
    const WorldSystem& m_worldSystem;
    const water::WaterView* m_water = nullptr;
    std::vector<water::PointImpulse> m_impulseScratch;
    std::vector<std::pair<RenderObjectId, water::PointImpulse>> m_pushes;
    water::BoatHull m_boatHull;
    water::BoatControls m_boatControls;
    std::array<f32, 3> m_boatShift{};
    u64 m_boatVoxels = 0; // when it was whole
    f32 m_renderAlpha = 0.0f;
    std::unique_ptr<Car> m_car; // while there is one, one of the pieces is its body
    bool m_carGhost = false;    // passes through the colliders of the world: the car deals with that itself
    bool m_carReady = false;    // the colliders around it are there
    u32 m_carStill = 0;
    struct CarCrash {
        DirectX::XMFLOAT3 during{}, after{};
    };
    std::optional<CarCrash> m_carAfter; // set while a step runs in which it hits the world

    std::vector<Piece> m_pieces;
    std::unordered_map<voxel::ChunkCoord, Collider, voxel::ChunkCoordHash> m_colliders;
    // What the last look at the ground around the pieces was based on (see UpdateColliders).
    std::vector<ColliderRange> m_colliderRanges;
    std::vector<ColliderRange> m_colliderRangesNow; // scratch
    u64 m_colliderRevision = 0;
    u64 m_colliderStep = 0;
    bool m_collidersSettled = false;
    RenderObjectId m_nextRenderId = 1;
    f64 m_share = 1.0; // of the time budgets, for this step
    RenderObjectId m_colliderNextId = 0; // m_nextRenderId when the colliders were last looked at
    u64 m_stepCount = 0;
    DebrisStats m_stats;

    // Structural checks (see the class comment).
    jobs::JobSystem& m_jobs;
    // Two lines: damage first goes through the quick one, so that what is cut loose falls at once, and
    // then through the one that also looks for what is too heavy.
    std::shared_ptr<interop::StructureBlockCache> m_blockCache = std::make_shared<interop::StructureBlockCache>();
    StructureChecks m_cutLoose;
    StructureChecks m_loads;
    MassChecks m_masses;
    // The look being applied: first its meshes go to the GPU, then its blocks come out of the world.
    enum class MassStage : u8 { None, Crumbs, Preparing, Uploading, TakingOut };
    MassStage m_massStage = MassStage::None;
    size_t m_nextBlock = 0; // over all masses
    size_t m_nextCrumb = 0;
    std::vector<destruction::DestructionEvent> m_lookEvents; // damage whose loose parts the look under way finds
    u32 m_massGroup = 0;
    RenderObjectId m_massFrom = 0, m_massTo = 0;
    f64 m_massUploadStart = 0.0;
    std::vector<std::shared_ptr<Rebuild>> m_rebuilds;
    interop::StructureClassTable m_classes;
    bool m_classesDirty = false;
    std::vector<std::shared_ptr<FractureTask>> m_fractures; // in flight
    std::vector<WorldImpact> m_worldImpacts;
    std::vector<destruction::DestructionEvent> m_pendingBlasts; // push the pieces before the next step
    std::vector<destruction::DestructionEvent> m_pendingHits;   // blasts and cuts to carve out of the pieces
    bool m_stepping = false;                                    // PhysX is working on a step
};

} // namespace nova
