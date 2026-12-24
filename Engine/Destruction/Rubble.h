#pragma once

#include <DirectXMath.h>

#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "Core/Types.h"
#include "Voxel/Chunk.h"
#include "Voxel/Connectivity.h"
#include "Voxel/Coordinates.h"
#include "Voxel/VoxelWorld.h"

namespace nova::destruction {

// A box of voxels that breaks out of something as one crumb of rubble.
struct GrainBox {
    std::array<i32, 3> min{};
    std::array<i32, 3> size{};
    voxel::MaterialId material = voxel::kAirMaterial;
    [[nodiscard]] i32 Volume() const { return size[0] * size[1] * size[2]; }
};

struct BreakSettings {
    f32 volume = 8.0f; // voxels per grain, on average (they differ a lot)
    f32 keep = 1.0f;   // share of the grains that is not ground to dust
    u64 seed = 1;
};

// Breaks the solid voxels of a grid into boxes of irregular size, up to 6 voxels long (10 with a large volume). No two boxes
// overlap; with keep = 1 every solid voxel is in one. (A box may also cover a few empty cells of the
// grid, so the volume can grow slightly.)
[[nodiscard]] std::vector<GrainBox> BreakIntoGrains(const voxel::DetachedCluster& grid, const BreakSettings& settings);

// One crumb of rubble on its way to the ground. Voxel units, seconds.
struct Grain {
    enum class State : u8 {
        Flying,
        Settling, // glides into the cells it will fill
        Ready,    // lies in its cells, waits for TakeSettled()
        Held,     // lies on something that can move (debris, a person)
        Placed,   // part of the world now; still shown until the world's mesh has caught up
    };
    std::array<f32, 3> position{}; // of its center
    std::array<f32, 3> previous{};
    std::array<f32, 3> velocity{};
    DirectX::XMFLOAT4 rotation{0, 0, 0, 1};
    DirectX::XMFLOAT4 previousRotation{0, 0, 0, 1};
    std::array<f32, 3> spin{}; // radians per second
    std::array<u8, 3> size{1, 1, 1};
    voxel::MaterialId material = voxel::kAirMaterial;
    std::array<i16, 3> colorOrigin{}; // where it came from: keeps its shade
    State state = State::Flying;
    f32 age = 0.0f;   // seconds since it broke off
    f32 timer = 0.0f; // of the state
    // Settling and Ready: the cells it fills, and the way there.
    std::array<i32, 3> cell{};
    std::array<u8, 3> cellSize{};
    f32 settleSeconds = 0.0f;
    std::array<f32, 3> from{};
    DirectX::XMFLOAT4 fromRotation{0, 0, 0, 1}, toRotation{0, 0, 0, 1};
};

// Voxels that came off something and how they were moving: what rubble is made of.
struct RubbleSource {
    enum class Cause : u8 {
        Crumbled, // fell apart
        Blast,    // blown away from `center`
        Strike,   // knocked out with a tool swung along `direction`
        Cut,      // burnt through
    };
    std::shared_ptr<const voxel::DetachedCluster> voxels;
    std::function<void()> copyVoxels; // if set: fills `voxels`, which so far only has its size and count
    std::array<f32, 3> origin{}; // of the grid's corner (voxels); its `min` is not used
    DirectX::XMFLOAT4 rotation{0, 0, 0, 1};
    std::array<f32, 3> velocity{}; // voxels per second
    voxel::VoxelCoord colorOrigin{};
    Cause cause = Cause::Crumbled;
    std::array<f32, 3> center{};
    f32 radius = 1.0f;
    f32 power = 1.0f;
    std::array<f32, 3> direction{};
};
// At most about `maxGrains`: a big hole makes coarser rubble.
[[nodiscard]] std::vector<Grain> MakeRubble(const RubbleSource& source, u32 maxGrains, u64 seed);

// Rubble: thousands of small boxes of voxels that fall, bounce, pile up and become part of the world
// again. Far cheaper than rigid bodies: a grain is a point with a radius that only looks at a bit map
// of the solid voxels; where it comes to rest it slides down slopes until it lies stable, turns to the
// nearest straight position and claims the cells it will fill. The owner writes those into the voxel
// world (TakeSettled), so a heap costs nothing once it lies still, and it can be hit again.
//
// Knows the world only through SetTile(): grains in chunks it has not been given wait and ask for them
// (WantedTiles). Runs on any one thread at a time.
class RubbleSimulation {
public:
    static constexpr u32 kMaxGrains = 40'000;
    static constexpr u32 kMaxHeld = 6'000;

    struct Tile {
        u64 version = 0;
        bool loaded = false;           // otherwise grains that get there are lost
        std::shared_ptr<const voxel::Chunk> chunk; // none = all air
    };
    void SetTile(voxel::ChunkCoord coord, Tile&& tile);
    // Chunks grains are in or next to, with the version last given (nothing = never given). Refreshed by Step.
    [[nodiscard]] const std::unordered_map<voxel::ChunkCoord, std::optional<u64>, voxel::ChunkCoordHash>& WantedTiles() const {
        return m_wanted;
    }

    // Something solid that moves by itself: grains bounce off it, and lie on it without becoming part
    // of the world.
    struct Obstacle {
        std::shared_ptr<const voxel::DetachedCluster> grid; // none: a plain box of `size`
        std::array<i32, 3> size{};
        std::array<f32, 3> position{}; // of the grid's corner
        DirectX::XMFLOAT4 rotation{0, 0, 0, 1};
        std::array<f32, 3> velocity{};
    };
    void SetObstacles(std::vector<Obstacle>&& obstacles);

    // Where grains sink slowly instead of falling.
    struct Pool {
        i32 minX = 0, minZ = 0, maxX = 0, maxZ = 0;
        f32 level = 0.0f;
    };
    void SetPool(const std::optional<Pool>& pool) { m_pool = pool; }

    void Add(std::span<const Grain> grains);
    [[nodiscard]] u32 Room() const { return m_grains.size() < kMaxGrains ? kMaxGrains - static_cast<u32>(m_grains.size()) : 0; }

    // `holdPlaced`: the meshes of the world lag behind, keep showing what was placed. `first`: of the steps
    // since the grains were last shown; `previous` is the pose before that one.
    void Step(f32 dt, bool holdPlaced, bool first = true);

    // Grains that lie in their cells; they count as Placed from now on. At most about `maxVoxels` in
    // all. Every chunk that gets some needs a new mesh, so a chunk's grains go together: once nothing
    // moves in it anymore, or they have waited for `maxWait` seconds.
    using Settled = voxel::MaterialBox;
    [[nodiscard]] std::vector<Settled> TakeSettled(u32 maxVoxels, f32 maxWait = 0.0f);
    // A grain from TakeSettled() could not be placed after all (someone stands there): loose again.
    void PutBack(voxel::VoxelCoord min);

    void Clear();

    [[nodiscard]] const std::vector<Grain>& Grains() const { return m_grains; }
    struct Stats {
        u32 grains = 0;
        u32 moving = 0;
        u32 held = 0;
        u32 ready = 0;
        u64 lost = 0; // voxels: left the loaded world, or faded because too many lay on moving things
    };
    [[nodiscard]] const Stats& GetStats() const { return m_stats; }

private:
    using Rows = std::array<u32, static_cast<size_t>(voxel::kChunkEdge) * voxel::kChunkEdge>; // bit x of row (y, z)
    struct Occupancy {
        u64 version = 0;
        bool loaded = false;
        std::unique_ptr<Rows> solid;    // none = air
        std::unique_ptr<Rows> reserved; // claimed by grains that are not in the world yet
    };
    struct Box {
        std::array<i32, 3> min{};
        std::array<i32, 3> size{};
    };
    enum class Cell : u8 { Air, Solid, Unknown, Outside };

    [[nodiscard]] Occupancy* FindTile(voxel::ChunkCoord coord);
    [[nodiscard]] Cell At(i32 x, i32 y, i32 z);
    [[nodiscard]] bool InWorld(const std::array<f32, 3>& p); // solid world (or claimed) there
    [[nodiscard]] const Obstacle* ObstacleAt(const std::array<f32, 3>& p) const;
    [[nodiscard]] bool Free(const Box& box);
    [[nodiscard]] u32 Support(const Box& box); // solid cells right below it
    void Reserve(const Box& box, bool on);

    void Fly(Grain& g, f32 dt);
    bool Settle(Grain& g); // false: nothing to lie on here
    [[nodiscard]] f32 Random();

    std::vector<Grain> m_grains;
    std::unordered_map<voxel::ChunkCoord, Occupancy, voxel::ChunkCoordHash> m_tiles;
    std::unordered_map<voxel::ChunkCoord, std::optional<u64>, voxel::ChunkCoordHash> m_wanted;
    // The tiles used last, by a few bits of their coordinate.
    struct Cached {
        voxel::ChunkCoord coord{};
        Occupancy* tile = nullptr;
        bool valid = false;
    };
    std::array<Cached, 256> m_cache{};
    std::vector<Obstacle> m_obstacles;
    std::unordered_map<voxel::ChunkCoord, std::vector<u32>, voxel::ChunkCoordHash> m_obstaclesIn;
    std::optional<Pool> m_pool;
    Stats m_stats;
    u64 m_random = 0x9E3779B97F4A7C15ull;
    u64 m_step = 0;
    bool m_unknownHit = false; // the current grain needs a tile that has not been given yet
    bool m_outsideHit = false;
};

} // namespace nova::destruction
