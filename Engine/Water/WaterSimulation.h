#pragma once

#include <array>
#include <functional>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "Core/Types.h"
#include "Voxel/Chunk.h"
#include "Voxel/Coordinates.h"
#include "Water/WaterView.h"

namespace nova::voxel {
class VoxelWorld;
}

namespace nova::water {

// Whether a chunk is loaded. Unknown chunks block water. Null = all chunks are known.
using ChunkKnownFunction = std::function<bool(voxel::ChunkCoord)>;

// Runs function(i) for i < count, possibly on several threads, and returns when all are done.
using ParallelFor = std::function<void(u32 count, const std::function<void(u32)>& function)>;

struct WaterStepStats {
    u32 columns = 0;      // wet columns in tiles that were simulated
    u32 droplets = 0;     // parcels in the air
    u32 tilesAwake = 0;
    u32 substeps = 0;
    f64 milliseconds = 0.0;
    // Parts of it: taking over world changes, flow between columns, water in the air, the rest.
    f64 inputMs = 0.0;
    f64 flowMs = 0.0;
    f64 parcelMs = 0.0;
};

// Water for a destructible voxel world.
//
// Standing and flowing water is not stored per voxel. Every open vertical run of a voxel column (a
// "span": a room, a cave, the open air above the ground) holds one body of water with a continuous
// surface height. Neighbouring spans that touch are joined by a face with its own flow velocity:
//   - water accelerates toward the lower surface (hydrostatic pressure), keeps its momentum, is
//     slowed by friction, and can not leave a span faster than its content allows. Volume only
//     moves between spans, so none is created or lost;
//   - a span that is full to its ceiling carries pressure: the head above the ceiling is stored as
//     a small overfill (a "Preissmann slot", 5 % of a column), so closed channels, U-tubes and
//     holes far below the surface work by the same rule;
//   - where the water runs over an edge with a drop behind it, it leaves the columns and flies as
//     parcels (ballistic, v = sqrt(2 g h) out of a hole) until it hits water or the ground.
// When voxels change, the spans of that tile are rebuilt around the water: it keeps its place, water
// without support falls as a whole, and displaced water moves aside. So water can not hang in the
// air: a body is either on its floor or falling.
//
// Cost is per column, not per voxel: a full tank of 56 x 54 x 56 voxels is 3,136 columns. Tiles
// (32 x 32 columns) without movement sleep and cost nothing.
//
// Not thread-safe; one thread at a time. PrepareStep, PrepareBox and the Fill/Add functions read
// the VoxelWorld (main thread); RunStep and the *Prepared functions never do.
class WaterSimulation {
public:
    struct Span {
        f32 floor = 0.0f;
        f32 ceiling = 0.0f;
        f32 base = 0.0f;  // underside of the water: the floor, or higher while it falls
        f32 depth = 0.0f; // more than the span holds = pressure (see Head)
        f32 fallSpeed = 0.0f;
        f32 foam = 0.0f;  // 0..1, whipped up by falling water (looks only)
        // Level of the water that last fed a span full to its ceiling: its pressure is never higher.
        f32 fedLevel = -1e9f;
        bool river = false; // held at the river's level: an endless source and drain
        // Scratch of one substep: volume that wants to leave and arrive, the highest level the
        // arriving water can reach, the shares that may move, the room left, what really leaves.
        f32 out = 0.0f;
        f32 in = 0.0f;
        f32 reach = -1e9f;
        f32 give = 1.0f;
        f32 take = 1.0f;
        f32 room = 0.0f;
        f32 leaves = 0.0f;
        // Water that landed since the last step, and its momentum.
        f32 landed = 0.0f;
        f32 pushX = 0.0f;
        f32 pushZ = 0.0f;
        [[nodiscard]] f32 Capacity() const { return ceiling - floor; }
        [[nodiscard]] f32 Top() const { return depth > ceiling - base ? ceiling : base + depth; }
        [[nodiscard]] bool Airborne() const { return base > floor; }
    };
    struct Face {
        u32 a = 0; // span in the owning tile
        u32 b = 0; // span in the same tile, or in the +X / +Z neighbour for border faces
        f32 lo = 0.0f, hi = 0.0f; // the opening between them
        f32 speed = 0.0f;         // voxels per second, from a to b
        f32 flow = 0.0f;          // volume moved in this substep, from a to b
        f32 spill = 0.0f;         // volume over the edge, not yet turned into parcels (same sign as its flow)
        u16 column = 0;           // of a
        u16 spills = 0;           // this substep's flow falls
    };
    struct Parcel {
        std::array<f32, 3> position{};
        std::array<f32, 3> velocity{};
        f32 volume = 0.0f;
    };
    enum FaceSet : u32 { kInnerX, kInnerZ, kBorderX, kBorderZ, kFaceSets };
    struct Tile {
        voxel::ChunkCoord column{}; // y = 0
        std::array<u32, voxel::kChunkArea + 1> start{};
        std::vector<Span> spans;
        std::array<std::vector<Face>, kFaceSets> faces; // in column order; none between two river spans
        // Most of a tile is often dry. The flow only looks at rows (z) of columns where there is
        // something to do; one bit per row, faces count for the row of their span a.
        std::array<std::array<u32, voxel::kChunkEdge + 1>, kFaceSets> faceRow{}; // first face of each row
        std::array<u32, kFaceSets> riverRows{};  // rows with a face that has the river on one side
        std::array<u32, kFaceSets> neededRows{}; // that had water next to them when last looked at
        std::array<u32, kFaceSets> activeRows{}; // this substep: needed now or the last time
        u32 wetRows = 0;                         // with water of its own, or water that just landed
        u32 spanRows = 0;                        // this substep: with spans that take part
        std::array<Tile*, 4> neighbours{}; // +X, +Z, -X, -Z; null = not there (a wall)

        struct Layer { // one chunk of the column
            u64 version = ~0ull;
            bool known = false;
            bool uniform = true;    // all open or all solid
            bool uniformSolid = true;
            std::vector<u64> solid; // one bit per voxel, only when mixed
        };
        std::vector<Layer> layers; // from the bottom of the band
        bool rebuild = true;
        std::array<bool, 2> bordersStale{true, true};
        bool awake = true;
        bool wet = false;
        bool spreads = false; // wet with more than river water: the tiles around it are needed
        bool changed = true; // since the last TakeChangedTiles
        std::array<f32, kFaceSets> movement{}; // largest volume over one face in one substep of this step
        std::array<f32, kFaceSets> fastest{};  // speed and depth decide how many substeps are needed
        std::array<f32, kFaceSets> deepest{};
        bool limited = false; // this substep some span cannot take all that arrives
        bool tighten = false; // ... here or in a neighbour
        int substeps = 4;   // 1, 2 or 4 per step, as many as its water needs
        int alertSteps = 0; // full resolution for a while after the voxels changed
        u32 calmSteps = 0;
        u32 drySteps = 0;
        u32 parcels = 0;
    };

    WaterSimulation(const voxel::VoxelWorld& world, ChunkKnownFunction isChunkKnown);
    ~WaterSimulation();

    // Chunk layers the water can be in, [min, max); outside is solid. Call before anything else.
    void SetVerticalBand(i32 minChunkY, i32 maxChunkY);

    // The river (see RiverBox). Its tiles are only loaded next to other water and where its banks or
    // bed change, and sleep again once nothing flows.
    void SetRiver(const RiverBox& river) { m_river = river; }
    // Voxels changed in this box (from outside a job): if the river touches it, water may flow.
    void NoteWorldChange(voxel::VoxelCoord min, voxel::VoxelCoord maxExclusive);

    // --- Main thread: these look at the voxel world ---------------------------------------------
    // Notes every chunk that changed since the last call, and loads the tiles water is about to reach.
    void PrepareStep();
    void PrepareBox(voxel::VoxelCoord min, voxel::VoxelCoord maxExclusive);
    // Fill right away (PrepareBox + the *Prepared version). `level`: kFull = full voxels.
    void FillBox(voxel::VoxelCoord min, voxel::VoxelCoord maxExclusive, u32 level = kFull);
    void AddWater(voxel::VoxelCoord v, u32 amount) { FillBox(v, {v.x + 1, v.y + 1, v.z + 1}, amount); }
    // PrepareStep + RunStep.
    WaterStepStats Step();

    // --- Any one thread -------------------------------------------------------------------------
    void FillPreparedBox(voxel::VoxelCoord min, voxel::VoxelCoord maxExclusive, u32 level = kFull);
    // A jet of `radius` voxels pouring down out of `center` (in a prepared box) for `seconds`; it
    // brings PourRate(radius) * seconds, however that time is divided into calls.
    void PourPrepared(const std::array<f64, 3>& center, f64 radius, f64 seconds);
    [[nodiscard]] static f64 PourRate(f64 radius); // voxels of water per second
    // Advances 1/60 s. Null = everything on this thread.
    WaterStepStats RunStep(const ParallelFor& parallel = {});

    [[nodiscard]] WaterLevel Level(voxel::VoxelCoord v) const; // water inside one voxel
    [[nodiscard]] u64 TotalWater() const;                      // including water in the air
    // False when a step would do nothing.
    [[nodiscard]] bool HasWork() const;
    [[nodiscard]] u32 AwakeTileCount() const;
    [[nodiscard]] size_t TileCount() const { return m_tiles.size(); }
    [[nodiscard]] const std::vector<Parcel>& Parcels() const { return m_parcels; }
    [[nodiscard]] const Tile* FindTile(voxel::ChunkCoord column) const;
    // Tiles whose water changed since the last call, including ones that are gone.
    [[nodiscard]] std::vector<voxel::ChunkCoord> TakeChangedTiles();
    // Null when there is no water.
    [[nodiscard]] WaterView::TilePtr MakeView(voxel::ChunkCoord column) const;

private:
    struct ChunkInput {
        voxel::ChunkCoord coord;
        u64 version = 0;
        bool known = false;
        std::unique_ptr<voxel::Chunk> chunk; // copy; null = all air
    };
    struct SpanRef {
        Tile* tile = nullptr;
        u32 index = 0;
        [[nodiscard]] Span& Get() const { return tile->spans[index]; }
    };

    Tile* FindTileMutable(voxel::ChunkCoord column) const;
    void PrepareTile(voxel::ChunkCoord column);
    void ApplyInputs();
    void RebuildSpans(Tile& tile);
    void RebuildFaces(Tile& tile, FaceSet set);
    void LinkNeighbours();
    void FlushSpill(Tile& tile, FaceSet set);
    [[nodiscard]] SpanRef FindSpan(i32 x, f32 y, i32 z) const; // the open run at a point
    void AddColumn(i32 x, i32 z, f32 bottom, f32 volume);
    void Deposit(const SpanRef& ref, f32 volume, f32 impact);
    void Throw(const std::array<f32, 3>& position, const std::array<f32, 3>& velocity, f32 volume);
    void Displace(i32 x, i32 z, f32 y, f32 volume); // water where there is a voxel now

    static void AccelerateFaces(Tile& tile, FaceSet set, Tile& other, f32 dt);
    static void FindWetRows(Tile& tile);
    static void FindSpanRows(Tile& tile);
    static void LimitSpans(Tile& tile);
    void FinishSubstep(Tile& tile) const;
    static void CountLeaving(Tile& tile, FaceSet set, Tile& other);
    static void TightenLimits(Tile& tile);
    static void MoveFaces(Tile& tile, FaceSet set, Tile& other);
    void EmitSpill(Tile& tile, FaceSet set, Tile& other);
    void Land(const SpanRef& ref, i32 x, i32 z, const Parcel& parcel);
    void MoveParcels();
    static void FinishTile(Tile& tile, f32 movement);
    void HoldRiver(Tile& tile) const;
    f32 Random(); // 0..1

    const voxel::VoxelWorld& m_world;
    ChunkKnownFunction m_isChunkKnown;
    i32 m_minChunkY = -4;
    i32 m_maxChunkY = 8;
    std::unordered_map<voxel::ChunkCoord, std::unique_ptr<Tile>, voxel::ChunkCoordHash> m_tiles;
    std::vector<ChunkInput> m_inputs; // from PrepareStep, for the next RunStep
    std::unordered_set<voxel::ChunkCoord, voxel::ChunkCoordHash> m_wanted; // tiles to load next
    std::unordered_set<voxel::ChunkCoord, voxel::ChunkCoordHash> m_changed;
    RiverBox m_river; // empty = none
    std::vector<Parcel> m_parcels;
    u32 m_pourTurn = 0;
    mutable voxel::ChunkCoord m_lastColumn{};
    mutable Tile* m_lastTile = nullptr;
    bool m_linksStale = true;

    u32 m_random = 0x9E3779B9u;
};

} // namespace nova::water
