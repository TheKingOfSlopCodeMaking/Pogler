#include "Runtime/WaterSystem.h"

#include <algorithm>
#include <cmath>

#include "Core/Log.h"
#include "Core/Time.h"
#include "Jobs/ParallelTeam.h"
#include "Renderer/Renderer.h"
#include "Runtime/WorldSystem.h"
#include "Voxel/ChunkMesher.h"
#include "Voxel/VoxelWorld.h"

namespace nova {
namespace {

constexpr f64 kStepSeconds = 1.0 / 60.0;
constexpr u32 kMaxStepsPerJob = 2;
// Worker time per job for meshes; the rest waits for the next job, oldest first.
constexpr f64 kMeshBudgetMs = 5.0;
// Main-thread time per frame for sending finished meshes to the GPU.
constexpr f64 kUploadBudgetMs = 1.0;

} // namespace

WaterSystem::WaterSystem(const voxel::VoxelWorld& world, WorldSystem& worldSystem, Renderer& renderer, jobs::JobSystem& jobs)
    : m_world(world),
      m_worldSystem(worldSystem),
      m_renderer(renderer),
      m_jobs(jobs),
      m_simulation(world, [&worldSystem](voxel::ChunkCoord c) { return worldSystem.IsLoaded(c); }) {
    m_simulation.SetVerticalBand(worldSystem.Settings().minChunkY, worldSystem.Settings().maxChunkY);
}

WaterSystem::~WaterSystem() {
    if (m_task) {
        m_jobs.Wait(m_taskJob); // the job uses the simulation
    }
}

bool WaterSystem::TakeInitialFill(Task& task) {
    if (!m_initialFill) {
        return false;
    }
    const Box b = *m_initialFill;
    const voxel::ChunkCoord c0 = voxel::ChunkOf(b.min);
    const voxel::ChunkCoord c1 = voxel::ChunkOf({b.max.x - 1, b.max.y - 1, b.max.z - 1});
    for (i32 y = c0.y - 1; y <= c1.y + 1; ++y) {
        for (i32 z = c0.z - 1; z <= c1.z + 1; ++z) {
            for (i32 x = c0.x - 1; x <= c1.x + 1; ++x) {
                if (!m_worldSystem.IsLoaded({x, y, z})) {
                    return false; // not yet: water poured into unknown chunks would be lost
                }
            }
        }
    }
    task.fills.push_back(b);
    m_initialFill.reset();
    m_initialFillCompleted = true;
    NOVA_LOG_INFO("Water tank filled: {} x {} x {} voxels ({:.0f} litres)", b.max.x - b.min.x, b.max.y - b.min.y,
                  b.max.z - b.min.z,
                  static_cast<f64>(b.max.x - b.min.x) * (b.max.y - b.min.y) * (b.max.z - b.min.z) * 0.015625);
    return true;
}

void WaterSystem::Update(f64 deltaSeconds) {
    Stopwatch clock;
    // Slow down rather than spiral when the water cannot keep up.
    m_accumulator = std::min(m_accumulator + deltaSeconds, kMaxStepsPerJob * kStepSeconds);
    m_sinceCount += deltaSeconds;
    const bool busy = m_task != nullptr || !m_uploads.empty();

    if (m_task && m_taskJob.IsComplete()) {
        Collect();
    }
    if (!m_task && m_accumulator >= kStepSeconds) {
        StartTask();
    }
    UploadMeshes(kUploadBudgetMs / 1000.0);

    m_stats.lastMainMs = clock.Elapsed() * 1000.0;
    if (busy) {
        ++m_profile.busyFrames;
        m_profile.mainMs += m_stats.lastMainMs;
        m_profile.maxMainMs = std::max(m_profile.maxMainMs, m_stats.lastMainMs);
    }
}

void WaterSystem::Pour(const std::array<f64, 3>& center, f64 radius, f64 seconds) {
    for (PourCommand& p : m_pours) { // the same jet, moved a little
        const f64 dx = p.center[0] - center[0], dy = p.center[1] - center[1], dz = p.center[2] - center[2];
        if (dx * dx + dy * dy + dz * dz < radius * radius) {
            p = {center, radius, p.seconds + seconds};
            return;
        }
    }
    m_pours.push_back({center, radius, seconds});
}

void WaterSystem::StartTask() {
    auto task = std::make_shared<Task>();
    task->steps = static_cast<u32>(m_accumulator / kStepSeconds);
    m_accumulator -= task->steps * kStepSeconds;
    TakeInitialFill(*task);
    task->pours.swap(m_pours);

    for (const Box& b : m_worldChanges) {
        m_simulation.NoteWorldChange(b.min, b.max);
    }
    m_worldChanges.clear();
    m_simulation.PrepareStep();
    for (const Box& b : task->fills) {
        m_simulation.PrepareBox(b.min, b.max);
    }
    for (const PourCommand& p : task->pours) {
        const auto lo = [&](int a) { return static_cast<i32>(std::floor(p.center[a] - p.radius)); };
        const auto hi = [&](int a) { return static_cast<i32>(std::floor(p.center[a] + p.radius)) + 1; };
        m_simulation.PrepareBox({lo(0), lo(1), lo(2)}, {hi(0), hi(1), hi(2)});
    }
    if (!m_simulation.HasWork()) {
        m_stats.activeCells = 0;
    }
    if (!m_simulation.HasWork() && task->fills.empty() && task->pours.empty() && m_meshQueue.empty()) {
        return; // still water costs nothing
    }
    task->countWater = m_sinceCount >= 0.5;
    if (task->countWater) {
        m_sinceCount = 0.0;
    }
    m_task = task;
    m_taskJob = m_jobs.Submit([this, task] { RunTask(*task); }, {}, jobs::JobPriority::High);
}

void WaterSystem::RunTask(Task& task) {
    Stopwatch clock;
    // Large floods use a few more workers; the rest stay free for chunks and physics.
    std::optional<jobs::ParallelTeam> team;
    if (m_simulation.AwakeTileCount() > 12) {
        team.emplace(m_jobs, std::min(3u, m_jobs.WorkerCount() / 3));
    }
    water::ParallelFor parallel;
    if (team) {
        parallel = [&team](u32 count, const std::function<void(u32)>& f) { team->For(count, f); };
    }
    for (const Box& b : task.fills) {
        m_simulation.FillPreparedBox(b.min, b.max);
    }
    for (const PourCommand& p : task.pours) {
        m_simulation.PourPrepared(p.center, p.radius, std::min(p.seconds, 0.1));
    }
    for (u32 i = 0; i < task.steps; ++i) {
        task.stepStats.push_back(m_simulation.RunStep(parallel));
    }

    for (const voxel::ChunkCoord c : m_simulation.TakeChangedTiles()) {
        task.changed.emplace_back(c, m_simulation.MakeView(c));
        if (m_meshQueued.insert(c).second) {
            m_meshQueue.push_back(c);
        }
    }
    Stopwatch meshClock;
    std::unordered_map<voxel::ChunkCoord, std::vector<u32>, voxel::ChunkCoordHash> droplets; // by tile
    const auto& parcels = m_simulation.Parcels();
    for (u32 i = 0; i < parcels.size(); ++i) {
        const auto& p = parcels[i].position;
        voxel::ChunkCoord c = voxel::ChunkOf({static_cast<i32>(std::floor(p[0])), 0, static_cast<i32>(std::floor(p[2]))});
        c.y = 0;
        droplets[c].push_back(i);
    }
    while (!m_meshQueue.empty() && meshClock.Elapsed() * 1000.0 < kMeshBudgetMs) {
        const voxel::ChunkCoord c = m_meshQueue.front();
        m_meshQueue.pop_front();
        m_meshQueued.erase(c);
        water::WaterMeshData mesh;
        water::MeshWaterTile(m_simulation, c, droplets[c], voxel::kMaxQuadsPerChunk, mesh);
        task.meshes.emplace_back(c, std::move(mesh));
    }
    task.meshMs = meshClock.Elapsed() * 1000.0;
    if (task.countWater || !task.fills.empty()) {
        task.totalWater = m_simulation.TotalWater();
    }
    task.totalMs = clock.Elapsed() * 1000.0;
}

void WaterSystem::Collect() {
    const std::shared_ptr<Task> task = std::move(m_task);
    m_task.reset();

    for (auto& [coord, tile] : task->changed) {
        m_view.Set(coord, std::move(tile));
    }
    for (auto& [coord, mesh] : task->meshes) {
        const auto [it, inserted] = m_uploads.insert_or_assign(coord, std::move(mesh));
        if (inserted) {
            m_uploadOrder.push_back(coord);
        }
    }

    m_stats.waterChunks = static_cast<u32>(m_simulation.TileCount());
    m_stats.lastMeshMs = task->meshMs;
    if (task->totalWater) {
        m_stats.totalWater = *task->totalWater;
    }
    Profile& p = m_profile;
    m_stats.lastStepMs = 0.0;
    for (const water::WaterStepStats& s : task->stepStats) {
        m_stats.lastStepMs += s.milliseconds;
        p.columns += s.columns;
        p.maxDroplets = std::max(p.maxDroplets, s.droplets);
        p.stepMs += s.milliseconds;
        p.inputMs += s.inputMs;
        p.flowMs += s.flowMs;
        p.parcelMs += s.parcelMs;
        p.tiles += s.tilesAwake;
        p.substeps += s.substeps;
        m_stats.activeCells = s.columns + s.droplets;
        ++p.steps;
    }
    if (m_simulation.HasWork()) {
        m_stats.activeCells = std::max(m_stats.activeCells, 1u);
    }
    ++p.jobs;
    p.meshMs += task->meshMs;
    p.jobMs += task->totalMs;
    p.maxJobMs = std::max(p.maxJobMs, task->totalMs);
}

void WaterSystem::UploadMeshes(f64 budgetSeconds) {
    Stopwatch clock;
    while (!m_uploadOrder.empty() && clock.Elapsed() < budgetSeconds) {
        const voxel::ChunkCoord c = m_uploadOrder.front();
        m_uploadOrder.pop_front();
        const auto it = m_uploads.find(c);
        water::WaterMeshData mesh = std::move(it->second);
        m_uploads.erase(it);
        if (!mesh.IsEmpty()) {
            m_meshed.insert(c);
            m_renderer.UploadWaterMesh(c, std::move(mesh));
        } else if (m_meshed.erase(c) > 0) {
            m_renderer.RemoveWaterMesh(c);
        }
    }
}

void WaterSystem::LogProfile() const {
    const Profile& p = m_profile;
    if (p.jobs == 0) {
        return;
    }
    const f64 n = static_cast<f64>(p.jobs);
    NOVA_LOG_INFO("Water profile: worker {:.2f} ms per job (max {:.2f}): simulation {:.2f}, meshing {:.2f}; "
                  "{} jobs, {} steps, {:.0f} columns per step, at most {} droplets | main thread {:.3f} ms per frame with "
                  "moving water (max {:.2f}, {} frames)",
                  p.jobMs / n, p.maxJobMs, p.stepMs / n, p.meshMs / n, p.jobs, p.steps,
                  static_cast<f64>(p.columns) / static_cast<f64>(std::max<u64>(p.steps, 1)), p.maxDroplets,
                  p.mainMs / static_cast<f64>(std::max<u64>(p.busyFrames, 1)), p.maxMainMs, p.busyFrames);
    const f64 s = static_cast<f64>(std::max<u64>(p.steps, 1));
    NOVA_LOG_INFO("Water step: {:.2f} ms = world changes {:.2f}, flow {:.2f}, droplets {:.2f}, rest {:.2f}; {:.0f} tiles awake, "
                  "{:.1f} substeps",
                  p.stepMs / s, p.inputMs / s, p.flowMs / s, p.parcelMs / s,
                  (p.stepMs - p.inputMs - p.flowMs - p.parcelMs) / s, static_cast<f64>(p.tiles) / s,
                  static_cast<f64>(p.substeps) / s);
}

} // namespace nova
