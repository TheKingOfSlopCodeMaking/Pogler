#pragma once

#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "Jobs/JobSystem.h"
#include "Runtime/ObjectLibrary.h"
#include "Runtime/ObjectSpec.h"
#include "Voxel/Chunk.h"
#include "Voxel/WorldShape.h"

namespace nova {

namespace voxel {
class VoxelWorld;
}

// The objects that stand in the world (roads, platforms, models): puts them in, moves, changes and
// removes them while the game goes on. An object is made of ordinary voxels, so it breaks, falls and is lit
// like anything else; what is gone from it stays gone when it is removed or moved.
//
// Changes are carried out one after the other. The voxels are worked out chunk by chunk on the workers, the
// main thread only puts the finished chunks in, for a few milliseconds per frame.
class WorldObjects {
public:
    struct Object {
        ObjectId id = 0;
        ObjectSpec spec;
        std::shared_ptr<const voxel::WorldShape> shape;
    };
    // The world without its objects: writes the ground and the like over `buffer`. Called on workers.
    using Base = std::function<void(voxel::ChunkCoord, std::vector<voxel::MaterialId>& buffer)>;
    using Ground = std::function<i32(f64 x, f64 z)>; // voxels; what the piers of roads stand on

    WorldObjects(ObjectLibrary& library, Base base, Ground ground, i32 bottomVoxel);
    ~WorldObjects(); // waits for the workers

    // Before the world exists: objects it will be generated with. Reads their models at once.
    Result<void> AddStanding(ObjectId id, const ObjectSpec& spec);
    // For the generator: writes the standing objects' voxels of a chunk over `buffer`; on workers. Only what was
    // added with AddStanding counts: everything later is an edit of the world.
    using Stamper = std::function<bool(voxel::ChunkCoord, std::span<voxel::MaterialId>)>;
    [[nodiscard]] Stamper StandingStamper() const;

    struct World {
        voxel::VoxelWorld& voxels;
        jobs::JobSystem& jobs;
        std::function<bool(voxel::ChunkCoord)> isLoaded;
        std::function<bool(voxel::ChunkCoord)> wasGenerated; // else its content is worked out here when it is needed
    };
    void Start(World world) { m_world.emplace(std::move(world)); }

    // Builds an object, changes the one that has this id, or removes it (nothing). Queued.
    void Change(ObjectId id, std::optional<ObjectSpec> spec);
    // Replaces the list without touching the world: it already looks like that.
    void Adopt(std::vector<std::pair<ObjectId, ObjectSpec>> list);

    struct Finished {
        ObjectId id = 0;
        voxel::VoxelCoord min, max; // of what may have changed (max exclusive)
        std::string problem;        // why it was not done; empty = done
        u64 voxels = 0;             // changed
        f64 seconds = 0.0;
    };
    // Goes on with the work at hand.
    void Update(f64 budgetSeconds);
    [[nodiscard]] std::vector<Finished> TakeFinished();

    [[nodiscard]] const std::vector<Object>& All() const { return m_objects; }
    [[nodiscard]] const Object* Find(ObjectId id) const;
    // The object a voxel of the world belongs to.
    [[nodiscard]] const Object* At(voxel::VoxelCoord v, voxel::MaterialId material) const;
    [[nodiscard]] bool IsBusy() const { return !m_queue.empty() || m_now.has_value(); }
    [[nodiscard]] bool IsBusyWith(ObjectId id) const;

    // One line per object, as in a saved world.
    [[nodiscard]] std::string List() const;
    [[nodiscard]] static Result<std::vector<std::pair<ObjectId, ObjectSpec>>> ReadList(std::string_view text);

private:
    struct Wanted {
        ObjectId id = 0;
        std::optional<ObjectSpec> spec;
        bool adopt = false; // the world has it already: only its shape is needed
    };
    struct ChunkTask {
        voxel::ChunkCoord coord;
        std::shared_ptr<const voxel::Chunk> before;
        bool fresh = false; // never generated
        u64 version = 0;
        std::shared_ptr<voxel::Chunk> after; // null = air
        u32 changed = 0;
        jobs::JobHandle handle;
    };
    struct Work {
        Wanted wanted;
        jobs::JobHandle shaping;
        std::shared_ptr<const voxel::WorldShape> shape; // of the new object, null when it is only removed
        std::shared_ptr<const voxel::WorldShape> old;
        std::vector<std::shared_ptr<const voxel::WorldShape>> others; // in the order they were built
        bool shapeStarted = false;
        bool placed = false; // the chunks are known
        std::vector<voxel::ChunkCoord> chunks; // still to do, last one first
        std::vector<std::unique_ptr<ChunkTask>> tasks;
        Finished report;
        f64 startedAt = 0.0;
    };
    [[nodiscard]] std::function<std::unique_ptr<voxel::WorldShape>()> Shaper(const ObjectSpec& spec); // its models must be there
    void StartTask(voxel::ChunkCoord coord);
    void RunTask(ChunkTask& task) const;
    void Finish(std::string problem);

    ObjectLibrary& m_library;
    Base m_base;
    Ground m_ground;
    i32 m_bottom = 0;
    std::optional<World> m_world;
    std::vector<Object> m_objects;
    std::deque<Wanted> m_queue;
    std::optional<Work> m_now;
    std::vector<Finished> m_finished;
};

} // namespace nova
