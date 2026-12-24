#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cmath>
#include <set>

#include "Destruction/Rubble.h"
#include "Voxel/Materials.h"
#include "Voxel/VoxelWorld.h"

using namespace nova;
using namespace nova::destruction;

namespace {

voxel::DetachedCluster Ball(i32 size, voxel::MaterialId m) {
    voxel::DetachedCluster c;
    c.size = {size, size, size};
    c.materials.assign(static_cast<size_t>(size) * size * size, voxel::kAirMaterial);
    const f32 r = static_cast<f32>(size) * 0.5f;
    for (i32 y = 0; y < size; ++y)
        for (i32 z = 0; z < size; ++z)
            for (i32 x = 0; x < size; ++x) {
                const f32 dx = static_cast<f32>(x) + 0.5f - r, dy = static_cast<f32>(y) + 0.5f - r, dz = static_cast<f32>(z) + 0.5f - r;
                if (dx * dx + dy * dy + dz * dz < r * r) {
                    c.materials[c.Index(x, y, z)] = m;
                    ++c.voxelCount;
                }
            }
    return c;
}

// Plays the owner's part: hands over chunks and writes what settled into the world.
struct Yard {
    voxel::VoxelWorld world;
    RubbleSimulation rubble;
    u64 placed = 0;

    void Floor(i32 half, i32 y0, i32 y1, voxel::MaterialId m = voxel::materials::Stone) {
        world.EditBox({-half, y0, -half}, {half, y1, half}, true, [m](voxel::VoxelCoord, voxel::Voxel) { return voxel::Voxel{m}; });
    }
    void Step() {
        rubble.Step(1.0f / 60.0f, false);
        for (const RubbleSimulation::Settled& s : rubble.TakeSettled(5'000)) {
            const u64 changed = world.EditBox(s.min, {s.min.x + s.size[0], s.min.y + s.size[1], s.min.z + s.size[2]}, true,
                                              [&](voxel::VoxelCoord, voxel::Voxel v) { return v.IsSolid() ? v : voxel::Voxel{s.material}; });
            CHECK(changed == static_cast<u64>(s.size[0]) * s.size[1] * s.size[2]); // never into something solid
            placed += changed;
        }
        const auto wanted = rubble.WantedTiles();
        for (const auto& [coord, version] : wanted) {
            if (!version || *version != world.Version(coord)) {
                const voxel::Chunk* chunk = world.FindChunk(coord);
                rubble.SetTile(coord, {world.Version(coord), true, chunk ? std::make_shared<const voxel::Chunk>(*chunk) : nullptr});
            }
        }
    }
    i32 Run(i32 maxSteps) {
        i32 n = 0;
        while (n < maxSteps && !rubble.Grains().empty()) {
            Step();
            ++n;
        }
        return n;
    }
};

std::vector<Grain> GrainsOf(const voxel::DetachedCluster& c, std::array<f32, 3> at, f32 volume, f32 speed) {
    std::vector<Grain> out;
    u32 i = 0;
    for (const GrainBox& b : BreakIntoGrains(c, {volume, 1.0f, 7})) {
        Grain g;
        for (size_t a = 0; a < 3; ++a) {
            g.position[a] = at[a] + static_cast<f32>(b.min[a]) + static_cast<f32>(b.size[a]) * 0.5f;
            g.size[a] = static_cast<u8>(b.size[a]);
        }
        const f32 angle = static_cast<f32>(++i) * 2.4f;
        g.velocity = {std::cos(angle) * speed, 0.0f, std::sin(angle) * speed};
        g.spin = {std::sin(angle) * 6.0f, 2.0f, std::cos(angle) * 6.0f};
        g.material = b.material;
        out.push_back(g);
    }
    return out;
}

} // namespace

TEST_CASE("Breaking into grains covers every voxel exactly once", "[destruction][rubble]") {
    const voxel::DetachedCluster ball = Ball(23, voxel::materials::Brick);
    for (const f32 volume : {1.0f, 6.0f, 30.0f}) {
        std::vector<u8> covered(ball.materials.size(), 0);
        const auto grains = BreakIntoGrains(ball, {volume, 1.0f, 3});
        u64 total = 0;
        std::set<i32> volumes;
        for (const GrainBox& g : grains) {
            CHECK(g.material == voxel::materials::Brick);
            volumes.insert(g.Volume());
            total += static_cast<u64>(g.Volume());
            for (i32 y = g.min[1]; y < g.min[1] + g.size[1]; ++y)
                for (i32 z = g.min[2]; z < g.min[2] + g.size[2]; ++z)
                    for (i32 x = g.min[0]; x < g.min[0] + g.size[0]; ++x)
                        ++covered[ball.Index(x, y, z)];
        }
        u32 missed = 0, twice = 0;
        for (size_t i = 0; i < covered.size(); ++i) {
            missed += ball.materials[i] != voxel::kAirMaterial && covered[i] == 0 ? 1u : 0u;
            twice += covered[i] > 1 ? 1u : 0u;
        }
        CHECK(missed == 0);
        CHECK(twice == 0);
        CHECK(total < ball.voxelCount * 5 / 4);
        CHECK(static_cast<f32>(ball.voxelCount) / static_cast<f32>(grains.size()) <= volume * 2.0f);
        if (volume > 1.0f) {
            CHECK(volumes.size() > 5); // of many sizes
        }
    }
}

TEST_CASE("Rubble falls to the ground, piles up and becomes part of the world", "[destruction][rubble]") {
    Yard yard;
    yard.Floor(80, -8, 0);
    const u64 before = yard.world.SolidVoxelCount();
    const voxel::DetachedCluster ball = Ball(19, voxel::materials::Brick);
    const auto grains = GrainsOf(ball, {-9.0f, 60.0f, -9.0f}, 7.0f, 25.0f);
    u64 volume = 0;
    for (const Grain& g : grains) {
        volume += static_cast<u64>(g.size[0]) * g.size[1] * g.size[2];
    }
    yard.rubble.Add(grains);
    const i32 steps = yard.Run(900);
    CHECK(steps < 600); // 10 s
    CHECK(yard.rubble.Grains().empty());
    CHECK(yard.rubble.GetStats().lost == 0);
    CHECK(yard.placed == volume); // nothing vanished
    CHECK(yard.world.SolidVoxelCount() == before + volume);

    // A heap, not a tower, and nothing of it hangs in the air.
    i32 top = 0;
    for (i32 y = 0; y < 60; ++y)
        for (i32 z = -80; z < 80; ++z)
            for (i32 x = -80; x < 80; ++x)
                top = yard.world.GetVoxel({x, y, z}).IsSolid() ? std::max(top, y + 1) : top;
    CHECK(top <= 16);
    std::vector<voxel::VoxelCoord> seeds;
    yard.world.ForEachChunk([&](voxel::ChunkCoord c, const voxel::Chunk& chunk) {
        const voxel::VoxelCoord o = voxel::ChunkOrigin(c);
        for (i32 y = 0; y < voxel::kChunkEdge; ++y)
            for (i32 z = 0; z < voxel::kChunkEdge; ++z)
                for (i32 x = 0; x < voxel::kChunkEdge; ++x)
                    if (o.y + y >= 0 && chunk.Get(x, y, z).IsSolid())
                        seeds.push_back({o.x + x, o.y + y, o.z + z});
    });
    CHECK(voxel::FindDetachedClusters(yard.world, seeds, {.maxClusterVoxels = 1'000'000, .groundY = 0}, [](voxel::ChunkCoord) { return true; }).empty());
}

TEST_CASE("Fast rubble does not go through a thin floor", "[destruction][rubble]") {
    Yard yard;
    yard.Floor(200, 0, 1);
    std::vector<Grain> grains;
    for (i32 i = 0; i < 200; ++i) {
        Grain g;
        g.position = {static_cast<f32>(i % 20) * 4.0f, 40.0f + static_cast<f32>(i), static_cast<f32>(i / 20) * 4.0f};
        g.velocity = {static_cast<f32>(i % 7) * 10.0f, -900.0f, 0.0f};
        g.size = {static_cast<u8>(1 + i % 3), 1, 2};
        g.material = voxel::materials::Stone;
        grains.push_back(g);
    }
    yard.rubble.Add(grains);
    yard.Run(1200);
    CHECK(yard.rubble.GetStats().lost == 0);
    u32 below = 0;
    yard.world.ForEachChunk([&](voxel::ChunkCoord c, const voxel::Chunk& chunk) { below += c.y < 0 && !chunk.IsEmpty() ? 1u : 0u; });
    CHECK(below == 0);
}

TEST_CASE("Rubble falls on when the ground under it goes", "[destruction][rubble]") {
    Yard yard;
    yard.Floor(40, -8, 0);
    yard.world.EditBox({-6, 30, -6}, {6, 32, 6}, true, [](voxel::VoxelCoord, voxel::Voxel) { return voxel::Voxel{voxel::materials::Stone}; });
    Grain g;
    g.position = {0.0f, 36.0f, 0.0f};
    g.size = {2, 2, 2};
    g.material = voxel::materials::Brick;
    yard.rubble.Add({&g, 1});
    while (yard.rubble.Grains().front().state != Grain::State::Settling) {
        yard.Step();
    }
    yard.world.EditBox({-6, 30, -6}, {6, 32, 6}, false, [](voxel::VoxelCoord, voxel::Voxel) { return voxel::kAir; });
    // (The claim is only given up while it still waits; keep it from being taken for a moment.)
    for (i32 i = 0; i < 40; ++i) {
        yard.rubble.Step(1.0f / 60.0f, false);
        for (const auto& [coord, version] : std::unordered_map(yard.rubble.WantedTiles())) {
            const voxel::Chunk* chunk = yard.world.FindChunk(coord);
            yard.rubble.SetTile(coord, {yard.world.Version(coord), true, chunk ? std::make_shared<const voxel::Chunk>(*chunk) : nullptr});
        }
    }
    yard.Run(600);
    CHECK(yard.placed == 8);
    u32 high = 0;
    for (i32 y = 10; y < 60; ++y)
        for (i32 z = -10; z < 10; ++z)
            for (i32 x = -10; x < 10; ++x)
                high += yard.world.GetVoxel({x, y, z}).IsSolid() ? 1u : 0u;
    CHECK(high == 0);
}

TEST_CASE("Rubble lies on loose things without joining the world, and falls when they go", "[destruction][rubble]") {
    Yard yard;
    yard.Floor(60, -8, 0);
    const auto crate = [](f32 x) {
        std::vector<RubbleSimulation::Obstacle> v(1);
        v[0].size = {20, 20, 20};
        v[0].position = {x, 0.0f, -10.0f};
        return v;
    };
    yard.rubble.SetObstacles(crate(-10.0f));
    std::vector<Grain> grains;
    for (i32 i = 0; i < 9; ++i) {
        Grain g;
        g.position = {static_cast<f32>(i % 3) * 4.0f - 4.0f, 40.0f, static_cast<f32>(i / 3) * 4.0f - 4.0f};
        g.size = {2, 1, 2};
        g.material = voxel::materials::Brick;
        grains.push_back(g);
    }
    yard.rubble.Add(grains);
    for (i32 i = 0; i < 300; ++i) {
        yard.Step();
    }
    CHECK(yard.rubble.GetStats().held == 9);
    CHECK(yard.placed == 0);
    yard.rubble.SetObstacles(crate(35.0f));
    yard.Run(600);
    CHECK(yard.placed == 9 * 4);
}

TEST_CASE("Of too much rubble on loose things the rest goes, instead of hanging in the air", "[destruction][rubble]") {
    Yard yard;
    yard.Floor(96, -8, 0);
    const auto plate = [](f32 y) {
        std::vector<RubbleSimulation::Obstacle> v(1);
        v[0].size = {120, 10, 120};
        v[0].position = {-60.0f, y, -60.0f};
        return v;
    };
    yard.rubble.SetObstacles(plate(20.0f));
    std::vector<Grain> grains;
    for (u32 i = 0; i < RubbleSimulation::kMaxHeld + 2'000; ++i) {
        Grain g;
        g.position = {static_cast<f32>(i % 100) - 49.5f, 32.0f + static_cast<f32>(i / 10'000), static_cast<f32>(i / 100 % 100) - 49.5f};
        g.size = {1, 1, 1};
        g.material = voxel::materials::Brick;
        grains.push_back(g);
    }
    yard.rubble.Add(grains);
    for (int i = 0; i < 240; ++i) {
        yard.Step();
    }
    CHECK(yard.rubble.GetStats().held <= RubbleSimulation::kMaxHeld);
    CHECK(yard.rubble.Grains().size() <= RubbleSimulation::kMaxHeld);
}

TEST_CASE("Rubble bench: 40,000 grains", "[.bench][rubble]") {
    Yard yard;
    yard.Floor(300, -8, 0);
    const voxel::DetachedCluster ball = Ball(120, voxel::materials::Stone);
    auto t = std::chrono::steady_clock::now();
    const auto ms = [&] { return std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - t).count(); };
    const auto grains = GrainsOf(ball, {-60.0f, 5.0f, -60.0f}, 24.0f, 150.0f);
    WARN("broke " << ball.voxelCount << " voxels into " << grains.size() << " grains in " << ms() << " ms");
    yard.rubble.Add(grains);
    f64 worst = 0.0, total = 0.0;
    i32 n = 0;
    for (; n < 900 && !yard.rubble.Grains().empty(); ++n) {
        t = std::chrono::steady_clock::now();
        yard.rubble.Step(1.0f / 60.0f, false);
        const f64 took = ms();
        worst = std::max(worst, took);
        total += took;
        yard.Step();
    }
    WARN(n << " double steps, " << total / n << " ms on average, at most " << worst << " ms; left " << yard.rubble.Grains().size()
           << ", placed " << yard.placed);
}
