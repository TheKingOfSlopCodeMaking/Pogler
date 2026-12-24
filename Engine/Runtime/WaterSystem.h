#pragma once

#include <array>
#include <deque>
#include <memory>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "Core/Types.h"
#include "Jobs/JobSystem.h"
#include "Voxel/Coordinates.h"
#include "Water/WaterMesher.h"
#include "Water/WaterSimulation.h"
#include "Water/WaterView.h"

namespace nova {

class Renderer;
class WorldSystem;

namespace voxel {
class VoxelWorld;
}

struct WaterSystemStats {
    u64 totalWater = 0;     // sum of levels (kFull = one voxel), updated about twice a second
    u32 activeCells = 0;    // wet columns that move, plus droplets in the air
    u32 waterChunks = 0;    // tiles (32 x 32 columns) in memory
    f64 lastStepMs = 0.0;   // worker thread: simulation
    f64 lastMeshMs = 0.0;   // worker thread: meshing
    f64 lastMainMs = 0.0;   // main thread: preparing, publishing, uploading meshes
};

// Runs the water (see WaterSimulation) next to the world and keeps its meshes on the GPU.
//
// The simulation and the meshing run as one job at a time on a worker thread; the frame rate does
// not depend on how much water moves. In between the main
// thread owns the simulation:
//   1. collect the finished job: publish the changed water (View(), for buoyancy), queue meshes;
//   2. hand over fills and pours, and let the simulation copy the chunks that changed (PrepareStep):
//      blasts, cuts, building, debris breaking away;
//   3. start the next job if any water moves.
// If a job takes longer than the time it simulates, all of the water flows more slowly.
class WaterSystem {
public:
    struct Box {
        voxel::VoxelCoord min;
        voxel::VoxelCoord max; // exclusive
    };

    WaterSystem(const voxel::VoxelWorld& world, WorldSystem& worldSystem, Renderer& renderer, jobs::JobSystem& jobs);
    ~WaterSystem(); // waits for the job in flight

    WaterSystem(const WaterSystem&) = delete;
    WaterSystem& operator=(const WaterSystem&) = delete;

    // Filled to the brim once loaded (call before the first Update).
    void SetInitialFill(const Box& box) { m_initialFill = box; }

    // The river of a scene (see water::RiverBox); call it before the first update.
    void SetRiver(const water::RiverBox& river) {
        m_simulation.SetRiver(river);
        m_view.SetRiver(river);
    }
    // Voxels changed in this box: the river may flow in there.
    void NoteWorldChange(voxel::VoxelCoord min, voxel::VoxelCoord maxExclusive) { m_worldChanges.push_back({min, maxExclusive}); }

    void Update(f64 deltaSeconds);

    // Keeps a jet of water pouring for another `seconds` (voxel-space center and radius); call it
    // every frame with the frame time.
    void Pour(const std::array<f64, 3>& center, f64 radius, f64 seconds);

    [[nodiscard]] const WaterSystemStats& Stats() const { return m_stats; }
    // True exactly once, on the first call after the initial fill happened.
    [[nodiscard]] bool TakeInitialFillCompleted() {
        const bool done = m_initialFillCompleted;
        m_initialFillCompleted = false;
        return done;
    }
    [[nodiscard]] bool IsSettled() const {
        return !m_task && !m_initialFill && m_pours.empty() && m_uploads.empty() && m_stats.activeCells == 0;
    }
    // The water after the last finished step.
    [[nodiscard]] const water::WaterView& View() const { return m_view; }
    // Logs how much time the water took since the start (profiling).
    void LogProfile() const;

private:
    struct PourCommand {
        std::array<f64, 3> center{};
        f64 radius = 0.0;
        f64 seconds = 0.0;
    };
    // Input and output of one job. The job also uses m_simulation, m_meshQueue and m_meshQueued,
    // which the main thread leaves alone while m_task is set.
    struct Task {
        u32 steps = 0;
        std::vector<Box> fills;
        std::vector<PourCommand> pours;
        bool countWater = false;

        std::vector<water::WaterStepStats> stepStats;
        std::vector<std::pair<voxel::ChunkCoord, water::WaterView::TilePtr>> changed; // by chunk column
        std::vector<std::pair<voxel::ChunkCoord, water::WaterMeshData>> meshes;
        std::optional<u64> totalWater;
        f64 meshMs = 0.0;
        f64 totalMs = 0.0;
    };

    void Collect();
    void StartTask();
    void RunTask(Task& task); // worker thread
    bool TakeInitialFill(Task& task);
    void UploadMeshes(f64 budgetSeconds);

    const voxel::VoxelWorld& m_world;
    WorldSystem& m_worldSystem;
    Renderer& m_renderer;
    jobs::JobSystem& m_jobs;
    water::WaterSimulation m_simulation;
    water::WaterView m_view;
    std::shared_ptr<Task> m_task; // in flight
    jobs::JobHandle m_taskJob;

    std::optional<Box> m_initialFill;
    bool m_initialFillCompleted = false;
    std::vector<PourCommand> m_pours;
    std::vector<Box> m_worldChanges; // since the last job
    f64 m_accumulator = 0.0;
    f64 m_sinceCount = 1.0;

    // Chunks whose water mesh is out of date, oldest first, so no chunk waits forever.
    std::deque<voxel::ChunkCoord> m_meshQueue;
    std::unordered_set<voxel::ChunkCoord, voxel::ChunkCoordHash> m_meshQueued;

    // Finished meshes waiting for upload, oldest first (a newer mesh replaces the waiting one).
    std::deque<voxel::ChunkCoord> m_uploadOrder;
    std::unordered_map<voxel::ChunkCoord, water::WaterMeshData, voxel::ChunkCoordHash> m_uploads;
    std::unordered_set<voxel::ChunkCoord, voxel::ChunkCoordHash> m_meshed; // chunks with a mesh on the GPU

    WaterSystemStats m_stats;
    struct Profile {
        u64 jobs = 0;
        u64 steps = 0;
        u64 columns = 0;
        u32 maxDroplets = 0;
        u64 tiles = 0;
        u64 substeps = 0;
        f64 stepMs = 0.0;
        f64 inputMs = 0.0;
        f64 flowMs = 0.0;
        f64 parcelMs = 0.0;
        f64 meshMs = 0.0;
        f64 jobMs = 0.0;
        f64 maxJobMs = 0.0;
        u64 busyFrames = 0;
        f64 mainMs = 0.0;
        f64 maxMainMs = 0.0;
    } m_profile;
};

} // namespace nova
