#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "Core/Error.h"
#include "Core/Types.h"
#include "Destruction/DestructionSystem.h"
#include "Interop/StructureAnalyzer.h"
#include "Jobs/JobSystem.h"
#include "Runtime/DebrisPiece.h"
#include "Voxel/Connectivity.h"
#include "Voxel/SupportGraph.h"
#include "Voxel/Coordinates.h"
#include "Voxel/Materials.h"

namespace nova::voxel {
class VoxelWorld;
} // namespace nova::voxel

namespace nova {

// Clusters smaller than this become rubble, not pieces.
inline constexpr u64 kDustVoxels = 32;

using ChunkVersions = std::unordered_map<voxel::ChunkCoord, u64, voxel::ChunkCoordHash>;

// A part that comes off the world, made ready by a worker.
struct LoosePart {
    PreparedPiece piece;                  // its grid starts at world voxel `piece.grid->min`
    std::vector<voxel::VoxelCoord> voxels; // the same as world voxels, chunk by chunk (VoxelWorld::ClearVoxels)
    // Instead of `voxels` for a block of a large mass: whole chunks, and what remains of them.
    std::vector<voxel::SupportGraph::TakenChunk> taken;

    std::vector<voxel::DetachedCluster> crushed; // see SupportGraph::Block
    // A block cut from a mass need not hang together by itself: `piece` is the largest part of it.
    std::shared_ptr<const voxel::DetachedCluster> whole; // all of the block (null: `piece` is everything)
    std::vector<PreparedPiece> others;                   // large parts
    std::vector<voxel::DetachedCluster> bits;            // small ones: rubble

    [[nodiscard]] std::shared_ptr<const voxel::DetachedCluster> Everything() const { return whole ? whole : piece.grid; }

    // Takes its voxels out of the world. Returns those of them that are only rubble now.
    [[nodiscard]] std::vector<voxel::DetachedCluster> TakeOut(voxel::VoxelWorld& world);
};
[[nodiscard]] LoosePart PreparePart(voxel::DetachedCluster&& grid, const voxel::MaterialRegistry& materials);
void SortByChunk(std::vector<voxel::VoxelCoord>& voxels); // as VoxelWorld::ClearVoxels wants them
[[nodiscard]] LoosePart PrepareBlock(voxel::SupportGraph::Block&& block, const voxel::MaterialRegistry& materials);

// Whether the world still holds all voxels of a grid. Only chunks whose version is not the given one
// are compared.
[[nodiscard]] bool StillThere(const voxel::VoxelWorld& world, const voxel::DetachedCluster& grid, const ChunkVersions& versions);
// The chunks a grid reaches into, shared to look at them on another thread (null = air).
using SharedChunks = std::unordered_map<voxel::ChunkCoord, std::shared_ptr<const voxel::Chunk>, voxel::ChunkCoordHash>;
[[nodiscard]] SharedChunks ShareChunksOf(const voxel::VoxelWorld& world, const voxel::DetachedCluster& grid);
// What the world still holds of a grid.
[[nodiscard]] voxel::DetachedCluster WhatIsLeft(const SharedChunks& world, const voxel::DetachedCluster& grid);

// One look at what falls after some damage.
struct StructureCheck {
    std::vector<destruction::DestructionEvent> events; // the damage
    Result<interop::StructureResult> result = std::unexpected(Error{"not run"});
    std::vector<std::optional<LoosePart>> parts; // per cluster of the result (none for loose ones)
    std::vector<voxel::VoxelCoord> loose;        // of all clusters that become rubble (IsLoose), chunk by chunk
    ChunkVersions captured;                      // what it was based on
    u32 chunks = 0;                              // it looked at
    f64 captureMs = 0.0, prepareMs = 0.0;

    // What happened to the world since it began to look.
    std::unordered_set<voxel::ChunkCoord, voxel::ChunkCoordHash> rubble; // came to rest in these chunks
    bool built = false; // something was built, which may hold what it finds loose

    // For whoever applies it, over some steps.
    bool started = false;
    size_t nextLoose = 0; // in `loose`
    size_t next = 0;
    size_t detached = 0, overstressed = 0, overloaded = 0, rebuilt = 0;

    // Too small for a body of its own, or crushed: goes straight to rubble.
    [[nodiscard]] static bool IsLoose(const interop::StructureCluster& c) {
        return c.voxels.size() < kDustVoxels || c.kind == interop::StructureCluster::Kind::Crushed;
    }
};

// A line of structural checks: damage goes in, and is looked at in the order it came, as much of it at
// a time as fits in one region; one check at a time. Each check shares the chunks around the damage
// (main thread, a little per call), analyses them on a worker, prepares what falls there too, and then
// waits until the owner has applied it. Damage that comes in meanwhile waits for the next one: none is
// ever dropped.
//
// Main thread only.
class StructureChecks {
public:
    enum class Depth : u8 {
        CutLoose,   // only what lost its connection to the ground: some milliseconds
        Everything, // also what breaks under its own weight: a few hundred
    };
    // What a check needs to know besides the damage. The tables must stay as they are while
    // IsRunning().
    struct Setup {
        const interop::StructureClassTable* classes = nullptr;
        const voxel::MaterialRegistry* materials = nullptr;
        i32 minChunkY = 0, maxChunkY = 0; // of the loaded world
        bool mayStart = true;             // begin a new one
    };

    // `cache` may be shared between lines.
    StructureChecks(const voxel::VoxelWorld& world, std::function<bool(voxel::ChunkCoord)> isLoaded, jobs::JobSystem& jobs,
                    std::unique_ptr<interop::StructureAnalyzer> analyzer, std::shared_ptr<interop::StructureBlockCache> cache,
                    Depth depth);
    ~StructureChecks();
    StructureChecks(const StructureChecks&) = delete;
    StructureChecks& operator=(const StructureChecks&) = delete;

    void Add(const destruction::DestructionEvent& damage) { m_pending.push_back(damage); }
    // Looks again at what a check was about, before anything else (its result is of no use).
    void Repeat(const StructureCheck& check);

    // Goes on with the check at hand or the next one. Returns it once it is ready to be applied, on
    // every call until Finish().
    [[nodiscard]] StructureCheck* Update(const Setup& setup);
    void Finish();

    void NoteBuilt();
    void NoteRubble(voxel::ChunkCoord chunk);
    // Forgets all damage; the check at hand comes to nothing.
    void Clear();

    [[nodiscard]] bool IsIdle() const { return m_state == State::Idle && m_pending.empty(); }
    [[nodiscard]] size_t Waiting() const { return m_pending.size(); }
    // What waits is taken care of in another way.
    [[nodiscard]] std::vector<destruction::DestructionEvent> TakeWaiting() { return std::exchange(m_pending, {}); }
    [[nodiscard]] bool IsRunning() const { return m_state != State::Idle; }

private:
    enum class State : u8 { Idle, Capturing, Analysing, Applying };
    struct Task;

    void Begin(const Setup& setup);
    void Capture(const Setup& setup);

    const voxel::VoxelWorld& m_world;
    std::function<bool(voxel::ChunkCoord)> m_isLoaded;
    jobs::JobSystem& m_jobs;
    std::unique_ptr<interop::StructureAnalyzer> m_analyzer; // used by one job at a time
    std::shared_ptr<interop::StructureBlockCache> m_cache;
    Depth m_depth;
    std::vector<destruction::DestructionEvent> m_pending;
    State m_state = State::Idle;
    std::shared_ptr<Task> m_task; // not Idle
    jobs::JobHandle m_job;
    bool m_dropped = false;
};

} // namespace nova
