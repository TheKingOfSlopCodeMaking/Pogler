#include "Runtime/DebrisSystem.h"

#include <algorithm>
#include <array>
#include <tuple>
#include <cmath>
#include <limits>

#include "Core/Log.h"
#include "Core/Time.h"
#include "Renderer/Renderer.h"
#include "Runtime/WorldSystem.h"
#include "Voxel/BoxDecomposition.h"
#include "Voxel/ChunkMesher.h"
#include "Voxel/Fracture.h"
#include "Voxel/Materials.h"
#include "Voxel/StructuralAnalysis.h"
#include "Voxel/VoxelConstants.h"
#include "Voxel/VoxelWorld.h"
#include "Water/WaterView.h"

using namespace DirectX;

namespace nova {
namespace {

constexpr f32 kVoxel = voxel::kDefaultVoxelSize;
constexpr f64 kApplySeconds = 0.002;    // per step, for taking loose parts out of the world
constexpr u32 kChunksAtOnce = 32; // whose loose voxels are taken out between looks at the clock
constexpr u64 kColliderKeepSteps = 120;  // keep unused chunk colliders for 2 s
constexpr size_t kMaxColliderBoxes = 64;     // per chunk; the surface is off by a voxel or two then
constexpr f64 kColliderSwapSeconds = 0.0015; // per step, for putting finished ones into the scene
constexpr u64 kColliderRubbleSteps = 40; // chunks that only got more rubble are rebuilt less often
constexpr u32 kMassGroundSteps = 20;     // a mass waits at most this long for new colliders before it falls
constexpr f32 kRestDistance = 0.04f;     // m, of its farthest point: less than this in kRestSteps is no motion
constexpr u64 kRestSteps = 45;
constexpr f32 kCarNoColliderSpeed = 6.0f; // m/s: a fast car needs none
constexpr f32 kCreepSpeed = 0.8f;        // m/s of its fastest point
constexpr u32 kCreepSteps = 45;
constexpr f32 kRestMargin = 0.05f;       // m between things that touch
constexpr size_t kBacklogEvents = 8;     // more than this waiting for their check is a lot
constexpr u32 kMassGroupSteps = 90;      // blocks of a mass pass through each other at most this long
constexpr f32 kMassStopSpeed = 0.3f;     // m/s lost in a step: it met something
constexpr f32 kKillPlaneY = -30.0f;      // meters; pieces falling below are removed
constexpr f32 kBlastSpeed = 6.0f;        // m/s given to a 40 kg piece right at a blast's edge
constexpr f32 kBlastReferenceMass = 40.0f;

// Fracture tuning.
constexpr u64 kFractureCooldownSteps = 6;   // a fresh piece cannot break in its first 0.1 s
constexpr u32 kMaxFractureGenerations = 3;  // fragments of fragments of fragments, then no more
constexpr u64 kMinFractureVoxels = 48;      // smaller pieces just bounce
constexpr size_t kMaxFracturesInFlight = 6; // spreads the cost of a big collapse over steps
constexpr u32 kMaxFragments = 16;

// Damage to what the debris falls on.
constexpr f32 kMinImpactEnergy = 400.0f;      // joules
constexpr u64 kWorldImpactCooldownSteps = 10; // per piece
constexpr size_t kMaxWorldImpactsPerStep = 3;

// Settling: rubble resting in a pile can creep and wobble against its neighbours for a long
// time (PhysX only sleeps a whole touching group at once). A piece whose fastest point moves
// slower than this for a whole second is put to sleep; a hit or a blast wakes it again.
constexpr f32 kQuietSpeed = 0.15f; // m/s
constexpr u32 kQuietStepsToSleep = 60;

// A sleeping piece is left asleep in water unless how deep it sits changes by this much (the
// water rose or drained), so floating rubble at rest costs nothing.
constexpr f32 kWakeSubmergedChange = 0.05f;

// A blast pushes a heavy piece less than a light one (the push grows with its surface, the mass with
// its volume).
f32 BlastMassFactor(f32 massKg) {
    return std::clamp(std::cbrt(kBlastReferenceMass / std::max(massKg, 0.01f)), 0.1f, 1.6f);
}

} // namespace

DebrisSystem::DebrisSystem(voxel::VoxelWorld& world, physics::PhysicsWorld& physics, Renderer& renderer,
                           const voxel::MaterialRegistry& materials, const WorldSystem& worldSystem, jobs::JobSystem& jobs,
                           std::array<std::unique_ptr<interop::StructureAnalyzer>, 2> analyzers)
    : m_world(world),
      m_physics(physics),
      m_renderer(renderer),
      m_materials(materials),
      m_worldSystem(worldSystem),
      m_jobs(jobs),
      m_cutLoose(world, [&worldSystem](voxel::ChunkCoord c) { return worldSystem.IsLoaded(c); }, jobs, std::move(analyzers[0]), m_blockCache,
                 StructureChecks::Depth::CutLoose),
      m_loads(world, [&worldSystem](voxel::ChunkCoord c) { return worldSystem.IsLoaded(c); }, jobs, std::move(analyzers[1]), m_blockCache,
              StructureChecks::Depth::Everything),
      m_masses(world, jobs),
      m_classes(interop::StructureClassTable::FromMaterials(materials)) {}

// Adds the time until the end of its scope to a line of the profile.
class DebrisSystem::Timed {
public:
    Timed(DebrisSystem& system, Part part) : m_time(system.m_profile[static_cast<size_t>(part)]) {}
    ~Timed() {
        const f64 ms = m_clock.Elapsed() * 1000.0;
        m_time.total += ms;
        m_time.max = std::max(m_time.max, ms);
        ++m_time.calls;
    }
    Timed(const Timed&) = delete;
    Timed& operator=(const Timed&) = delete;

private:
    PartTime& m_time;
    Stopwatch m_clock;
};

DebrisSystem::~DebrisSystem() {
    FinishStepNow();
    DropCar();
    for (const auto& rebuild : m_rebuilds) {
        m_jobs.Wait(rebuild->job);
    }
    for (const auto& fracture : m_fractures) {
        m_jobs.Wait(fracture->job);
    }
    for (const Piece& piece : m_pieces) {
        m_physics.RemoveBody(piece.body);
        m_renderer.RemoveObject(piece.renderId);
    }
    for (const auto& [coord, collider] : m_colliders) {
        if (collider.task) {
            m_jobs.Wait(collider.task->job); // it uses the physics
        }
        m_physics.RemoveBody(collider.body);
    }
}

void DebrisSystem::OnDestruction(std::span<const destruction::DestructionEvent> events) {
    for (const destruction::DestructionEvent& event : events) {
        // Debris takes damage too, even where the world itself lost nothing.
        if (event.kind == destruction::DestructionKind::Explosion || event.kind == destruction::DestructionKind::Cut) {
            m_pendingHits.push_back(event);
        }
        if (event.kind == destruction::DestructionKind::Explosion) {
            m_pendingBlasts.push_back(event);
        }
        if (event.voxelsChanged == 0) {
            continue;
        }
        if (event.kind == destruction::DestructionKind::Build) { // may hold what the running checks find loose
            NoteBuilt();
            continue;
        }
        m_cutLoose.Add(event);
        m_masses.NoteLoss();
        m_damagedAt.try_emplace(event.id, m_clock.Elapsed());
    }
}

void DebrisSystem::NoteBuilt() {
    m_cutLoose.NoteBuilt();
    m_loads.NoteBuilt();
    m_masses.NoteBuilt();
    for (const auto& rebuild : m_rebuilds) {
        rebuild->built = true;
    }
}

void DebrisSystem::PollStructureChecks() {
    if (m_classesDirty && !m_cutLoose.IsRunning() && !m_loads.IsRunning()) {
        m_classes = interop::StructureClassTable::FromMaterials(m_materials);
        m_blockCache->Clear();
        m_classesDirty = false;
    }
    const StreamingSettings& streaming = m_worldSystem.Settings();
    const StructureChecks::Setup setup{.classes = &m_classes,
                                       .materials = &m_materials,
                                       .minChunkY = streaming.minChunkY,
                                       .maxChunkY = streaming.maxChunkY,
                                       .mayStart = !m_classesDirty};
    const Stopwatch clock; // all of it shares kApplySeconds
    PollRebuilds(clock);
    for (StructureChecks* line : {&m_cutLoose, &m_loads}) {
        StructureCheck* check = nullptr;

        {
            Timed timed(*this, Part::Capture);
            check = line->Update(setup);
        }
        if (!check) {
            continue;
        }
        Timed timed(*this, Part::Apply);
        const Applied applied = ApplyStructureCheck(*check, *line, clock);
        if (applied == Applied::NotYet) {
            continue; // goes on in the next step
        }
        if (applied == Applied::Repeat) {
            ++m_stats.staleResults;
            line->Repeat(*check);
        } else {
            for (const destruction::DestructionEvent& e : check->events) {
                if (line == &m_cutLoose) {
                    NoteCutLooseDone(e);
                } else if (const auto damaged = m_damagedAt.find(e.id); damaged != m_damagedAt.end()) {
                    m_fallDelays.push_back(static_cast<f32>(m_clock.Elapsed() - damaged->second));
                    m_damagedAt.erase(damaged);
                }
            }
        }
        line->Finish();
    }
    PollMasses(clock);
}

void DebrisSystem::SetAnchor(Piece& piece) {
    piece.anchorPosition = piece.currentPosition;
    piece.anchorRotation = piece.currentRotation;
    piece.anchorStep = m_stepCount;
    const XMMATRIX rotation = XMMatrixRotationQuaternion(XMLoadFloat4(&piece.currentRotation));
    const XMVECTOR center = XMVectorAdd(XMLoadFloat3(&piece.currentPosition), XMVector3TransformNormal(XMLoadFloat3(&piece.localCenter), rotation));
    const XMVECTOR half = XMVectorAdd(XMVectorAdd(XMVectorAbs(XMVectorScale(rotation.r[0], piece.localCenter.x)),
                                                  XMVectorAbs(XMVectorScale(rotation.r[1], piece.localCenter.y))),
                                      XMVectorAbs(XMVectorScale(rotation.r[2], piece.localCenter.z)));
    XMStoreFloat3(&piece.anchorMin, XMVectorSubtract(center, half));
    XMStoreFloat3(&piece.anchorMax, XMVectorAdd(center, half));
}

void DebrisSystem::Disturb(Piece& piece) {
    piece.anchorStep = m_stepCount;
    if (piece.rests) {
        piece.rests = false;
        piece.held = false;
        m_physics.SetHeld(piece.body, false);
        piece.lastVelocity = {};
        piece.lastAngularVelocity = {};
        m_collidersSettled = false;
    }
}

void DebrisSystem::DisturbInBox(const XMFLOAT3& lo, const XMFLOAT3& hi) {
    for (Piece& p : m_pieces) {
        if (p.rests && p.anchorMin.x < hi.x + kRestMargin && p.anchorMax.x > lo.x - kRestMargin && p.anchorMin.y < hi.y + kRestMargin &&
            p.anchorMax.y > lo.y - kRestMargin && p.anchorMin.z < hi.z + kRestMargin && p.anchorMax.z > lo.z - kRestMargin) {
            Disturb(p);
        }
    }
}

void DebrisSystem::UpdateRest(Piece& piece) {
    if (piece.rests || piece.Vehicle()) {
        return;
    }
    const XMVECTOR local = XMLoadFloat3(&piece.localCenter);
    const XMVECTOR now = XMVectorAdd(XMLoadFloat3(&piece.currentPosition), XMVector3Rotate(local, XMLoadFloat4(&piece.currentRotation)));
    const XMVECTOR then = XMVectorAdd(XMLoadFloat3(&piece.anchorPosition), XMVector3Rotate(local, XMLoadFloat4(&piece.anchorRotation)));
    const f32 cosHalf = std::min(1.0f, std::abs(XMVectorGetX(XMQuaternionDot(XMLoadFloat4(&piece.currentRotation), XMLoadFloat4(&piece.anchorRotation)))));
    const f32 moved = XMVectorGetX(XMVector3Length(XMVectorSubtract(now, then))) + 2.0f * std::acos(cosHalf) * piece.boundingRadius;
    if (moved > kRestDistance) {
        // What rested on it, or against it higher up, may follow.
        const XMFLOAT3 lo = piece.anchorMin, hi = piece.anchorMax;
        for (Piece& p : m_pieces) {
            if (p.rests && (p.anchorMin.y + p.anchorMax.y) * 0.5f > lo.y && p.anchorMin.x < hi.x + kRestMargin && p.anchorMax.x > lo.x - kRestMargin &&
                p.anchorMin.y < hi.y + kRestMargin && p.anchorMin.z < hi.z + kRestMargin && p.anchorMax.z > lo.z - kRestMargin) {
                Disturb(p);
            }
        }
        SetAnchor(piece);
        return;
    }
    if (piece.held || piece.inWater || piece.fracturing) {
        piece.anchorStep = m_stepCount;
        return;
    }
    if (m_stepCount - piece.anchorStep >= kRestSteps) {
        if (piece.groupSteps > 0) {
            piece.groupSteps = 0;
            m_physics.LeaveGroup(piece.body);
        }
        SetAnchor(piece); // its box where it stays
        piece.rests = true;
        piece.held = true;
        m_physics.SetHeld(piece.body, true);
    }
}

void DebrisSystem::NoteCutLooseDone(const destruction::DestructionEvent& event) {
    const auto damaged = m_damagedAt.find(event.id);
    if (damaged != m_damagedAt.end()) { // else only a second look
        m_cutLooseDelays.push_back(static_cast<f32>(m_clock.Elapsed() - damaged->second));
        m_loads.Add(event);
    }
}

void DebrisSystem::PollMasses(const Stopwatch& clock) {
    const MassChecks::Setup setup{.materials = &m_materials,
                                  .groundY = m_worldSystem.Settings().minChunkY * voxel::kChunkEdge + 16,
                                  .isKnown = m_worldSystem.LoadedArea(),
                                  .mayStart = m_worldSystem.IsGenerated() && (m_cutLoose.Waiting() == 0 || m_cutLoose.Waiting() > kBacklogEvents)};
    MassChecks::Look* look = nullptr;
    {
        Timed timed(*this, Part::Capture);
        const u64 looks = m_masses.LooksStarted();
        look = m_masses.Update(setup);
        if (m_masses.LooksStarted() != looks && m_cutLoose.Waiting() > kBacklogEvents) {
            // Much was hit at once: a look at everything is faster than going through all of the damage,
            // and finds whatever that would find loose.
            for (destruction::DestructionEvent& e : m_cutLoose.TakeWaiting()) {
                m_lookEvents.push_back(std::move(e));
            }
        }
    }
    if (!look) {
        m_massStage = MassStage::None;
        return;
    }
    Timed timed(*this, Part::Apply);
    if (m_massStage == MassStage::None) {
        ++m_stats.massLooks;
        m_nextCrumb = 0;
        m_massStage = MassStage::Crumbs;
        m_massGroup += m_massGroup == 0xFFFFFFFFu ? 2u : 1u;
        if (m_stats.massLooks == 1 || look->masses.size() > 8 || (!look->masses.empty() && look->masses.front().voxels >= 20'000)) {
            const voxel::SupportGraph::Report& r = look->report;
            NOVA_LOG_INFO("Whole-world support check: {} mass(es) fall, {} left out | {} chunks, {} parts, {} changed, {} round(s); what "
                          "stands: worst reach {:.2f}, worst load {:.2f} | worker: update {:.1f} ms, search {:.1f} ms, division {:.1f} ms, "
                          "blocks {:.0f} ms; ready after {:.2f} s",
                          look->masses.size(), look->leftOut, r.chunks, r.parts, look->changed, r.rounds, r.worstSpan, r.worstLoad,
                          look->updateMs, r.milliseconds, look->planMs, look->cutMs, look->seconds);
        }
        m_massFrom = m_nextRenderId;
        m_nextBlock = 0;
        for (FallingMass& mass : look->masses) {
            ++m_stats.masses;
            m_stats.massVoxels += mass.voxels;
            if (mass.voxels >= 100'000) {
                NOVA_LOG_INFO("Mass of {} voxels, {:.0f} t falls in {} block(s): {}", mass.voxels, mass.kilograms / 1000.0, mass.blocks.size(),
                              mass.reason == voxel::SupportGraph::Reason::Loose          ? "nothing holds it"
                              : mass.reason == voxel::SupportGraph::Reason::Overreaching ? "it reaches too far from its supports"
                                                                                         : "too heavy for what holds it");
            }
        }
    }
    if (m_massStage == MassStage::Crumbs) {
        m_nextCrumb += ToRubble(std::span(look->crumbs).subspan(m_nextCrumb), clock);
        if (m_nextCrumb < look->crumbs.size()) {
            return;
        }
        m_massStage = MassStage::Preparing;
    }
    if (m_massStage == MassStage::Preparing) { // a large mass has thousands of meshes
        size_t block = 0;
        for (FallingMass& mass : look->masses) {
            for (LoosePart& part : mass.blocks) {
                if (block++ < m_nextBlock) {
                    continue;
                }
                if (clock.Elapsed() > m_share * kApplySeconds) {
                    return;
                }
                ++m_nextBlock;
                const auto upload = [&](PreparedPiece& piece) {
                    if (piece.grid->voxelCount >= kDustVoxels) {
                        piece.renderId = m_nextRenderId++;
                        for (auto& [coord, mesh] : piece.meshes) {
                            m_renderer.UploadObjectMesh(piece.renderId, coord, std::move(mesh));
                        }
                    }
                };
                upload(part.piece);
                std::for_each(part.others.begin(), part.others.end(), upload);
            }
        }
        m_massTo = m_nextRenderId - 1;
        m_nextBlock = 0;
        m_massStage = MassStage::Uploading;
        m_massUploadStart = m_clock.Elapsed();
    }
    if (m_massStage == MassStage::Uploading) {
        // Nothing of the building may be missing for a moment. (Not forever: nothing is uploaded while
        // the window is minimized.)
        if (m_massFrom <= m_massTo && m_clock.Elapsed() - m_massUploadStart < 2.0 && m_renderer.HasPendingUploads(m_massFrom, m_massTo)) {
            return;
        }
        m_massStage = MassStage::TakingOut;
    }
    size_t index = 0;
    for (FallingMass& mass : look->masses) {
        for (LoosePart& block : mass.blocks) {
            if (index++ < m_nextBlock) {
                continue;
            }
            if (clock.Elapsed() > m_share * kApplySeconds) {
                return;
            }
            ++m_nextBlock;
            ChunkVersions versions;
            for (const voxel::SupportGraph::TakenChunk& t : block.taken) {
                versions.emplace(t.coord, t.version);
            }
            destruction::DestructionEvent cause;
            cause.kind = destruction::DestructionKind::Cut; // it just drops
            if (StillThere(m_world, *block.Everything(), versions)) {
                Spawn(block, cause, false);
            } else {
                for (const PreparedPiece& piece : block.others) {
                    m_renderer.RemoveObject(piece.renderId);
                }
                if (block.piece.renderId != 0) {
                    m_renderer.RemoveObject(block.piece.renderId);
                }
                StartRebuild(block.Everything(), cause, false);
            }
        }
    }
    if (m_nextBlock > 0 || look->crumbCount > 0) {
        m_masses.NoteLoss(); // something may have hung from it
    }
    for (Piece& piece : m_pieces) {
        if (piece.waitsForMass && piece.waitedSteps == 0) {
            piece.waitedSteps = 1; // from now on only for the ground
        }
    }
    m_massStage = MassStage::None;
    m_masses.Finish();
    for (const destruction::DestructionEvent& e : m_lookEvents) {
        NoteCutLooseDone(e);
    }
    m_lookEvents.clear();
}

// Takes loose parts out of the world and turns them into pieces and rubble; as many as there is time
// for in this step.
//
// The world may have changed since the check looked at it. Where it did not touch a part, the piece
// made by the check is used. Voxels taken from it (more blasts, cuts, the other line of checks) only
// left it looser, so it is made again from what is left. After a Build something may be held again:
// the whole check is repeated.
DebrisSystem::Applied DebrisSystem::ApplyStructureCheck(StructureCheck& check, StructureChecks& line, const Stopwatch& clock) {
    if (!check.result) {
        NOVA_LOG_ERROR("Structure check failed: {}", check.result.error().message);
        return Applied::Done;
    }
    if (check.built) {
        return Applied::Repeat;
    }
    const interop::StructureResult& result = *check.result;
    if (!std::exchange(check.started, true)) {
        ++m_stats.structureChecks;
        m_stats.lastStructureCheckMs = result.decodeMs + result.analyzeMs;
        m_stats.lastCaptureMs = check.captureMs;
    }
    // What is small or crushed, chunk by chunk.
    check.nextLoose += ToRubble(std::span(check.loose).subspan(check.nextLoose), clock);
    if (check.nextLoose < check.loose.size()) {
        return Applied::NotYet;
    }

    for (; check.next < result.clusters.size(); ++check.next) {
        if (clock.Elapsed() > m_share * kApplySeconds) {
            return Applied::NotYet;
        }
        const interop::StructureCluster& c = result.clusters[check.next];
        const bool isDetached = c.kind == interop::StructureCluster::Kind::Detached;
        ++(isDetached ? check.detached : c.kind == interop::StructureCluster::Kind::Overstressed ? check.overstressed : check.overloaded);

        // Rubble that came to rest on it meanwhile has nothing under it any more.
        if (!check.rubble.empty()) {
            const voxel::ChunkCoord c0 = voxel::ChunkOf({c.min.x - 1, c.min.y - 1, c.min.z - 1});
            const voxel::ChunkCoord c1 = voxel::ChunkOf({c.min.x + c.size[0], c.min.y + c.size[1], c.min.z + c.size[2]});
            std::erase_if(check.rubble, [&](const voxel::ChunkCoord& r) {
                if (r.x < c0.x || r.x > c1.x || r.y < c0.y || r.y > c1.y || r.z < c0.z || r.z > c1.z) {
                    return false;
                }
                const voxel::VoxelCoord o = voxel::ChunkOrigin(r);
                destruction::DestructionEvent look;
                look.kind = destruction::DestructionKind::Cut;
                look.center = {o.x + voxel::kChunkEdge * 0.5, o.y + voxel::kChunkEdge * 0.5, o.z + voxel::kChunkEdge * 0.5};
                look.radius = voxel::kChunkEdge * 0.9f; // reaches its corners
                m_cutLoose.Add(look);
                return true;
            });
        }
        if (StructureCheck::IsLoose(c)) {
            continue; // done above
        }
        // The cause: the explosion nearest to the cluster, if any (it throws the piece).
        const f64 mid[3] = {c.min.x + c.size[0] * 0.5, c.min.y + c.size[1] * 0.5, c.min.z + c.size[2] * 0.5};
        const destruction::DestructionEvent* cause = &check.events.front();
        f64 best = 1e300;
        for (const destruction::DestructionEvent& e : check.events) {
            const f64 d = (e.center[0] - mid[0]) * (e.center[0] - mid[0]) + (e.center[1] - mid[1]) * (e.center[1] - mid[1]) +
                          (e.center[2] - mid[2]) * (e.center[2] - mid[2]);
            if (e.kind == destruction::DestructionKind::Explosion && d < best) {
                best = d;
                cause = &e;
            }
        }
        LoosePart& part = *check.parts[check.next];
        if (StillThere(m_world, *part.piece.grid, check.captured)) {
            Spawn(part, *cause, isDetached);
        } else {
            StartRebuild(part.piece.grid, *cause, isDetached);
            ++check.rebuilt;
        }
        if (c.kind == interop::StructureCluster::Kind::Overloaded) {
            ++m_stats.piecesFromLoad;
        } else if (!isDetached) {
            ++m_stats.piecesFromStress;
        }
    }
    m_stats.lastApplyMs = clock.Elapsed() * 1000.0;
    if (check.detached + check.overstressed + check.overloaded > 0) {
        NOVA_LOG_INFO("{} structure check ({} event(s), first #{}): {} piece(s) cut loose, {} overhang(s) broke under their own "
                      "weight, {} part(s) too heavy for what was left under them, {} made again | main thread: capture {:.2f} ms ({} "
                      "chunks) | worker: decode {:.2f} ms, Rust analysis {:.2f} ms ({} seeds, {} voxels searched), pieces "
                      "prepared {:.2f} ms",
                      &line == &m_cutLoose ? "Quick" : "Full", check.events.size(), check.events.front().id, check.detached,
                      check.overstressed, check.overloaded, check.rebuilt, check.captureMs, check.chunks, result.decodeMs,
                      result.analyzeMs, result.seeds, result.connectivityVoxels + result.structureVoxels, check.prepareMs);
    }
    return Applied::Done;
}

size_t DebrisSystem::ToRubble(std::span<const voxel::VoxelCoord> voxels, const Stopwatch& clock) {
    size_t done = 0;
    while (done < voxels.size() && (done == 0 || clock.Elapsed() <= m_share * kApplySeconds)) {
        size_t end = done;
        for (u32 chunks = 0; end < voxels.size(); ++end) {
            if ((end == done || voxel::ChunkOf(voxels[end]) != voxel::ChunkOf(voxels[end - 1])) && ++chunks > kChunksAtOnce) {
                break;
            }
        }
        ChunksToRubble(voxels.subspan(done, end - done));
        done = end;
    }
    return done;
}

void DebrisSystem::ChunksToRubble(std::span<const voxel::VoxelCoord> voxels) {
    m_world.ClearVoxels(voxels, [&](voxel::ChunkCoord coord, std::vector<voxel::MaterialId>&& materials, u32 count) {
        auto grid = std::make_shared<voxel::DetachedCluster>();
        grid->min = voxel::ChunkOrigin(coord);
        grid->size = {voxel::kChunkEdge, voxel::kChunkEdge, voxel::kChunkEdge};
        grid->materials = std::move(materials);
        grid->voxelCount = count;
        const voxel::VoxelCoord o = grid->min;
        m_stats.dustVoxels += count;
        m_rubble.push_back({.voxels = std::move(grid),
                            .origin = {static_cast<f32>(o.x), static_cast<f32>(o.y), static_cast<f32>(o.z)},
                            .colorOrigin = o});
    });
}

void DebrisSystem::StartRebuild(std::shared_ptr<const voxel::DetachedCluster> whole, const destruction::DestructionEvent& cause, bool thrown) {
    const voxel::DetachedCluster& grid = *whole;
    if (grid.voxelCount == 0) {
        return;
    }
    auto rebuild = std::make_shared<Rebuild>();
    rebuild->cause = cause;
    rebuild->thrown = thrown;
    rebuild->around.kind = destruction::DestructionKind::Cut;
    rebuild->around.center = {grid.min.x + grid.size[0] * 0.5, grid.min.y + grid.size[1] * 0.5, grid.min.z + grid.size[2] * 0.5};
    rebuild->around.radius = 0.5f * std::sqrt(static_cast<f32>(grid.size[0]) * grid.size[0] + static_cast<f32>(grid.size[1]) * grid.size[1] +
                                              static_cast<f32>(grid.size[2]) * grid.size[2]);
    SharedChunks chunks = ShareChunksOf(m_world, grid);
    for (const auto& [coord, chunk] : chunks) {
        rebuild->versions[coord] = m_world.Version(coord);
    }
    rebuild->job = m_jobs.Submit(
        [rebuild = rebuild.get(), whole = std::move(whole), chunks = std::move(chunks), materials = m_materials]() mutable { // m_rebuilds keeps it alive
            const voxel::DetachedCluster left = WhatIsLeft(chunks, *whole);
            chunks.clear(); // edits do not have to copy them any longer
            if (left.voxelCount == 0) {
                return;
            }
            for (voxel::DetachedCluster& part : voxel::SplitIntoFragments(left, 1, 0)) { // one seed: just what hangs together
                part.min = {part.min.x + left.min.x, part.min.y + left.min.y, part.min.z + left.min.z};
                rebuild->parts.push_back(PreparePart(std::move(part), materials));
            }
        },
        {}, jobs::JobPriority::High);
    m_rebuilds.push_back(std::move(rebuild));
}

void DebrisSystem::PollRebuilds(const Stopwatch& clock) {
    if (m_rebuilds.empty()) {
        return;
    }
    Timed timed(*this, Part::Apply);
    for (size_t i = 0; i < m_rebuilds.size();) {
        const std::shared_ptr<Rebuild> rebuild = m_rebuilds[i]; // more may be added below
        if (!rebuild->job.IsComplete()) {
            ++i;
            continue;
        }
        if (rebuild->built && rebuild->next == 0 && !rebuild->dropped) {
            m_cutLoose.Add(rebuild->around);
            m_loads.Add(rebuild->around);
            rebuild->dropped = true;
        }
        for (; !rebuild->dropped && rebuild->next < rebuild->parts.size(); ++rebuild->next) {
            if (clock.Elapsed() > m_share * kApplySeconds) {
                return;
            }
            LoosePart& part = rebuild->parts[rebuild->next];
            if (StillThere(m_world, *part.piece.grid, rebuild->versions)) {
                Spawn(part, rebuild->cause, rebuild->thrown);
            } else {
                StartRebuild(part.piece.grid, rebuild->cause, rebuild->thrown);
            }
        }
        m_rebuilds.erase(m_rebuilds.begin() + static_cast<std::ptrdiff_t>(i));
    }
}

void DebrisSystem::Spawn(LoosePart& part, const destruction::DestructionEvent& cause, bool throwFromBlast) {
    // 1. Take the voxels out of the world (persisted like any other edit).
    for (voxel::DetachedCluster& feet : part.TakeOut(m_world)) {
        const voxel::VoxelCoord o = feet.min;
        m_stats.dustVoxels += feet.voxelCount;
        m_rubble.push_back({.voxels = std::make_shared<voxel::DetachedCluster>(std::move(feet)),
                            .origin = {static_cast<f32>(o.x), static_cast<f32>(o.y), static_cast<f32>(o.z)},
                            .colorOrigin = o});
    }
    m_masses.NoteLoss();
    for (voxel::DetachedCluster& bit : part.bits) {
        const voxel::VoxelCoord o = bit.min;
        m_stats.dustVoxels += bit.voxelCount;
        m_rubble.push_back({.voxels = std::make_shared<voxel::DetachedCluster>(std::move(bit)),
                            .origin = {static_cast<f32>(o.x), static_cast<f32>(o.y), static_cast<f32>(o.z)},
                            .colorOrigin = o});
    }
    const bool ofMass = !part.taken.empty();
    for (PreparedPiece& other : part.others) {
        const voxel::VoxelCoord o = other.grid->min;
        const u64 voxels = other.grid->voxelCount;
        physics::DynamicBodyDesc desc;
        desc.position = {o.x * kVoxel, o.y * kVoxel, o.z * kVoxel};
        desc.group = m_massGroup;
        if (CreatePreparedPiece(std::move(other), o, desc, 0)) {
            m_stats.voxelsDetached += voxels;
            m_pieces.back().waitsForMass = ofMass;
            m_pieces.back().groupSteps = ofMass ? kMassGroupSteps : 0;
        }
    }
    if (part.piece.grid->voxelCount == 0) {
        return;
    }
    const voxel::DetachedCluster& cluster = *part.piece.grid;
    const voxel::VoxelCoord min = cluster.min;
    if (cluster.voxelCount < kDustVoxels) {
        m_stats.dustVoxels += cluster.voxelCount;
        m_rubble.push_back({.voxels = std::move(part.piece.grid),
                            .origin = {static_cast<f32>(min.x), static_cast<f32>(min.y), static_cast<f32>(min.z)},
                            .colorOrigin = min});
        return;
    }

    // 2. Blasts throw pieces away from the center; cuts and overloads just let them drop.
    const XMFLOAT3 origin{min.x * kVoxel, min.y * kVoxel, min.z * kVoxel};
    const XMFLOAT3 localCenter{cluster.size[0] * 0.5f * kVoxel, cluster.size[1] * 0.5f * kVoxel,
                               cluster.size[2] * 0.5f * kVoxel};
    physics::DynamicBodyDesc desc;
    desc.position = origin;
    desc.group = ofMass ? m_massGroup : 0;
    if (throwFromBlast && cause.kind == destruction::DestructionKind::Explosion) {
        const XMFLOAT3 center{static_cast<f32>(cause.center[0]) * kVoxel, static_cast<f32>(cause.center[1]) * kVoxel,
                              static_cast<f32>(cause.center[2]) * kVoxel};
        XMVECTOR away = XMVectorSubtract(XMVectorAdd(XMLoadFloat3(&origin), XMLoadFloat3(&localCenter)),
                                         XMLoadFloat3(&center));
        const f32 distance = XMVectorGetX(XMVector3Length(away));
        const f32 reach = cause.radius * kVoxel * 2.0f;
        const f32 speed = kBlastSpeed * BlastMassFactor(part.piece.mass) *
                          std::clamp(1.0f - distance / std::max(reach, 0.01f), 0.15f, 1.0f) *
                          std::sqrt(std::clamp(cause.power, 0.0f, 2.0f));
        XMStoreFloat3(&desc.linearVelocity, XMVectorScale(XMVector3Normalize(away), speed));
        desc.angularVelocity = {0.6f * speed * ((m_nextRenderId & 1) ? 1.0f : -1.0f), 0.0f, 0.4f * speed};
    }
    const u64 voxelCount = cluster.voxelCount;
    if (CreatePreparedPiece(std::move(part.piece), min, desc, 0)) {
        m_stats.voxelsDetached += voxelCount;
        m_pieces.back().waitsForMass = ofMass;
        m_pieces.back().groupSteps = ofMass ? kMassGroupSteps : 0;
    }
}

bool DebrisSystem::CreatePiece(voxel::DetachedCluster&& voxels, voxel::VoxelCoord colorOrigin,
                               const physics::DynamicBodyDesc& desc, u32 generation) {
    if (voxels.voxelCount < kDustVoxels) {
        m_stats.dustVoxels += voxels.voxelCount;
        return false;
    }
    return CreatePreparedPiece(PreparePiece(std::move(voxels), m_materials), colorOrigin, desc, generation);
}

bool DebrisSystem::CreatePreparedPiece(PreparedPiece&& prepared, voxel::VoxelCoord colorOrigin,
                                       const physics::DynamicBodyDesc& desc, u32 generation) {
    const voxel::DetachedCluster& grid = *prepared.grid;
    if (grid.voxelCount < kDustVoxels) {
        m_stats.dustVoxels += grid.voxelCount;
        return false;
    }
    if (m_pieces.size() >= kMaxPieces) { // too many: one falls apart
        const size_t least = LeastImportantPiece();
        Crumble(m_pieces[least], m_pieces[least].voxels);
        RemovePiece(least);
    }

    Piece piece;
    piece.renderId = prepared.renderId != 0 ? prepared.renderId : m_nextRenderId++;
    piece.colorOrigin = colorOrigin;
    piece.localCenter = {grid.size[0] * 0.5f * kVoxel, grid.size[1] * 0.5f * kVoxel, grid.size[2] * 0.5f * kVoxel};
    piece.boundingRadius = std::sqrt(piece.localCenter.x * piece.localCenter.x +
                                     piece.localCenter.y * piece.localCenter.y +
                                     piece.localCenter.z * piece.localCenter.z);
    piece.currentPosition = desc.position;
    piece.previousPosition = desc.position;
    piece.currentRotation = desc.rotation;
    piece.previousRotation = desc.rotation;
    piece.spawnStep = m_stepCount;
    piece.generation = generation;

    piece.lastVelocity = desc.linearVelocity;
    piece.lastAngularVelocity = desc.angularVelocity;
    // CCD only for small pieces: they are the ones fast enough to tunnel, and CCD on compounds of
    // hundreds of boxes made each step take seconds after a big piece shattered.
    physics::DynamicBodyDesc bodyDesc = desc;
    bodyDesc.continuousCollision = piece.boundingRadius <= 0.25f && prepared.shape.size() <= 48;
    piece.body = m_physics.CreateDynamic(prepared.shape, bodyDesc);
    if (piece.body == physics::kInvalidBody) {
        m_stats.dustVoxels += grid.voxelCount;
        m_renderer.RemoveObject(piece.renderId);
        return false;
    }
    piece.mass = m_physics.GetMass(piece.body);
    piece.strength = static_cast<f32>(prepared.strengthSum / static_cast<f64>(grid.voxelCount));
    piece.breakSpeed = voxel::BreakSpeed(piece.strength, piece.mass);
    if (prepared.renderId == 0) {
        for (auto& [coord, mesh] : prepared.meshes) {
            m_renderer.UploadObjectMesh(piece.renderId, coord, std::move(mesh));
        }
    }

    m_stats.piecesSpawned++;
    if (generation == 0) {
        NOVA_LOG_INFO("Debris piece {}: {} voxels, {} collision boxes, {:.1f} kg, breaks at {:.1f} m/s, spawned at "
                      "({:.3f}, {:.3f}, {:.3f}) size {}x{}x{}",
                      piece.renderId, grid.voxelCount, prepared.shape.size(), piece.mass,
                      piece.breakSpeed, piece.currentPosition.x, piece.currentPosition.y, piece.currentPosition.z,
                      grid.size[0], grid.size[1], grid.size[2]);
    }
    piece.buoyancySamples = std::move(prepared.buoyancySamples);
    piece.volumePerSample = prepared.volumePerSample;
    piece.voxels = std::move(prepared.grid);
    m_pieces.push_back(std::move(piece));
    SetAnchor(m_pieces.back());
    return true;
}

void DebrisSystem::StartFracture(Piece& piece, f32 impactSpeed, const std::optional<XMFLOAT3>& worldPoint) {
    // Each fragment keeps at least ~24 voxels on average.
    const f32 energy = 0.5f * piece.mass * impactSpeed * impactSpeed;
    const u32 count = std::min<u32>(voxel::FragmentCount(energy, piece.strength, kMaxFragments),
                                    static_cast<u32>(std::min<u64>(piece.voxels->voxelCount / 24, 255)));
    if (count < 2) {
        return;
    }
    auto task = std::make_shared<FractureTask>();
    task->piece = piece.renderId;
    task->impactSpeed = impactSpeed;
    task->fragmentCount = count;
    task->seed = (static_cast<u64>(piece.renderId) << 20) ^ m_stepCount;
    task->voxels = piece.voxels;
    task->materials = m_materials;
    if (worldPoint) {
        XMFLOAT3 local;
        XMStoreFloat3(&local, XMVectorScale(XMVector3InverseRotate(XMVectorSubtract(XMLoadFloat3(&*worldPoint),
                                                                                    XMLoadFloat3(&piece.currentPosition)),
                                                                   XMLoadFloat4(&piece.currentRotation)),
                                            1.0f / kVoxel));
        task->impact = {local.x, local.y, local.z};
    }
    piece.fracturing = true;
    task->job = m_jobs.Submit(
        [task = task.get()] { // m_fractures keeps the task alive until the job is done
            auto fragments = voxel::SplitIntoFragments(*task->voxels, task->fragmentCount, task->seed, task->impact);
            task->split = fragments.size();
            if (fragments.size() < 2) {
                return;
            }
            for (voxel::DetachedCluster& fragment : fragments) {
                if (fragment.voxelCount < kDustVoxels) {
                    task->dust += fragment.voxelCount;
                    task->AddCrumbs(fragment);
                    continue;
                }
                const voxel::VoxelCoord offset = fragment.min;
                fragment.min = {0, 0, 0};
                task->fragments.push_back({offset, PreparePiece(std::move(fragment), task->materials)});
            }
        },
        {}, jobs::JobPriority::High);
    m_fractures.push_back(std::move(task));
}

std::optional<voxel::RayHit> DebrisSystem::Raycast(const voxel::VoxelSpacePoint& origin, const voxel::VoxelSpacePoint& direction,
                                                   f64 maxDistance) const {
    return RaycastPieces(origin, direction, maxDistance, nullptr);
}

std::optional<DebrisSystem::ObjectHit> DebrisSystem::FindObject(const voxel::VoxelSpacePoint& origin,
                                                                const voxel::VoxelSpacePoint& direction, f64 maxDistance) const {
    ObjectHit found;
    const auto hit = RaycastPieces(origin, direction, maxDistance, &found.object);
    if (!hit) {
        return std::nullopt;
    }
    found.distance = hit->distance;
    return found;
}

std::optional<XMFLOAT3> DebrisSystem::VelocityAt(RenderObjectId object, const XMFLOAT3& worldPoint) const {
    for (const Piece& piece : m_pieces) {
        if (piece.renderId == object) {
            const XMVECTOR center = XMVectorAdd(XMLoadFloat3(&piece.currentPosition),
                                                XMVector3Rotate(XMLoadFloat3(&piece.localCenter), XMLoadFloat4(&piece.currentRotation)));
            XMFLOAT3 v;
            XMStoreFloat3(&v, XMVectorAdd(XMLoadFloat3(&piece.lastVelocity),
                                          XMVector3Cross(XMLoadFloat3(&piece.lastAngularVelocity),
                                                         XMVectorSubtract(XMLoadFloat3(&worldPoint), center))));
            return v;
        }
    }
    return std::nullopt;
}

std::optional<voxel::RayHit> DebrisSystem::RaycastPieces(const voxel::VoxelSpacePoint& origin, const voxel::VoxelSpacePoint& direction,
                                                         f64 maxDistance, RenderObjectId* object, Only only) const {
    const XMVECTOR from = XMVectorSet(static_cast<f32>(origin[0]) * kVoxel, static_cast<f32>(origin[1]) * kVoxel,
                                      static_cast<f32>(origin[2]) * kVoxel, 0);
    const XMVECTOR dir = XMVector3Normalize(XMVectorSet(static_cast<f32>(direction[0]), static_cast<f32>(direction[1]),
                                                        static_cast<f32>(direction[2]), 0));
    std::optional<voxel::RayHit> best;
    for (const Piece& piece : m_pieces) {
        if (!piece.voxels || (only == Only::Boat && !piece.boat) || (only == Only::Car && !piece.car)) {
            continue;
        }
        const XMVECTOR rotation = XMLoadFloat4(&piece.currentRotation);
        const XMVECTOR position = XMLoadFloat3(&piece.currentPosition);
        const XMVECTOR center = XMVectorAdd(position, XMVector3Rotate(XMLoadFloat3(&piece.localCenter), rotation));
        const XMVECTOR toCenter = XMVectorSubtract(center, from);
        const f32 along = std::max(0.0f, XMVectorGetX(XMVector3Dot(toCenter, dir)));
        const f32 miss = XMVectorGetX(XMVector3Length(XMVectorSubtract(toCenter, XMVectorScale(dir, along))));
        if (miss > piece.boundingRadius) {
            continue;
        }
        XMFLOAT3 o, d;
        XMStoreFloat3(&o, XMVectorScale(XMVector3InverseRotate(XMVectorSubtract(from, position), rotation), 1.0f / kVoxel));
        XMStoreFloat3(&d, XMVector3InverseRotate(dir, rotation));
        auto hit = voxel::RaycastPiece(*piece.voxels, {o.x, o.y, o.z}, {d.x, d.y, d.z}, best ? best->distance : maxDistance);
        if (!hit) {
            continue;
        }
        // Back to the world; the normal becomes the nearest axis.
        XMFLOAT3 n;
        XMStoreFloat3(&n, XMVector3Rotate(XMVectorSet(static_cast<f32>(hit->normal[0]), static_cast<f32>(hit->normal[1]),
                                                      static_cast<f32>(hit->normal[2]), 0),
                                          rotation));
        const std::array<f32, 3> normal{n.x, n.y, n.z};
        size_t axis = 0;
        for (size_t a = 1; a < 3; ++a) {
            axis = std::abs(normal[a]) > std::abs(normal[axis]) ? a : axis;
        }
        hit->normal = {0, 0, 0};
        hit->normal[axis] = normal[axis] > 0.0f ? 1 : normal[axis] < 0.0f ? -1 : 0;
        XMFLOAT3 unit;
        XMStoreFloat3(&unit, dir);
        hit->point = {origin[0] + unit.x * hit->distance, origin[1] + unit.y * hit->distance, origin[2] + unit.z * hit->distance};
        hit->voxel = {static_cast<i32>(std::floor(hit->point[0])), static_cast<i32>(std::floor(hit->point[1])),
                      static_cast<i32>(std::floor(hit->point[2]))};
        best = hit;
        if (object) {
            *object = piece.renderId;
        }
    }
    return best;
}

// Notes an explosion or a cut on every piece it reaches.
void DebrisSystem::HitPieces(const destruction::DestructionEvent& event) {
    const XMVECTOR center = XMVectorSet(static_cast<f32>(event.center[0]) * kVoxel, static_cast<f32>(event.center[1]) * kVoxel,
                                        static_cast<f32>(event.center[2]) * kVoxel, 0);
    for (Piece& piece : m_pieces) {
        XMFLOAT3 local;
        XMStoreFloat3(&local, XMVectorScale(XMVector3InverseRotate(XMVectorSubtract(center, XMLoadFloat3(&piece.currentPosition)),
                                                                   XMLoadFloat4(&piece.currentRotation)),
                                            1.0f / kVoxel));
        destruction::PieceHit hit{event.kind, {local.x, local.y, local.z}, event.radius, event.power, {}};
        if (event.strike) {
            hit.strike = {static_cast<f32>((*event.strike)[0]), static_cast<f32>((*event.strike)[1]), static_cast<f32>((*event.strike)[2])};
        }
        if (piece.voxels && destruction::Reaches(hit, piece.voxels->size)) {
            piece.hits.push_back(hit);
        }
    }
}

void DebrisSystem::StartDamage(Piece& piece) {
    auto task = std::make_shared<FractureTask>();
    task->piece = piece.renderId;
    task->hits = std::exchange(piece.hits, {});
    task->voxels = piece.voxels;
    task->materials = m_materials;
    piece.fracturing = true;
    task->job = m_jobs.Submit(
        [task = task.get()] {
            voxel::DetachedCluster grid = *task->voxels;
            const auto lost = task->Crumbs();
            task->removed = destruction::DamagePiece(grid, task->hits, task->materials, lost.get());
            if (task->removed == 0) {
                task->crumbs.reset();
                return;
            }
            for (voxel::DetachedCluster& part : voxel::SplitIntoFragments(grid, 1, 0)) { // one seed: just what hangs together
                if (part.voxelCount < kDustVoxels) {
                    task->dust += part.voxelCount;
                    task->AddCrumbs(part);
                    continue;
                }
                const voxel::VoxelCoord offset = part.min;
                part.min = {0, 0, 0};
                task->fragments.push_back({offset, PreparePiece(std::move(part), task->materials)});
            }
        },
        {}, jobs::JobPriority::High);
    m_fractures.push_back(std::move(task));
}

// Replaces pieces whose fragments are ready.
void DebrisSystem::PollFractures() {
    for (size_t f = 0; f < m_fractures.size();) {
        if (!m_fractures[f]->job.IsComplete()) {
            ++f;
            continue;
        }
        const std::shared_ptr<FractureTask> task = std::move(m_fractures[f]);
        m_fractures.erase(m_fractures.begin() + static_cast<std::ptrdiff_t>(f));
        const auto it =
            std::find_if(m_pieces.begin(), m_pieces.end(), [&](const Piece& p) { return p.renderId == task->piece; });
        if (it == m_pieces.end()) {
            continue; // removed meanwhile
        }
        const bool shot = !task->hits.empty(); // carved by a blast or the laser, not shattered
        if (shot ? task->removed == 0 : task->split < 2) {
            if (!shot) {
                it->breakSpeed = std::numeric_limits<f32>::max(); // cannot split further
            }
            it->fracturing = false;
            continue;
        }
        const Piece parent = *it;
        const physics::BodyState state = m_physics.GetState(parent.body);
        if (task->crumbs && task->crumbs->voxelCount > 0) {
            Crumble(parent, task->crumbs);
            if (shot) {
                const destruction::PieceHit& hit = task->hits.front();
                destruction::RubbleSource& source = m_rubble.back();
                XMFLOAT3 center;
                XMStoreFloat3(&center, XMVectorAdd(XMVector3Rotate(XMVectorSet(static_cast<f32>(hit.center[0]), static_cast<f32>(hit.center[1]),
                                                                               static_cast<f32>(hit.center[2]), 0),
                                                                   XMLoadFloat4(&source.rotation)),
                                                   XMVectorSet(source.origin[0], source.origin[1], source.origin[2], 0)));
                source.cause = hit.kind == destruction::DestructionKind::Cut ? destruction::RubbleSource::Cause::Cut
                               : hit.strike                                  ? destruction::RubbleSource::Cause::Strike
                                                                             : destruction::RubbleSource::Cause::Blast;
                source.center = {center.x, center.y, center.z};
                source.radius = hit.radius;
                source.power = hit.power;
                source.direction = hit.strike.value_or(std::array<f32, 3>{});
            }
        }
        const FractureTask::Fragment* car = parent.car ? CarAfterDamage(*task) : nullptr;
        if (car) {
            it->fracturing = false;
        } else if (parent.car) {
            for (size_t i = 0; i < 4; ++i) {
                if (!m_car->Dynamics().Wheels()[i].lost) {
                    LoosenWheel(i, state);
                }
            }
            RemovePiece(CarIndex());
        } else {
            RemovePiece(static_cast<size_t>(it - m_pieces.begin()));
        }
        m_stats.dustVoxels += task->dust;
        if (shot) {
            ++m_stats.piecesDamaged;
            m_stats.voxelsShotOff += task->removed;
            // What leaned on it may have lost its support.
            const f32 r = 2.0f * parent.boundingRadius + 0.1f;
            m_physics.ActivateBodiesInBox({state.position.x - r, state.position.y - r, state.position.z - r},
                                          {state.position.x + r, state.position.y + r, state.position.z + r});
        } else {
            ++m_stats.fractures;
        }

        const XMVECTOR rotation = XMLoadFloat4(&state.rotation);
        const XMVECTOR position = XMLoadFloat3(&state.position);
        const XMVECTOR omega = XMLoadFloat3(&state.angularVelocity);
        const XMVECTOR velocity = XMLoadFloat3(&state.linearVelocity);
        const XMVECTOR center = XMLoadFloat3(&state.centerOfMass);
        const f32 spread = shot ? 0.0f : std::clamp(task->impactSpeed * 0.12f, 0.3f, 2.0f); // fragments fly apart a little

        u32 spawned = 0;
        // The boat stays the boat while its largest part is most of it.
        const FractureTask::Fragment* boat = nullptr;
        if (parent.boat) {
            for (const FractureTask::Fragment& fragment : task->fragments) {
                if (fragment.prepared.grid->voxelCount * 2 > m_boatVoxels) {
                    boat = &fragment;
                }
            }
            if (!boat) {
                NOVA_LOG_INFO("The boat is wrecked");
            }
        }
        for (FractureTask::Fragment& fragment : task->fragments) {
            if (&fragment == car) {
                continue;
            }
            const bool isBoat = &fragment == boat;
            const voxel::DetachedCluster& grid = *fragment.prepared.grid;
            const XMVECTOR localOrigin =
                XMVectorSet(fragment.offset.x * kVoxel, fragment.offset.y * kVoxel, fragment.offset.z * kVoxel, 0);
            const XMVECTOR localMid =
                XMVectorAdd(localOrigin, XMVectorSet(grid.size[0] * 0.5f * kVoxel, grid.size[1] * 0.5f * kVoxel,
                                                     grid.size[2] * 0.5f * kVoxel, 0));
            const XMVECTOR r = XMVectorSubtract(XMVectorAdd(position, XMVector3Rotate(localMid, rotation)), center);
            XMVECTOR v = XMVectorAdd(velocity, XMVector3Cross(omega, r));
            if (XMVectorGetX(XMVector3LengthSq(r)) > 1e-8f) {
                v = XMVectorAdd(v, XMVectorScale(XMVector3Normalize(r), spread));
            }
            physics::DynamicBodyDesc desc;
            XMStoreFloat3(&desc.position, XMVectorAdd(position, XMVector3Rotate(localOrigin, rotation)));
            desc.rotation = state.rotation;
            XMStoreFloat3(&desc.linearVelocity, v);
            desc.angularVelocity = state.angularVelocity;
            const voxel::VoxelCoord colorOrigin{parent.colorOrigin.x + fragment.offset.x,
                                                parent.colorOrigin.y + fragment.offset.y,
                                                parent.colorOrigin.z + fragment.offset.z};
            const std::array<i32, 3> size = grid.size;
            if (!CreatePreparedPiece(std::move(fragment.prepared), colorOrigin, desc, parent.generation + (shot ? 0u : 1u))) {
                continue;
            }
            ++spawned;
            if (isBoat) {
                m_pieces.back().boat = true;
                m_pieces.back().breakSpeed = std::numeric_limits<f32>::max();
                const f32 shift[3] = {fragment.offset.x * kVoxel, fragment.offset.y * kVoxel, fragment.offset.z * kVoxel};
                for (water::BoatHull::Column& c : m_boatHull.columns) {
                    c.x -= shift[0];
                    c.bottom -= shift[1];
                    c.top -= shift[1];
                    c.z -= shift[2];
                }
                for (XMFLOAT3* p : {&m_boatHull.propeller, &m_boatHull.min, &m_boatHull.max}) {
                    *p = {p->x - shift[0], p->y - shift[1], p->z - shift[2]};
                }
                for (size_t a = 0; a < 3; ++a) {
                    m_boatShift[a] += shift[a];
                }
            }
            for (destruction::PieceHit hit : parent.hits) { // what hit it while it was being taken apart
                hit.center[0] -= fragment.offset.x;
                hit.center[1] -= fragment.offset.y;
                hit.center[2] -= fragment.offset.z;
                if (destruction::Reaches(hit, size)) {
                    m_pieces.back().hits.push_back(hit);
                }
            }
        }
        if (shot) {
            NOVA_LOG_DEBUG("Debris piece {} ({} voxels) lost {} voxels, {} part(s) left", parent.renderId,
                           parent.voxels->voxelCount, task->removed, spawned);
            continue;
        }
        m_stats.fragmentsSpawned += spawned;
        NOVA_LOG_INFO("Debris piece {} ({} voxels, {:.0f} kg) shattered at {:.1f} m/s (breaks at {:.1f}): {} fragments, {} "
                      "large enough to simulate",
                      parent.renderId, parent.voxels->voxelCount, parent.mass, task->impactSpeed, parent.breakSpeed,
                      task->split, spawned);
    }
}


void DebrisSystem::PushExistingPieces(const destruction::DestructionEvent& explosion) {
    const XMVECTOR center = XMVectorSet(static_cast<f32>(explosion.center[0]) * kVoxel,
                                        static_cast<f32>(explosion.center[1]) * kVoxel,
                                        static_cast<f32>(explosion.center[2]) * kVoxel, 0.0f);
    const f32 reach = explosion.radius * kVoxel * 2.5f;
    for (Piece& piece : m_pieces) {
        const physics::BodyState state = m_physics.GetState(piece.body);
        const XMVECTOR away = XMVectorSubtract(XMLoadFloat3(&state.centerOfMass), center);
        const f32 distance = XMVectorGetX(XMVector3Length(away));
        if (distance > reach + piece.boundingRadius) {
            continue;
        }
        const f32 speed = kBlastSpeed * BlastMassFactor(piece.mass) * std::clamp(1.0f - distance / reach, 0.2f, 1.0f);
        XMFLOAT3 impulse;
        XMStoreFloat3(&impulse, XMVectorScale(XMVector3Normalize(away), speed * piece.mass));
        Disturb(piece);
        m_physics.AddImpulse(piece.body, impulse, state.centerOfMass);
        piece.ignoreNextImpact = true; // the push is not a collision
    }
}



void DebrisSystem::SpawnObject(voxel::DetachedCluster&& voxels, voxel::VoxelCoord worldMin) {
    FinishStepNow();
    physics::DynamicBodyDesc desc;
    desc.position = {worldMin.x * kVoxel, worldMin.y * kVoxel, worldMin.z * kVoxel};
    const u64 count = voxels.voxelCount;
    if (CreatePiece(std::move(voxels), worldMin, desc, 0)) {
        NOVA_LOG_INFO("Spawned a loose object of {} voxels at ({:.2f}, {:.2f}, {:.2f})", count, desc.position.x,
                      desc.position.y, desc.position.z);
    }
}

bool DebrisSystem::SpawnBoat(voxel::DetachedCluster&& voxels, const XMFLOAT3& position, f32 heading, water::BoatHull hull) {
    FinishStepNow();
    physics::DynamicBodyDesc desc;
    desc.position = position;
    XMStoreFloat4(&desc.rotation, XMQuaternionRotationRollPitchYaw(0.0f, heading, 0.0f));
    const u64 count = voxels.voxelCount;
    if (!CreatePiece(std::move(voxels), {0, 0, 0}, desc, 0)) {
        return false;
    }
    Piece& piece = m_pieces.back();
    piece.boat = true;
    piece.breakSpeed = std::numeric_limits<f32>::max();
    m_boatHull = std::move(hull);
    m_boatVoxels = count;
    m_boatShift = {};
    m_boatControls = {};
    return true;
}

std::optional<DebrisSystem::BoatState> DebrisSystem::Boat() const {
    for (const Piece& piece : m_pieces) {
        if (piece.boat) {
            BoatState state;
            XMStoreFloat3(&state.position, XMVectorLerp(XMLoadFloat3(&piece.previousPosition), XMLoadFloat3(&piece.currentPosition),
                                                        m_renderAlpha));
            XMStoreFloat4(&state.rotation, XMQuaternionNormalize(XMQuaternionSlerp(
                                               XMLoadFloat4(&piece.previousRotation), XMLoadFloat4(&piece.currentRotation), m_renderAlpha)));
            state.velocity = piece.lastVelocity;
            state.hull = &m_boatHull;
            state.gridShift = m_boatShift;
            return state;
        }
    }
    return std::nullopt;
}

void DebrisSystem::ApplyBoatForces(const Piece& piece, const physics::BodyState& state) {
    // The drawn waves are only shading; let the boat rock a little on them.
    const f32 t = static_cast<f32>(static_cast<f64>(m_stepCount) * static_cast<f64>(m_physics.FixedTimestep()));
    const water::SurfaceFunction surface = [this, t](const XMFLOAT3& p) -> std::optional<f32> {
        const auto level = m_water->SurfaceAt(p.x / kVoxel, p.y / kVoxel, p.z / kVoxel);
        if (!level) {
            return std::nullopt;
        }
        return *level * kVoxel + 0.018f * std::sin(p.x * 1.1f + p.z * 0.6f + t * 1.7f) + 0.012f * std::sin(p.z * 1.7f - t * 2.3f);
    };
    m_impulseScratch.clear();
    const water::BodyMotion motion{state.position, state.rotation, state.centerOfMass, state.linearVelocity, state.angularVelocity};
    water::ComputeBoatForces(m_boatHull, motion, piece.mass, m_boatControls, m_physics.FixedTimestep(), surface, m_impulseScratch);
    for (const water::PointImpulse& impulse : m_impulseScratch) {
        m_physics.AddImpulse(piece.body, impulse.impulse, impulse.point);
    }
}

void DebrisSystem::StartCollider(voxel::ChunkCoord coord, Collider& collider) {
    auto task = std::make_shared<ColliderTask>();
    task->version = m_world.Version(coord);
    task->wake = collider.built && collider.supportVersion != task->version;
    task->chunk = m_world.ShareChunk(coord);
    collider.supportVersion = task->version;
    const voxel::VoxelCoord o = voxel::ChunkOrigin(coord);
    const XMFLOAT3 origin{o.x * kVoxel, o.y * kVoxel, o.z * kVoxel};
    // Air and solid ground, which is most of it: no need to wait for a worker.
    if (!task->chunk || task->chunk->IsUniform()) {
        if (task->chunk) {
            constexpr f32 kHalf = voxel::kChunkWorldSize * 0.5f;
            const physics::BoxDesc box{{kHalf, kHalf, kHalf}, {kHalf, kHalf, kHalf}, 1000.0f};
            task->body = m_physics.PrepareStatic({&box, 1}, origin);
            task->boxes = 1;
        }
        PutCollider(coord, collider, *task);
        return;
    }
    task->job = m_jobs.Submit(
        [task, origin, physics = &m_physics] {
            std::vector<voxel::MaterialId> materials(static_cast<size_t>(voxel::kChunkVolume));
            task->chunk->DecodeMaterials(materials);
            task->chunk.reset();
            constexpr std::array<i32, 3> kDims{voxel::kChunkEdge, voxel::kChunkEdge, voxel::kChunkEdge};
            auto boxes = voxel::DecomposeIntoBoxes(materials, kDims, false);
            if (boxes.size() > kMaxColliderBoxes) { // rubble and broken walls
                boxes = voxel::CoverWithBoxes(materials, kDims, kMaxColliderBoxes, 0.0f);
            }
            std::vector<physics::BoxDesc> shape;
            shape.reserve(boxes.size());
            for (const voxel::VoxelBox& b : boxes) {
                shape.push_back({{(b.min[0] + b.max[0]) * 0.5f * kVoxel, (b.min[1] + b.max[1]) * 0.5f * kVoxel,
                                  (b.min[2] + b.max[2]) * 0.5f * kVoxel},
                                 {(b.max[0] - b.min[0]) * 0.5f * kVoxel, (b.max[1] - b.min[1]) * 0.5f * kVoxel,
                                  (b.max[2] - b.min[2]) * 0.5f * kVoxel},
                                 1000.0f});
            }
            task->boxes = static_cast<u32>(shape.size());
            task->body = physics->PrepareStatic(shape, origin);
        },
        {}, jobs::JobPriority::High);
    collider.task = std::move(task);
    m_colliderTasks.push_back(coord);
}

void DebrisSystem::PutCollider(voxel::ChunkCoord coord, Collider& collider, ColliderTask& made) {
    m_physics.RemoveBody(collider.body);
    collider.body = m_physics.AddStatic(std::move(made.body));
    collider.version = made.version;
    collider.builtStep = m_stepCount;
    collider.built = true;
    ++m_collidersMade;
    m_colliderBoxes += made.boxes;
    m_mostColliderBoxes = std::max(m_mostColliderBoxes, made.boxes);
    if (made.wake) { // the ground changed: wake anything resting on or near it
        const voxel::VoxelCoord o = voxel::ChunkOrigin(coord);
        DisturbInBox({o.x * kVoxel, o.y * kVoxel, o.z * kVoxel},
                     {o.x * kVoxel + voxel::kChunkWorldSize, o.y * kVoxel + voxel::kChunkWorldSize, o.z * kVoxel + voxel::kChunkWorldSize});
        m_physics.ActivateBodiesInBox({o.x * kVoxel - 0.1f, o.y * kVoxel - 0.1f, o.z * kVoxel - 0.1f},
                                      {o.x * kVoxel + voxel::kChunkWorldSize + 0.1f, o.y * kVoxel + voxel::kChunkWorldSize + 0.1f,
                                       o.z * kVoxel + voxel::kChunkWorldSize + 0.1f});
    }
}

void DebrisSystem::CollectColliders() {
    const Stopwatch clock;
    for (const bool first : {true, false}) { // those a piece may be waiting for go first
        std::erase_if(m_colliderTasks, [&](const voxel::ChunkCoord& coord) {
            Collider& collider = m_colliders.at(coord);
            if (collider.built == first || !collider.task->job.IsComplete() || clock.Elapsed() > m_share * kColliderSwapSeconds) {
                return false;
            }
            const std::shared_ptr<ColliderTask> task = std::move(collider.task);
            collider.task.reset();
            PutCollider(coord, collider, *task);
            return true;
        });
    }
}

DebrisSystem::ColliderRange DebrisSystem::RangeOf(const Piece& piece) const {
    if (piece.car && m_carGhost && XMVectorGetX(XMVector3Length(XMLoadFloat3(&piece.lastVelocity))) > kCarNoColliderSpeed) {
        return {.min = {1, 1, 1}, .max = {0, 0, 0}}; // it touches the voxels themselves
    }
    // Its box in the world, turned as it is.
    const XMMATRIX rotation = XMMatrixRotationQuaternion(XMLoadFloat4(&piece.currentRotation));
    const XMVECTOR local = XMLoadFloat3(&piece.localCenter); // also half its size
    const XMVECTOR center = XMVectorAdd(XMLoadFloat3(&piece.currentPosition), XMVector3TransformNormal(local, rotation));
    const XMVECTOR half = XMVectorAdd(XMVectorAdd(XMVectorAbs(XMVectorScale(rotation.r[0], piece.localCenter.x)),
                                                  XMVectorAbs(XMVectorScale(rotation.r[1], piece.localCenter.y))),
                                      XMVectorAbs(XMVectorScale(rotation.r[2], piece.localCenter.z)));
    const XMVECTOR velocity = XMLoadFloat3(&piece.lastVelocity);
    const f32 spin = XMVectorGetX(XMVector3Length(XMLoadFloat3(&piece.lastAngularVelocity))) * piece.boundingRadius;
    const auto range = [&](f32 margin, f32 seconds, f32 farthest, voxel::ChunkCoord& lo, voxel::ChunkCoord& hi) {
        const XMVECTOR grown = XMVectorAdd(half, XMVectorReplicate(margin + std::min(spin * seconds, farthest)));
        const XMVECTOR way = XMVectorClamp(XMVectorScale(velocity, seconds), XMVectorReplicate(-farthest), XMVectorReplicate(farthest));
        XMFLOAT3 a, b;
        XMStoreFloat3(&a, XMVectorAdd(XMVectorSubtract(center, grown), XMVectorMin(way, XMVectorZero())));
        XMStoreFloat3(&b, XMVectorAdd(XMVectorAdd(center, grown), XMVectorMax(way, XMVectorZero())));
        const auto chunk = [](f32 meters) { return static_cast<i32>(std::floor(meters / voxel::kChunkWorldSize)); };
        lo = {chunk(a.x), chunk(a.y), chunk(a.z)};
        hi = {chunk(b.x), chunk(b.y), chunk(b.z)};
    };
    ColliderRange r;
    range(0.05f, 2.0f * m_physics.FixedTimestep(), 3.0f, r.touchedMin, r.touchedMax);
    if (piece.active) {
        range(0.2f, 0.3f, 1.5f * voxel::kChunkWorldSize, r.min, r.max);
        r.min = {std::min(r.min.x, r.touchedMin.x), std::min(r.min.y, r.touchedMin.y), std::min(r.min.z, r.touchedMin.z)};
        r.max = {std::max(r.max.x, r.touchedMax.x), std::max(r.max.y, r.touchedMax.y), std::max(r.max.z, r.touchedMax.z)};
    } else {
        r.min = r.touchedMin;
        r.max = r.touchedMax;
    }
    return r;
}

void DebrisSystem::UpdateColliders(bool firstOfFrame) {
    CollectColliders();
    // Further steps of a slow frame: nothing got far since the first one, and what is new waits.
    if (!firstOfFrame && m_colliderNextId == m_nextRenderId) {
        return;
    }
    m_colliderNextId = m_nextRenderId;
    m_colliderRangesNow.clear();
    for (const Piece& piece : m_pieces) {
        m_colliderRangesNow.push_back(RangeOf(piece));
    }
    // Nothing moved to other chunks and the world is the same: the colliders are still right. Look
    // again now and then all the same, to mark them as needed.
    if (m_collidersSettled && m_colliderRevision == m_world.Revision() && m_stepCount - m_colliderStep < kColliderKeepSteps / 2 &&
        m_colliderRangesNow == m_colliderRanges) {
        return;
    }
    std::swap(m_colliderRanges, m_colliderRangesNow);
    m_colliderRevision = m_world.Revision();
    m_colliderStep = m_stepCount;

    ++m_colliderPass;
    bool settled = true;
    bool massWaits = false;
    for (size_t i = 0; i < m_colliderRanges.size(); ++i) {
        const ColliderRange& range = m_colliderRanges[i];
        if (m_pieces[i].rests && (m_stepCount + i) % 8 != 0) {
            settled = false; // not looked at, but it is in no hurry
            continue;
        }
        bool ready = true;
        bool fresh = true;
        for (i32 cy = range.min.y; cy <= range.max.y; ++cy) {
            for (i32 cz = range.min.z; cz <= range.max.z; ++cz) {
                for (i32 cx = range.min.x; cx <= range.max.x; ++cx) {
                    const voxel::ChunkCoord c{cx, cy, cz};
                    Collider& collider = m_colliders[c];
                    if (collider.lastPass != m_colliderPass) { // pieces lie close together: look at each chunk once
                        collider.lastPass = m_colliderPass;
                        collider.lastNeededStep = m_stepCount;
                        const u64 now = m_world.Version(c);
                        collider.now = now;
                        if (!collider.task && (!collider.built || collider.version != now)) {
                            const bool urgent = !collider.built || collider.supportVersion != now;
                            if (urgent || m_stepCount - collider.builtStep >= kColliderRubbleSteps) {
                                StartCollider(c, collider);
                            }
                        }
                        settled = settled && !collider.task && collider.built && collider.version == now;
                    }
                    const bool touched = cx >= range.touchedMin.x && cx <= range.touchedMax.x && cy >= range.touchedMin.y &&
                                         cy <= range.touchedMax.y && cz >= range.touchedMin.z && cz <= range.touchedMax.z;
                    ready = ready && (collider.built || !touched);
                    fresh = fresh && (!touched || collider.version == collider.now || collider.supportVersion == collider.now);
                }
            }
        }
        Piece& piece = m_pieces[i];
        if (piece.rests) {
            continue;
        }
        if (piece.car) { // never waits: what it touches without a collider it runs into by itself
            m_carReady = ready && range.min.x <= range.max.x;
            continue;
        }
        if (piece.waitsForMass) {
            // All of a mass starts to fall in the same step.
            const bool complete = piece.waitedSteps > 0;
            piece.waitedSteps += complete ? 1u : 0u;
            piece.waitsForMass = !complete || (!fresh && piece.waitedSteps < kMassGroundSteps);
            massWaits = massWaits || piece.waitsForMass;
            ready = false;
        }
        if (piece.held == ready) {
            piece.held = !ready;
            m_physics.SetHeld(piece.body, piece.held);
        }
        m_heldPieceSteps += piece.held ? 1u : 0u;
    }
    m_collidersSettled = settled && !massWaits && m_colliderTasks.empty();
    std::erase_if(m_colliders, [&](auto& entry) {
        if (entry.second.task || m_stepCount - entry.second.lastNeededStep <= kColliderKeepSteps) {
            return false;
        }
        m_physics.RemoveBody(entry.second.body);
        return true;
    });
}

void DebrisSystem::ApplyBuoyancy() {
    u32 inWater = 0;
    if (m_water == nullptr) {
        m_stats.piecesInWater = 0;
        return;
    }
    const water::SubmergedFunction submerged = [this](const XMFLOAT3& p) {
        return m_water->SubmergedFraction(p.x / kVoxel, p.y / kVoxel, p.z / kVoxel);
    };
    const water::FlowFunction flow = [this](const XMFLOAT3& p) {
        const auto speed = m_water->Flow(p.x / kVoxel, p.y / kVoxel, p.z / kVoxel);
        return XMFLOAT3{speed[0] * kVoxel, 0.0f, speed[1] * kVoxel};
    };
    const f32 dt = m_physics.FixedTimestep();
    for (Piece& piece : m_pieces) {
        if (piece.held && !piece.rests) {
            continue;
        }
        if (piece.rests && (m_stepCount + piece.renderId) % 16 != 0) {
            continue; // water may rise around it: looked at now and then
        }
        const physics::BodyState state = m_physics.GetState(piece.body);
        if (piece.boat) {
            ApplyBoatForces(piece, state);
            continue;
        }
        m_impulseScratch.clear();
        const water::BodyMotion motion{state.position, state.rotation, state.centerOfMass, state.linearVelocity,
                                       state.angularVelocity};
        const f32 fraction = water::ComputeBuoyancy(piece.buoyancySamples, piece.volumePerSample, motion, dt, submerged,
                                                    m_impulseScratch, flow);
        inWater += fraction > 0.0f ? 1u : 0u;
        piece.inWater = fraction > 0.0f;
        if (piece.car) {
            m_car->submerged = fraction;
        }
        if (piece.rests) {
            if (!piece.inWater) {
                continue;
            }
            Disturb(piece);
        }
        if (!state.active) {
            if (piece.sleepSubmerged < 0.0f) {
                piece.sleepSubmerged = fraction; // fell asleep at this depth
            }
            if (std::abs(fraction - piece.sleepSubmerged) < kWakeSubmergedChange) {
                continue; // at rest in (or out of) the water: leave it asleep
            }
        }
        piece.sleepSubmerged = -1.0f;
        for (const water::PointImpulse& impulse : m_impulseScratch) {
            m_physics.AddImpulse(piece.body, impulse.impulse, impulse.point); // wakes the body
        }
        if (fraction > 0.5f) {
            piece.ignoreNextImpact = true; // water breaks the fall
        }
    }
    m_stats.piecesInWater = inWater;
}

// The piece to give up when there are too many: the lightest one at rest, else the lightest.
size_t DebrisSystem::LeastImportantPiece() const {
    size_t best = 0;
    for (size_t i = 1; i < m_pieces.size(); ++i) {
        const Piece& a = m_pieces[i];
        const Piece& b = m_pieces[best];
        if (b.Vehicle() || (!a.Vehicle() && (a.active != b.active ? !a.active : a.mass < b.mass))) {
            best = i;
        }
    }
    return best;
}

// Hits on the voxel world: the energy each piece lost against it, shared over the places it touched.
void DebrisSystem::CollectWorldImpacts() {
    std::unordered_map<physics::BodyId, f32> total;
    for (const physics::ContactImpact& c : m_physics.Impacts()) {
        if (c.bIsStatic) {
            total[c.a] += c.impulse;
        }
    }
    if (total.empty()) {
        return;
    }
    std::vector<WorldImpact> found;
    for (Piece& piece : m_pieces) {
        const auto it = total.find(piece.body);
        if (it == total.end() || piece.car || piece.ignoreNextImpact || m_stepCount < piece.nextWorldImpactStep ||
            m_stepCount - piece.spawnStep <= kFractureCooldownSteps) {
            continue;
        }
        const f32 energy = it->second * it->second / (2.0f * piece.mass);
        if (energy < kMinImpactEnergy) {
            continue;
        }
        piece.nextWorldImpactStep = m_stepCount + kWorldImpactCooldownSteps;
        for (const physics::ContactImpact& c : m_physics.Impacts()) {
            const f32 share = energy * c.impulse / it->second;
            if (c.bIsStatic && c.a == piece.body && share >= kMinImpactEnergy) {
                found.push_back({{c.point.x / static_cast<f64>(kVoxel), c.point.y / static_cast<f64>(kVoxel),
                                  c.point.z / static_cast<f64>(kVoxel)},
                                 share});
            }
        }
    }
    std::sort(found.begin(), found.end(), [](const WorldImpact& a, const WorldImpact& b) { return a.energy > b.energy; });
    found.resize(std::min(found.size(), kMaxWorldImpactsPerStep));
    m_stats.worldImpacts += found.size();
    m_worldImpacts.insert(m_worldImpacts.end(), found.begin(), found.end());
}

void DebrisSystem::FinishStepNow() {
    if (m_stepping) {
        while (!m_physics.FinishStep(100.0)) {
        }
        m_stepping = false;
        AfterStep();
    }
}

void DebrisSystem::LogProfile() const {
    static constexpr std::array<const char*, static_cast<size_t>(Part::Count)> kNames{
        "capture", "apply", "fractures", "hits", "colliders", "buoyancy", "begin step", "wait", "after step", "render"};
    std::string text;
    for (size_t i = 0; i < kNames.size(); ++i) {
        const PartTime& t = m_profile[i];
        if (t.calls > 0) {
            text += std::format("{}{} {:.3f} (max {:.2f})", text.empty() ? "" : ", ", kNames[i], t.total / static_cast<f64>(t.calls), t.max);
        }
    }
    NOVA_LOG_INFO("Debris profile, main thread ms per call: {}", text);
    const auto delays = [](std::vector<f32> sorted) {
        std::sort(sorted.begin(), sorted.end());
        return sorted.empty() ? std::string("none")
                              : std::format("p50 {:.2f}, p95 {:.2f}, max {:.2f} ({} times)", sorted[sorted.size() / 2],
                                            sorted[sorted.size() * 95 / 100], sorted.back(), sorted.size());
    };
    NOVA_LOG_INFO("Seconds from damage until what is cut loose falls: {}; until what is too heavy falls: {}; {} structure checks, {} "
                  "repeated; steps held up by the one before {}; pieces waited {} steps for {} colliders of {:.0f} boxes (at most {})",
                  delays(m_cutLooseDelays), delays(m_fallDelays), m_stats.structureChecks, m_stats.staleResults, m_heldByStep,
                  m_heldPieceSteps, m_collidersMade, static_cast<f64>(m_colliderBoxes) / static_cast<f64>(std::max<u64>(m_collidersMade, 1)),
                  m_mostColliderBoxes);
}

bool DebrisSystem::FixedStep(f64 maxWaitMs, bool firstOfFrame) {
    m_share = firstOfFrame ? 1.0 : 0.25; // a slow frame with several steps must not get slower by them
    if (m_stepping) {
        {
            Timed timed(*this, Part::Wait);
            if (!m_physics.FinishStep(maxWaitMs)) {
                ++m_heldByStep;
                return false;
            }
        }
        m_stepping = false;
        Timed timed(*this, Part::After);
        AfterStep();
    }
    if (m_clear) {
        m_clear = false;
        for (size_t i = m_pieces.size(); i-- > 0;) {
            if (!m_pieces[i].Vehicle()) {
                RemovePiece(i); // fractures in progress notice that their piece is gone
            }
        }
        m_worldImpacts.clear();
    }
    PollStructureChecks();
    {
        Timed timed(*this, Part::Fractures);
        PollFractures();
    }
    std::optional<Timed> hits(std::in_place, *this, Part::Hits);
    for (const destruction::DestructionEvent& blast : m_pendingBlasts) {
        PushExistingPieces(blast);
    }
    m_pendingBlasts.clear();
    for (const destruction::DestructionEvent& event : m_pendingHits) {
        HitPieces(event);
    }
    m_pendingHits.clear();
    for (Piece& piece : m_pieces) {
        if (!piece.hits.empty() && !piece.fracturing) {
            StartDamage(piece);
        }
    }
    PollCar();
    hits.reset();
    {
        Timed timed(*this, Part::Colliders);
        UpdateColliders(firstOfFrame);
    }
    {
        Timed timed(*this, Part::Buoyancy);
        ApplyBuoyancy();
    }
    Timed begin(*this, Part::Begin);
    for (const auto& [object, push] : m_pushes) {
        for (Piece& piece : m_pieces) {
            if (piece.renderId == object) {
                Disturb(piece);
                m_physics.AddImpulse(piece.body, push.impulse, push.point);
                piece.ignoreNextImpact = true;
            }
        }
    }
    m_pushes.clear();
    StepCar();
    m_physics.BeginStep();
    m_stepping = true;
    return true;
}

void DebrisSystem::AfterStep() {
    ++m_stepCount;
    FinishCarStep();
    CollectWorldImpacts();
    if (!m_physics.Impacts().empty()) {
        std::unordered_set<physics::BodyId> hit;
        for (const physics::ContactImpact& c : m_physics.Impacts()) {
            hit.insert(c.a);
            hit.insert(c.b);
        }
        for (Piece& piece : m_pieces) {
            if (piece.rests && hit.contains(piece.body)) {
                Disturb(piece);
            }
        }
    }

    u32 active = 0;
    u32 colliderBodies = 0;
    struct Impact {
        RenderObjectId piece;
        f32 speed;
    };
    std::vector<Impact> impacts;
    for (size_t i = 0; i < m_pieces.size();) {
        Piece& piece = m_pieces[i];
        const physics::BodyState state = m_physics.GetState(piece.body);
        if (!state.valid) {
            // Take it out before the next step, or its contacts spread the bad values.
            NOVA_LOG_WARN("Debris piece {} ({:.1f} kg) was lost by the simulation and removed", piece.renderId, piece.mass);
            RemovePiece(i);
            continue;
        }
        // Impact: the velocity changed abruptly within this one step (gravity adds only 0.16 m/s).
        // A toppling piece hits the ground with its far end, so a sudden stop of its rotation
        // counts too (speed change at half its radius).
        const f32 deltaLinear = XMVectorGetX(
            XMVector3Length(XMVectorSubtract(XMLoadFloat3(&state.linearVelocity), XMLoadFloat3(&piece.lastVelocity))));
        const f32 deltaAngular = XMVectorGetX(XMVector3Length(
            XMVectorSubtract(XMLoadFloat3(&state.angularVelocity), XMLoadFloat3(&piece.lastAngularVelocity))));
        const f32 deltaV = deltaLinear + 0.5f * deltaAngular * piece.boundingRadius;
        if (!piece.ignoreNextImpact && !piece.fracturing && m_stepCount - piece.spawnStep > kFractureCooldownSteps &&
            piece.generation < kMaxFractureGenerations && piece.voxels && piece.voxels->voxelCount >= kMinFractureVoxels &&
            deltaV >= piece.breakSpeed) {
            impacts.push_back({piece.renderId, deltaV});
        }
        if (piece.groupSteps > 0 && !piece.held) {
            // Until it is stopped by something that is not part of the mass, or long enough.
            const bool stopped = piece.groupSteps < kMassGroupSteps && state.linearVelocity.y - piece.lastVelocity.y > kMassStopSpeed;
            piece.groupSteps = stopped ? 0 : piece.groupSteps - 1;
            if (piece.groupSteps == 0) {
                m_physics.LeaveGroup(piece.body);
            }
        }
        piece.lastVelocity = state.linearVelocity;
        piece.lastAngularVelocity = state.angularVelocity;
        piece.ignoreNextImpact = false;

        if (state.active) {
            const f32 pointSpeed =
                XMVectorGetX(XMVector3Length(XMLoadFloat3(&state.linearVelocity))) +
                XMVectorGetX(XMVector3Length(XMLoadFloat3(&state.angularVelocity))) * piece.boundingRadius;
            piece.quietSteps = pointSpeed < kQuietSpeed ? piece.quietSteps + 1 : 0;
            piece.slowSteps = pointSpeed < kCreepSpeed ? piece.slowSteps + 1 : (pointSpeed > 2.0f * kCreepSpeed ? 0 : piece.slowSteps);
            const bool calm = piece.slowSteps >= kCreepSteps && !piece.inWater && !piece.Vehicle();
            if (calm != piece.calm && !piece.held) {
                piece.calm = calm;
                m_physics.SetCalm(piece.body, calm);
            }
            if (piece.quietSteps >= kQuietStepsToSleep && !piece.Vehicle()) {
                m_physics.PutToSleep(piece.body);
                piece.quietSteps = 0;
            }
        } else {
            piece.quietSteps = 0;
        }
        piece.previousPosition = piece.currentPosition;
        piece.previousRotation = piece.currentRotation;
        piece.currentPosition = state.position;
        piece.currentRotation = state.rotation;
        if (piece.active && !state.active) {
            NOVA_LOG_DEBUG("Debris piece {} came to rest at ({:.3f}, {:.3f}, {:.3f}) rotation ({:.3f}, {:.3f}, {:.3f}, {:.3f}) "
                           "after {} steps",
                           piece.renderId, state.position.x, state.position.y, state.position.z, state.rotation.x,
                           state.rotation.y, state.rotation.z, state.rotation.w, m_stepCount - piece.spawnStep);
        }
        piece.active = state.active && !piece.rests;
        UpdateRest(piece);
        if (state.position.y < kKillPlaneY) {
            RemovePiece(i);
            continue;
        }
        active += piece.active ? 1u : 0u;
        ++i;
    }
    // Hardest hits first, a few per step.
    std::sort(impacts.begin(), impacts.end(), [](const Impact& a, const Impact& b) { return a.speed > b.speed; });
    for (const Impact& impact : impacts) {
        if (m_fractures.size() >= kMaxFracturesInFlight) {
            break;
        }
        const auto it = std::find_if(m_pieces.begin(), m_pieces.end(),
                                     [&](const Piece& p) { return p.renderId == impact.piece; });
        if (it == m_pieces.end()) {
            continue;
        }
        // Where it was hit hardest.
        const physics::ContactImpact* hardest = nullptr;
        for (const physics::ContactImpact& c : m_physics.Impacts()) {
            if ((c.a == it->body || c.b == it->body) && (!hardest || c.impulse > hardest->impulse)) {
                hardest = &c;
            }
        }
        StartFracture(*it, impact.speed, hardest ? std::optional(hardest->point) : std::nullopt);
    }

    for (const auto& [coord, collider] : m_colliders) {
        colliderBodies += collider.body != physics::kInvalidBody ? 1u : 0u;
    }
    m_stats.pieces = static_cast<u32>(m_pieces.size());
    m_stats.activePieces = active;
    m_stats.colliders = colliderBodies;
}

void DebrisSystem::UpdateRender(f32 alpha) {
    Timed timed(*this, Part::Render);
    alpha = std::clamp(alpha, 0.0f, 1.0f);
    m_renderAlpha = alpha;
    for (const Piece& piece : m_pieces) {
        XMFLOAT3 position;
        XMStoreFloat3(&position, XMVectorLerp(XMLoadFloat3(&piece.previousPosition), XMLoadFloat3(&piece.currentPosition),
                                              alpha));
        XMFLOAT4 rotation;
        XMStoreFloat4(&rotation, XMQuaternionNormalize(XMQuaternionSlerp(XMLoadFloat4(&piece.previousRotation),
                                                                          XMLoadFloat4(&piece.currentRotation), alpha)));
        m_renderer.SetObjectTransform(piece.renderId,
                                      ObjectTransform{{position.x, position.y, position.z}, rotation, piece.colorOrigin});
        if (piece.car) {
            ShowWheels(position, rotation);
        }
    }
}

void DebrisSystem::Clear() {
    m_clear = true;
    m_cutLoose.Clear();
    m_loads.Clear();
    m_masses.Clear();
    m_lookEvents.clear();
    if (m_massStage != MassStage::None) { // meshes of blocks that did not come out yet
        for (RenderObjectId id = m_massFrom; id <= m_massTo; ++id) {
            if (std::none_of(m_pieces.begin(), m_pieces.end(), [&](const Piece& p) { return p.renderId == id; })) {
                m_renderer.RemoveObject(id);
            }
        }
        m_massStage = MassStage::None;
    }
    for (const auto& rebuild : m_rebuilds) {
        rebuild->dropped = true;
    }
    m_damagedAt.clear();
    m_pendingBlasts.clear();
    m_pendingHits.clear();
    m_worldImpacts.clear();
}

std::shared_ptr<voxel::DetachedCluster> DebrisSystem::FractureTask::Crumbs() {
    if (!crumbs) {
        crumbs = std::make_shared<voxel::DetachedCluster>();
        crumbs->size = voxels->size;
        crumbs->materials.assign(voxels->materials.size(), voxel::kAirMaterial);
    }
    return crumbs;
}

void DebrisSystem::FractureTask::AddCrumbs(const voxel::DetachedCluster& part) {
    const auto all = Crumbs();
    for (i32 y = 0; y < part.size[1]; ++y) {
        for (i32 z = 0; z < part.size[2]; ++z) {
            for (i32 x = 0; x < part.size[0]; ++x) {
                if (const voxel::MaterialId m = part.materials[part.Index(x, y, z)]; m != voxel::kAirMaterial) {
                    all->materials[all->Index(part.min.x + x, part.min.y + y, part.min.z + z)] = m;
                    ++all->voxelCount;
                }
            }
        }
    }
}

void DebrisSystem::Crumble(const Piece& piece, std::shared_ptr<const voxel::DetachedCluster> voxels) {
    const f32 perMeter = 1.0f / kVoxel;
    m_rubble.push_back({.voxels = std::move(voxels),
                        .origin = {piece.currentPosition.x * perMeter, piece.currentPosition.y * perMeter, piece.currentPosition.z * perMeter},
                        .rotation = piece.currentRotation,
                        .velocity = {piece.lastVelocity.x * perMeter, piece.lastVelocity.y * perMeter, piece.lastVelocity.z * perMeter},
                        .colorOrigin = piece.colorOrigin});
}

void DebrisSystem::AppendObstacles(std::vector<destruction::RubbleSimulation::Obstacle>& out) const {
    const f32 perMeter = 1.0f / kVoxel;
    for (const Piece& piece : m_pieces) {
        out.push_back({.grid = piece.voxels,
                       .size = piece.voxels->size,
                       .position = {piece.currentPosition.x * perMeter, piece.currentPosition.y * perMeter, piece.currentPosition.z * perMeter},
                       .rotation = piece.currentRotation,
                       .velocity = {piece.lastVelocity.x * perMeter, piece.lastVelocity.y * perMeter, piece.lastVelocity.z * perMeter}});
    }
}

void DebrisSystem::NoteFilled(std::span<const std::pair<voxel::ChunkCoord, u64>> chunks) {
    if (!chunks.empty()) {
        m_masses.NoteFilled();
    }
    for (const auto& [coord, before] : chunks) {
        const auto it = m_colliders.find(coord);
        if (it != m_colliders.end() && it->second.supportVersion == before) {
            it->second.supportVersion = m_world.Version(coord);
        }
    }
    for (const auto& [coord, before] : chunks) {
        m_cutLoose.NoteRubble(coord);
        m_loads.NoteRubble(coord);
    }
}

void DebrisSystem::RemovePiece(size_t index) {
    if (m_pieces[index].car) {
        DropCar();
    }
    DisturbInBox(m_pieces[index].anchorMin, m_pieces[index].anchorMax);
    m_physics.RemoveBody(m_pieces[index].body);
    m_renderer.RemoveObject(m_pieces[index].renderId);
    m_pieces.erase(m_pieces.begin() + static_cast<std::ptrdiff_t>(index));
}

} // namespace nova

namespace nova {

std::vector<DebrisPieceInfo> DebrisSystem::DescribePieces() const {
    std::vector<DebrisPieceInfo> out;
    out.reserve(m_pieces.size());
    for (const Piece& piece : m_pieces) {
        DebrisPieceInfo info;
        info.id = static_cast<u32>(piece.renderId);
        info.voxels = piece.voxels ? piece.voxels->voxelCount : 0;
        info.massKg = piece.mass;
        info.moving = piece.active;
        info.generation = piece.generation;
        XMStoreFloat3(&info.center, XMVectorAdd(XMLoadFloat3(&piece.currentPosition),
                                                XMVector3Rotate(XMLoadFloat3(&piece.localCenter),
                                                                XMLoadFloat4(&piece.currentRotation))));
        info.radius = piece.boundingRadius;
        out.push_back(info);
    }
    return out;
}

void DebrisSystem::LogMovingPieces() {
    FinishStepNow();
    for (const Piece& piece : m_pieces) {
        const physics::BodyState state = m_physics.GetState(piece.body);
        if (!state.active) {
            continue;
        }
        const f32 speed = XMVectorGetX(XMVector3Length(XMLoadFloat3(&state.linearVelocity)));
        const f32 spin = XMVectorGetX(XMVector3Length(XMLoadFloat3(&state.angularVelocity)));
        NOVA_LOG_INFO("Still moving: piece {} ({} voxels, generation {}) at ({:.2f}, {:.2f}, {:.2f}), {:.3f} m/s, "
                      "{:.3f} rad/s",
                      piece.renderId, piece.voxels ? piece.voxels->voxelCount : 0, piece.generation, state.position.x,
                      state.position.y, state.position.z, speed, spin);
    }
}

} // namespace nova
