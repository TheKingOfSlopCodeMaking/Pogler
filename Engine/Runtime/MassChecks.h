#pragma once

#include <memory>
#include <optional>
#include <unordered_set>
#include <vector>

#include "Core/Time.h"
#include "Jobs/JobSystem.h"
#include "Runtime/StructureChecks.h"
#include "Voxel/SupportGraph.h"

namespace nova {

// A large part of the world that nothing holds any more, cut into blocks a physics engine can handle.
struct FallingMass {
    voxel::SupportGraph::Reason reason = voxel::SupportGraph::Reason::Loose;
    u64 voxels = 0;
    f64 kilograms = 0.0;
    std::vector<std::vector<voxel::SupportGraph::PartRef>> plan;
    std::vector<LoosePart> blocks; // with LoosePart::taken
};

// Keeps the support graph of the whole loaded world up to date and looks for what falls after damage,
// however large it is or far it reaches: what the checks around the damage (StructureChecks) cannot
// know. One look at a time, on workers; the owner then takes the masses out of the world.
//
// Main thread only.
class MassChecks {
public:
    struct Setup {
        const voxel::MaterialRegistry* materials = nullptr;
        i32 groundY = 0;                                   // voxels: what reaches below stands
        std::function<bool(voxel::ChunkCoord)> isKnown;    // any thread; see SupportGraph::Settings
        bool mayStart = true; // nothing is being loaded
    };
    struct Look {
        std::vector<FallingMass> masses;
        std::vector<voxel::VoxelCoord> crumbs; // of all that are too small for a body, chunk by chunk
        size_t crumbCount = 0;
        voxel::SupportGraph::Report report;
        u32 changed = 0;  // chunks since the look before
        u32 leftOut = 0;  // masses nobody touched: made that way
        f64 updateMs = 0.0, planMs = 0.0, cutMs = 0.0; // the last one summed over the workers
        f64 seconds = 0.0;                             // from its start until it was ready
    };

    MassChecks(voxel::VoxelWorld& world, jobs::JobSystem& jobs) : m_world(world), m_jobs(jobs) {}
    ~MassChecks();
    MassChecks(const MassChecks&) = delete;
    MassChecks& operator=(const MassChecks&) = delete;

    // The world lost something: look again soon.
    void NoteLoss() { m_wanted = true; }
    // Rubble came to rest in the world. What it lies on may have gone in the same moment, so a look
    // follows, but not for every grain.
    void NoteFilled() { m_filled = true; }
    void NoteBuilt() { m_built = true; } // the look under way may be wrong
    void Clear();
    void RefreshMaterials() { m_refresh = true; }

    // Goes on with the work at hand. Returns a look that is ready, on every call until Finish().
    [[nodiscard]] Look* Update(const Setup& setup);
    void Finish();
    [[nodiscard]] bool IsIdle() const { return m_state == State::Idle && !m_wanted && !m_filled; }
    [[nodiscard]] u64 LooksStarted() const { return m_looksStarted; }
    [[nodiscard]] bool IsRunning() const { return m_state != State::Idle; }

private:
    enum class State : u8 { Idle, Feeding, Looking, Cutting, Ready };
    struct Task;
    void Start(const Setup& setup, bool look);

    voxel::VoxelWorld& m_world;
    jobs::JobSystem& m_jobs;
    std::shared_ptr<voxel::SupportGraph> m_graph; // used by jobs unless Idle or Ready
    std::shared_ptr<Task> m_task;
    std::vector<jobs::JobHandle> m_running;
    State m_state = State::Idle;
    Stopwatch m_sinceLook;
    f64 m_pause = 0.0; // until the next look
    std::unordered_set<voxel::ChunkCoord, voxel::ChunkCoordHash> m_strong; // see SupportGraph::Settings
    bool m_filled = false;
    bool m_wanted = true; // once after loading: takes in the world and says how it stands
    bool m_built = false;
    bool m_dropped = false;
    u64 m_looksStarted = 0;
    bool m_refresh = false;
};

} // namespace nova
