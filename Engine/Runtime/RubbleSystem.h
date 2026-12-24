#pragma once

#include <memory>
#include <optional>
#include <span>
#include <vector>

#include "Core/Types.h"
#include "Destruction/DestructionSystem.h"
#include "Destruction/Rubble.h"
#include "Jobs/JobSystem.h"
#include "Renderer/RubbleInstance.h"

namespace nova {

class DebrisSystem;
class Renderer;
class WorldSystem;

struct RubbleStats {
    u32 grains = 0; // shown: moving, waiting or just placed
    u32 moving = 0;
    u32 held = 0;
    u64 grainsMade = 0;
    u64 voxelsMade = 0;
    u64 voxelsPlaced = 0; // came to rest and became part of the world
    u64 voxelsLost = 0;
};

// Rubble in the game: turns what destruction knocks out into grains (destruction::RubbleSimulation),
// moves them in the background, writes those that came to rest into the voxel world and shows them.
//
// Every fixed step's worth of work is one job; the main thread only starts it with copies of the chunks
// that changed, and takes the results: the grains to draw and the cells to fill. When the job cannot
// keep up, the rubble falls slower instead of the frame waiting.
class RubbleSystem {
public:
    RubbleSystem(voxel::VoxelWorld& world, const WorldSystem& worldSystem, Renderer& renderer, DebrisSystem& debris, jobs::JobSystem& jobs);
    ~RubbleSystem();
    RubbleSystem(const RubbleSystem&) = delete;
    RubbleSystem& operator=(const RubbleSystem&) = delete;

    void SetPool(const destruction::RubbleSimulation::Pool& pool) { m_simulation.SetPool(pool); } // before the first Update

    void OnDestruction(std::span<const destruction::DestructionEvent> events);
    // `person`: where someone stands (feet, voxels); rubble is not put into them.
    void Update(f64 deltaSeconds, const std::optional<std::array<f64, 3>>& person);
    void Clear() { m_clear = true; }

    [[nodiscard]] bool IsSettled() const { return m_sources.empty() && m_breaking.empty() && m_stats.grains == m_stats.held; }
    [[nodiscard]] const RubbleStats& Stats() const { return m_stats; }
    void LogProfile() const;

private:
    struct Breaking { // sources on their way to grains
        struct Part {
            destruction::RubbleSource source;
            u32 maxGrains = 0;
            u64 seed = 0;
        };
        std::vector<Part> parts;
        u32 maxGrains = 0; // of all
        std::vector<destruction::Grain> grains;
        jobs::JobHandle job;
    };
    struct Task {
        u32 steps = 0;
        bool place = false;
        bool holdPlaced = false;
        bool clear = false;
        std::vector<std::pair<voxel::ChunkCoord, destruction::RubbleSimulation::Tile>> tiles;
        std::vector<std::vector<destruction::Grain>> grains;
        std::vector<voxel::VoxelCoord> putBack;
        std::vector<destruction::RubbleSimulation::Obstacle> obstacles;
        // Results.
        std::vector<RubbleInstance> instances;
        std::vector<destruction::RubbleSimulation::Settled> settled;
        f64 milliseconds = 0.0;
    };
    void StartBreaking();
    void Collect();
    void StartTask(const std::optional<std::array<f64, 3>>& person);

    voxel::VoxelWorld& m_world;
    const WorldSystem& m_worldSystem;
    Renderer& m_renderer;
    DebrisSystem& m_debris;
    jobs::JobSystem& m_jobs;
    destruction::RubbleSimulation m_simulation; // the job's while there is a task
    std::vector<destruction::RubbleSource> m_sources;
    std::vector<std::unique_ptr<Breaking>> m_breaking;
    std::shared_ptr<Task> m_task;
    jobs::JobHandle m_taskJob;
    std::vector<voxel::VoxelCoord> m_putBack;
    std::optional<std::array<f64, 3>> m_person;
    f64 m_accumulator = 0.0;
    f64 m_sincePlaced = 0.0;
    f64 m_sinceShown = 0.0;
    f64 m_shownSeconds = 1.0 / 60.0; // simulated time between the previous and the present poses shown
    u64 m_seed = 1;
    bool m_clear = false;
    RubbleStats m_stats;
    struct Profile {
        u64 jobs = 0, steps = 0, busyFrames = 0;
        f64 jobMs = 0.0, maxJobMs = 0.0, mainMs = 0.0, maxMainMs = 0.0, placeMs = 0.0, maxPlaceMs = 0.0;
        u32 maxGrains = 0;
    } m_profile;
};

} // namespace nova
