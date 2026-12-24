#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>

#include "Jobs/ParallelTeam.h"
#include "Voxel/Materials.h"
#include "Voxel/VoxelWorld.h"
#include "Water/WaterMesher.h"
#include "Water/WaterSimulation.h"

using namespace nova;
using namespace nova::voxel;
using namespace nova::water;

namespace {

void Fill(VoxelWorld& world, VoxelCoord min, VoxelCoord max, MaterialId m) {
    world.EditBox(min, max, true, [m](VoxelCoord, Voxel) { return Voxel{m}; });
}

// A closed concrete basin: floor at y = 0, inner area x,z in [1, 9), walls up to y = 10.
VoxelWorld Basin() {
    VoxelWorld world;
    constexpr MaterialId c = materials::Concrete;
    Fill(world, {0, -1, 0}, {10, 0, 10}, c);  // floor
    Fill(world, {0, 0, 0}, {10, 10, 1}, c);   // walls
    Fill(world, {0, 0, 9}, {10, 10, 10}, c);
    Fill(world, {0, 0, 0}, {1, 10, 10}, c);
    Fill(world, {9, 0, 0}, {10, 10, 10}, c);
    return world;
}

void Run(WaterSimulation& water, int steps) {
    for (int i = 0; i < steps; ++i) {
        water.Step();
    }
}

// Height of the water surface in a column, in voxels above y = y0 (fraction of the top cell).
f64 SurfaceHeight(const WaterSimulation& water, i32 x, i32 z, i32 y0, i32 y1) {
    f64 h = 0.0;
    for (i32 y = y0; y < y1; ++y) {
        h += static_cast<f64>(std::min<u32>(water.Level({x, y, z}), kFull)) / kFull;
    }
    return h;
}

} // namespace

TEST_CASE("Water falls to the floor", "[water]") {
    VoxelWorld world = Basin();
    WaterSimulation water(world, nullptr);
    water.AddWater({4, 8, 4}, kFull);
    Run(water, 20);
    CHECK(water.Level({4, 8, 4}) == 0);
    CHECK(water.TotalWater() <= kFull);
    u32 atFloor = 0;
    for (int z = 1; z < 9; ++z)
        for (int x = 1; x < 9; ++x) atFloor += water.Level({x, 0, z});
    CHECK(atFloor > 0);
}

TEST_CASE("A basin's water levels out and is conserved", "[water]") {
    VoxelWorld world = Basin();
    WaterSimulation water(world, nullptr);
    water.FillBox({1, 0, 1}, {3, 8, 3}, kFull); // a 2x8x2 column in one corner
    const u64 before = water.TotalWater();
    Run(water, 600);
    // 32 full cells over an 8x8 floor = a half-full layer everywhere.
    CHECK(water.TotalWater() <= before + before / 10000); // rounding
    CHECK(water.TotalWater() > before * 95 / 100);
    CHECK(water.Level({1, 1, 1}) == 0); // the column has collapsed
    const int corner = water.Level({1, 0, 1});
    const int farCorner = water.Level({8, 0, 8});
    CHECK(farCorner > static_cast<int>(kFull / 4));
    CHECK(std::abs(corner - farCorner) < static_cast<int>(kFull / 12)); // level surface
    CHECK(water.AwakeTileCount() == 0);                                 // settled
}

TEST_CASE("A full tank stays still", "[water]") {
    VoxelWorld world = Basin();
    WaterSimulation water(world, nullptr);
    water.FillBox({1, 0, 1}, {9, 8, 9}, kFull);
    const u64 before = water.TotalWater();
    CHECK(before == 8u * 8u * 8u * kFull);
    Run(water, 8);
    CHECK(water.TotalWater() == before);
    CHECK(water.Level({4, 7, 4}) == kFull);
}

TEST_CASE("A hole low in a full tank drains it from the top", "[water]") {
    VoxelWorld world = Basin();
    Fill(world, {-30, -3, -30}, {40, -2, 40}, materials::Stone); // wide ground two voxels lower
    WaterSimulation water(world, nullptr);
    water.FillBox({1, 0, 1}, {9, 8, 9}, kFull);
    const u64 before = water.TotalWater();
    world.SetVoxel({0, 0, 4}, kAir); // hole at the bottom of the -X wall
    Run(water, 30); // early: the top must go first, the bottom stays full
    // The tank is fed from its surface: the top layer has gone down, the bottom is still full.
    u64 top = 0;
    for (int z = 1; z < 9; ++z)
        for (int x = 1; x < 9; ++x) top += water.Level({x, 7, z});
    CHECK(top < 64u * kFull * 3 / 4);
    CHECK(water.Level({4, 1, 4}) == kFull);
    CHECK(water.TotalWater() <= before + before / 10000); // rounding // never created
}

TEST_CASE("Connected vessels level out (U-tube)", "[water]") {
    // Two 3x3 shafts, 20 voxels deep, joined by a channel along the bottom. Water poured into
    // the left shaft must rise in the right one until both surfaces are at the same height.
    VoxelWorld world;
    Fill(world, {0, -1, 0}, {16, 22, 5}, materials::Concrete);
    Fill(world, {1, 1, 1}, {4, 22, 4}, kAirMaterial);    // left shaft x 1..3
    Fill(world, {12, 1, 1}, {15, 22, 4}, kAirMaterial);  // right shaft x 12..14
    Fill(world, {1, 0, 1}, {15, 2, 4}, kAirMaterial);    // channel y 0..1 joining them
    WaterSimulation water(world, nullptr);
    water.FillBox({1, 0, 1}, {4, 20, 4}, kFull);          // fill the left shaft (and its channel part)

    Run(water, 6000);
    const f64 left = SurfaceHeight(water, 2, 2, 0, 22);
    const f64 right = SurfaceHeight(water, 13, 2, 0, 22);
    INFO("left surface " << left << " voxels, right surface " << right << " voxels");
    CHECK(right > 5.0);                       // the water rose on the far side
    CHECK(std::abs(left - right) < 1.0);      // both sides within 2.5 cm
}

TEST_CASE("Water pours out through a hole in a wall", "[water]") {
    VoxelWorld world = Basin();
    Fill(world, {-20, -2, -20}, {30, -1, 30}, materials::Stone); // ground outside, one voxel lower
    WaterSimulation water(world, nullptr);
    water.FillBox({1, 0, 1}, {9, 5, 9}, kFull);
    Run(water, 50);
    CHECK(water.Level({-2, -1, 4}) == 0); // nothing outside yet

    world.SetVoxel({0, 0, 4}, kAir); // knock a hole in the -X wall
    Run(water, 200);
    u32 outside = 0;
    for (int z = 0; z < 10; ++z)
        for (int x = -10; x < 0; ++x) outside += water.Level({x, -1, z});
    CHECK(outside > 0);
}

TEST_CASE("Unknown chunks block water like walls", "[water]") {
    VoxelWorld world;
    Fill(world, {-40, -2, -40}, {40, -1, 40}, materials::Stone); // ground spanning chunks -2..1
    WaterSimulation water(world, [](ChunkCoord c) { return c.x >= 0; });
    water.FillBox({0, -1, 0}, {2, 0, 2}, kFull);
    Run(water, 200);
    CHECK(water.Level({-1, -1, 0}) == 0); // chunk x = -1 is unknown
}

TEST_CASE("Water mesh is one smooth surface without sides against walls", "[water][mesh]") {
    VoxelWorld world = Basin();
    WaterSimulation water(world, nullptr);
    water.FillBox({1, 0, 1}, {9, 1, 9}, kFull / 2); // half-full single layer
    WaterMeshData mesh;
    MeshWaterTile(water, {0, 0, 0}, {}, 100000, mesh);
    CHECK(mesh.QuadCount() == 64);
    CHECK(mesh.boundsMin[1] > 0.49f);
    CHECK(mesh.boundsMax[1] < 0.51f);
    MeshWaterTile(water, {5, 0, 5}, {}, 100000, mesh); // nothing there
    CHECK(mesh.IsEmpty());
}

TEST_CASE("A wave has no cracks: neighbouring columns share their corner heights", "[water][mesh]") {
    VoxelWorld world = Basin();
    WaterSimulation water(world, nullptr);
    water.FillBox({1, 0, 1}, {9, 3, 9}, kFull);
    water.FillBox({1, 3, 1}, {4, 5, 9}, kFull); // higher on one side
    Run(water, 5);
    WaterMeshData mesh;
    MeshWaterTile(water, {0, 0, 0}, {}, 100000, mesh);
    std::map<std::pair<f32, f32>, std::pair<f32, f32>> range; // corner -> lowest, highest
    for (const auto& v : mesh.vertices) {
        if (v.packed >> 30 != 0) continue;
        const auto [it, isNew] = range.try_emplace({v.x, v.z}, v.y, v.y);
        it->second = {std::min(it->second.first, v.y), std::max(it->second.second, v.y)};
    }
    REQUIRE(range.size() == 81);
    for (const auto& [corner, r] : range) {
        CHECK(r.second - r.first < 0.001f);
    }
}
TEST_CASE("A falling block of water falls straight down, it does not spread in mid-air", "[water]") {
    // Regression: processing active cells in arbitrary order let upper cells of a falling body
    // spread sideways (the cell below was still full), so water fanned out in the air.
    VoxelWorld world;
    Fill(world, {-40, -1, -40}, {40, 0, 40}, materials::Stone); // floor at y = 0
    WaterSimulation water(world, nullptr);
    water.FillBox({0, 30, 0}, {4, 38, 4}, kFull); // a 4x8x4 block high in the air
    for (int step = 0; step < 12; ++step) {
        water.Step();
        for (int y = 2; y < 40; ++y)
            for (int z = -10; z < 14; ++z)
                for (int x = -10; x < 14; ++x)
                    if (water.Level({x, y, z}) > 0) {
                        INFO("step " << step << ": water at (" << x << ", " << y << ", " << z << ")");
                        REQUIRE((x >= 0 && x < 4 && z >= 0 && z < 4)); // still above its footprint
                    }
    }
}

TEST_CASE("Water poured onto a slope runs down it and collects at the bottom", "[water]") {
    // A staircase descending in +x, a basin at the bottom: all the water ends up in the basin.
    VoxelWorld world;
    for (int step = 0; step < 8; ++step) {
        Fill(world, {step * 4, -1, 0}, {step * 4 + 4, 16 - step * 2, 6}, materials::Stone);
    }
    Fill(world, {32, -1, 0}, {44, 0, 6}, materials::Stone);  // basin floor
    Fill(world, {44, -1, 0}, {45, 6, 6}, materials::Stone);  // basin far wall
    Fill(world, {-1, -1, -1}, {0, 20, 7}, materials::Stone); // back wall behind the top step
    Fill(world, {0, -1, -1}, {45, 20, 0}, materials::Stone); // side walls
    Fill(world, {0, -1, 6}, {45, 20, 7}, materials::Stone);
    WaterSimulation water(world, nullptr);
    water.FillBox({0, 16, 1}, {4, 28, 5}, kFull); // on the top step
    const u64 before = water.TotalWater();
    Run(water, 1500);
    u64 inBasin = 0;
    for (int y = 0; y < 6; ++y)
        for (int z = 0; z < 6; ++z)
            for (int x = 32; x < 44; ++x) inBasin += water.Level({x, y, z});
    INFO("basin holds " << inBasin << " of " << before);
    CHECK(inBasin > before * 6 / 10); // most of it (thin films left on the 8 steps evaporate)
    CHECK(water.TotalWater() <= before + before / 10000); // rounding
}

TEST_CASE("A holed tank keeps draining down to the hole", "[water]") {
    // Regression: a bounded pressure pass once moved so little water that a holed tank hardly
    // drained. With the hole at floor level, the whole tank must empty out within a few seconds.
    VoxelWorld world = Basin();
    Fill(world, {-30, -3, -30}, {40, -2, 40}, materials::Stone);
    WaterSimulation water(world, nullptr);
    water.FillBox({1, 0, 1}, {9, 8, 9}, kFull);
    world.SetVoxel({0, 0, 4}, kAir); // one-voxel hole at the bottom of the -X wall
    Run(water, 900); // 15 s: v = sqrt(2 g h) through one voxel, 79 cells/s at first
    u64 inside = 0;
    for (int y = 0; y < 10; ++y)
        for (int z = 1; z < 9; ++z)
            for (int x = 1; x < 9; ++x) inside += water.Level({x, y, z});
    INFO("left in the tank: " << inside / kFull << " of 512 cells");
    CHECK(inside < 64u * kFull); // at most about one layer left
}

TEST_CASE("Water left without its tank falls down, even when only part of it is processed per step", "[water]") {
    // Regression (reported from the game): with several holes, or the whole tank gone, the water
    // hung in the air. Each step only had time for some of the moving cells, always the lowest
    // ones, so the upper ones never got their turn.
    VoxelWorld world;
    Fill(world, {-40, -1, -40}, {64, 0, 64}, materials::Stone); // ground, nothing else
    WaterSimulation water(world, nullptr);
    water.FillBox({0, 20, 0}, {24, 44, 24}, kFull); // 13,824 cells floating 0.5 m above the ground
    for (int step = 0; step < 900; ++step) {
        water.Step(); // a small budget
    }
    u64 inAir = 0;
    for (int y = 20; y < 44; ++y)
        for (int z = 0; z < 24; ++z)
            for (int x = 0; x < 24; ++x) inAir += water.Level({x, y, z});
    INFO("still in the air: " << inAir / kFull << " of 13824 cells");
    CHECK(inAir == 0);
}

namespace {

// The demo scene's tank (its size, on a ground 3 voxels below its floor), full of water.
constexpr VoxelCoord kTankMin{0, 0, 0};
constexpr VoxelCoord kTankMax{64, 44, 60};
constexpr i32 kTankWall = 4;

VoxelWorld BigTank() {
    VoxelWorld world;
    Fill(world, {-128, -32, -128}, {192, -4, 192}, materials::Stone); // ground
    Fill(world, {-kTankWall, -4, -kTankWall}, {64 + kTankWall, 46, 60 + kTankWall}, materials::Concrete);
    Fill(world, kTankMin, {64, 46, 60}, kAirMaterial);
    return world;
}

u64 WaterIn(const WaterSimulation& water, VoxelCoord lo, VoxelCoord hi) {
    u64 sum = 0;
    for (i32 y = lo.y; y < hi.y; ++y)
        for (i32 z = lo.z; z < hi.z; ++z)
            for (i32 x = lo.x; x < hi.x; ++x) sum += water.Level({x, y, z});
    return sum / kFull;
}

} // namespace

TEST_CASE("Water tank timeline", "[.bench][waterbench]") {
    jobs::JobSystem jobSystem(5);
    for (int scenario = 0; scenario < 2; ++scenario) {
        VoxelWorld world = BigTank();
        WaterSimulation water(world, nullptr);
        water.FillBox(kTankMin, kTankMax, kFull);
        Run(water, 3);
        if (scenario == 0) {
            Fill(world, {-4, 4, 10}, {0, 16, 22}, kAirMaterial);   // -X wall, low
            Fill(world, {-4, 24, 36}, {0, 36, 48}, kAirMaterial);  // -X wall, high
            Fill(world, {64, 8, 30}, {68, 20, 42}, kAirMaterial);  // +X wall
            Fill(world, {20, 2, 60}, {34, 14, 64}, kAirMaterial);  // +Z wall
        } else {
            Fill(world, {-4, -4, -4}, {68, 46, 64}, kAirMaterial); // the whole tank
        }
        f64 ms = 0, worst = 0;
        for (int step = 1; step <= 600; ++step) {
            water.PrepareStep();
            jobs::ParallelTeam team(jobSystem, 4);
            const WaterStepStats s = water.RunStep([&](u32 n, const std::function<void(u32)>& f) { team.For(n, f); });
            ms += s.milliseconds;
            worst = std::max(worst, s.milliseconds);
            if (step % 60 == 0) {
                printf("scenario %d t=%2ds in tank box %6llu above y=22 %6llu total %7.0f | %.2f ms/step (worst %.2f), %u columns, "
                       "%u droplets, %u tiles awake, %u substeps\n",
                       scenario, step / 60, WaterIn(water, kTankMin, kTankMax), WaterIn(water, {0, 22, 0}, kTankMax),
                       static_cast<f64>(water.TotalWater()) / kFull, ms / 60, worst, s.columns, s.droplets, s.tilesAwake, s.substeps);
                ms = worst = 0;
            }
        }
    }
}
TEST_CASE("A tank with holes at several heights drains down to the lowest one", "[water]") {
    // Regression (reported from the game): with several holes the water stayed in the tank. It only
    // left over the bottom edge of a hole; now it leaves through the whole opening, faster the
    // deeper the hole is under the surface.
    VoxelWorld world;
    Fill(world, {-48, -8, -48}, {72, -4, 72}, materials::Stone); // ground, 4 voxels below the floor
    Fill(world, {-2, -4, -2}, {26, 24, 26}, materials::Concrete);
    Fill(world, {0, 0, 0}, {24, 24, 24}, kAirMaterial);
    WaterSimulation water(world, nullptr);
    water.FillBox({0, 0, 0}, {24, 20, 24}, kFull); // 11,520 cells
    Run(water, 3);
    Fill(world, {-2, 3, 4}, {0, 8, 10}, kAirMaterial);    // -X wall, low
    Fill(world, {24, 6, 12}, {26, 12, 18}, kAirMaterial); // +X wall, middle
    Fill(world, {8, 11, 24}, {14, 16, 26}, kAirMaterial); // +Z wall, high
    const u64 before = water.TotalWater();
    // No WakeBox: the step itself must notice that the world changed.
    for (int step = 0; step < 300; ++step) { // 5 s
        water.Step();
    }
    const u64 aboveLowestHole = WaterIn(water, {0, 4, 0}, {24, 24, 24});
    INFO(aboveLowestHole << " cells still above the lowest hole");
    CHECK(aboveLowestHole < 300);                                        // about half a layer
    CHECK(WaterIn(water, {0, 0, 0}, {24, 3, 24}) > 24 * 24 * 3 * 9 / 10); // below it nothing leaves
    CHECK(water.TotalWater() <= before + before / 10000); // rounding
}

TEST_CASE("Preparing and running a step separately never reads the world while running", "[water]") {
    VoxelWorld world = Basin();
    WaterSimulation water(world, nullptr);
    water.FillBox({1, 0, 1}, {9, 8, 9}, kFull);
    const u64 before = water.TotalWater();
    water.PrepareStep();
    Fill(world, {0, 0, 0}, {1, 8, 10}, kAirMaterial); // the wall goes while a step "runs elsewhere"
    water.RunStep();
    CHECK(water.TotalWater() == before);
    CHECK(water.Parcels().empty()); // the running step still sees the wall
    CHECK(water.Level({0, 0, 4}) == 0);
    water.PrepareStep(); // now it notices
    for (int i = 0; i < 4; ++i) water.RunStep();
    CHECK(water.Level({0, 0, 4}) > 0);
}

TEST_CASE("Water shoots out of a hole as a jet, further the deeper the hole is", "[water]") {
    // A tall tank on a pedestal with two holes on opposite sides: Torricelli, v = sqrt(2 g h).
    VoxelWorld world;
    Fill(world, {-96, -1, -20}, {128, 0, 60}, materials::Stone);
    Fill(world, {-2, 0, -2}, {34, 70, 34}, materials::Concrete);
    Fill(world, {0, 20, 0}, {32, 70, 32}, kAirMaterial);
    WaterSimulation water(world, nullptr);
    water.FillBox({0, 20, 0}, {32, 68, 32}, kFull);
    Fill(world, {-2, 24, 12}, {0, 30, 18}, kAirMaterial); // 38..44 voxels under the surface, 24 above the ground
    const u64 before = water.TotalWater();
    f32 furthest = 0.0f, fastest = 0.0f;
    size_t most = 0;
    for (int i = 0; i < 90; ++i) {
        water.Step();
        most = std::max(most, water.Parcels().size());
        for (const auto& p : water.Parcels()) {
            furthest = std::max(furthest, -2.0f - p.position[0]);
            fastest = std::max(fastest, -p.velocity[0]);
        }
    }
    const f32 torricelli = std::sqrt(2.0f * 392.4f * 44.0f); // voxels per second, at the bottom of the hole
    INFO("jet reached " << furthest << " voxels, " << fastest << " voxels/s of " << torricelli << ", " << most << " parcels");
    CHECK(furthest > 25.0f);
    CHECK(fastest > torricelli * 0.7f);
    CHECK(fastest < torricelli * 1.1f);
    CHECK(water.TotalWater() > before * 995 / 1000);
    CHECK(water.TotalWater() <= before + before / 10000);
}

TEST_CASE("Blasting around in water keeps all of it", "[water]") {
    // Random damage and building in and around a tank: water is moved, never lost, created or left hanging.
    VoxelWorld world;
    Fill(world, {-64, -12, -64}, {96, 12, 96}, materials::Stone); // a wide pit
    Fill(world, {-60, 0, -60}, {92, 12, 92}, kAirMaterial);
    Fill(world, {-4, 0, -4}, {36, 30, 36}, materials::Concrete);
    Fill(world, {0, 4, 0}, {32, 30, 32}, kAirMaterial);
    WaterSimulation water(world, nullptr);
    water.FillBox({0, 4, 0}, {32, 28, 32}, kFull);
    const u64 before = water.TotalWater();
    u32 seed = 12345;
    auto random = [&](i32 lo, i32 hi) {
        seed = seed * 1664525u + 1013904223u;
        return lo + static_cast<i32>((seed >> 8) % static_cast<u32>(hi - lo));
    };
    for (int event = 0; event < 40; ++event) {
        const VoxelCoord c{random(-8, 36), random(-6, 26), random(-8, 36)};
        const i32 r = random(2, 7);
        Fill(world, {c.x - r, std::max(c.y - r, -11), c.z - r}, {c.x + r, c.y + r, c.z + r},
             event % 4 == 3 ? materials::Concrete : kAirMaterial);
        Run(water, 6);
        const u64 now = water.TotalWater();
        INFO("event " << event << ": " << now / kFull << " of " << before / kFull);
        REQUIRE(now <= before + before / 5000);
        REQUIRE(now > before * 97 / 100); // a little is buried or dries as a film
    }
    Run(water, 600);
    for (const WaterSimulation::Tile* tile : {water.FindTile({0, 0, 0}), water.FindTile({-1, 0, 0})}) {
        REQUIRE(tile != nullptr);
        for (const auto& s : tile->spans) {
            REQUIRE((s.depth <= 0.0f || s.base == s.floor)); // everything lies on something
        }
    }
    CHECK(water.Parcels().empty());
}

TEST_CASE("Water never rises above the water that feeds it", "[water]") {
    // Regression: ragged blast holes have cramped columns; more water rushed in than fits, and the
    // pressure of the excess shot up spikes higher than the tank.
    VoxelWorld world = BigTank();
    WaterSimulation water(world, nullptr);
    water.FillBox(kTankMin, kTankMax, kFull); // surface at y = 44
    Run(water, 3);
    u32 seed = 7;
    for (int z = 15; z < 45; ++z)
        for (int y = 4; y < 32; ++y)
            for (int x = -4; x < 0; ++x) {
                seed = seed * 1664525u + 1013904223u;
                const int d2 = (z - 30) * (z - 30) + (y - 16) * (y - 16);
                if (d2 < 60 + static_cast<int>((seed >> 10) % 80)) world.SetVoxel({x, y, z}, kAir);
            }
    f32 outside = 0.0f, inside = 0.0f, later = 0.0f;
    for (int i = 0; i < 240; ++i) {
        water.Step();
        for (int tx = -4; tx < 6; ++tx)
            for (int tz = -4; tz < 6; ++tz) {
                const auto* t = water.FindTile({tx, 0, tz});
                if (!t) continue;
                for (size_t c = 0; c + 1 < t->start.size(); ++c)
                    for (u32 s = t->start[c]; s < t->start[c + 1]; ++s) {
                        if (t->spans[s].depth <= 0.0f) continue;
                        const i32 x = tx * 32 + static_cast<i32>(c % 32), z = tz * 32 + static_cast<i32>(c / 32);
                        const bool in = x >= 0 && x < 64 && z >= 0 && z < 60;
                        (in ? inside : outside) = std::max(in ? inside : outside, t->spans[s].Top());
                        if (!in && i > 90) later = std::max(later, t->spans[s].Top());
                    }
            }
    }
    INFO("highest water in the tank " << inside << ", outside " << outside);
    CHECK(inside < 48.0f);
    CHECK(outside < 44.0f); // the first splash
    CHECK(later <= 28.01f); // the top of the hole: its highest open voxel is y = 27
}

TEST_CASE("Blasting a tank that has long been calm throws no water into the air", "[water]") {
    // Regression: cramped pockets in the rubble took in more than could leave them, and the pressure of
    // the excess lifted the columns beside them to twice the height of the tank.
    const bool wholeTank = GENERATE(false, true);
    VoxelWorld world = BigTank();
    WaterSimulation water(world, nullptr);
    water.FillBox(kTankMin, kTankMax, kFull); // surface at y = 44
    Run(water, 120);
    REQUIRE(water.AwakeTileCount() == 0);
    const f64 before = static_cast<f64>(water.TotalWater());
    u32 seed = 7;
    auto blast = [&](int cx, int cy, int cz, int r) {
        for (int z = cz - r; z <= cz + r; ++z)
            for (int y = std::max(-30, cy - r); y <= cy + r; ++y)
                for (int x = cx - r; x <= cx + r; ++x) {
                    seed = seed * 1664525u + 1013904223u;
                    const f32 d2 = static_cast<f32>((x - cx) * (x - cx) + (y - cy) * (y - cy) + (z - cz) * (z - cz));
                    if (1.0f - d2 / static_cast<f32>(r * r) + static_cast<f32>((seed >> 10) % 100) * 0.003f > 0.35f) {
                        world.SetVoxel({x, y, z}, kAir);
                    }
                }
    };
    if (wholeTank) {
        blast(30, 10, 30, 60);
    } else {
        blast(-2, 18, 30, 12);
        blast(30, 8, -2, 12);
    }
    f32 highest = -1e9f;
    for (int i = 0; i < 90; ++i) {
        water.Step();
        for (int tx = -4; tx < 6; ++tx)
            for (int tz = -4; tz < 6; ++tz)
                if (const auto* t = water.FindTile({tx, 0, tz}))
                    for (const auto& s : t->spans)
                        if (s.depth > 0.0f) highest = std::max(highest, s.Top());
    }
    CHECK(highest < 46.0f);
    CHECK(static_cast<f64>(water.TotalWater()) > before * 0.99);
    CHECK(static_cast<f64>(water.TotalWater()) < before * 1.001);
}

namespace {
// A hillside with voxel terraces and bumps, and a high tank with a hole above it.
VoxelWorld HillTank() {
    VoxelWorld world;
    for (int z = -96; z < 96; ++z)
        for (int x = -128; x < 64; ++x) {
            const f32 h = 0.22f * static_cast<f32>(x) + 3.0f * std::sin(static_cast<f32>(z) * 0.09f) + 2.0f * std::sin(static_cast<f32>(x) * 0.13f + static_cast<f32>(z) * 0.05f);
            const int top = std::min(0, static_cast<int>(std::floor(h)));
            Fill(world, {x, top - 6, z}, {x + 1, top, z + 1}, materials::Stone);
        }
    Fill(world, {0, -2, -4}, {48, 60, 44}, materials::Concrete);
    Fill(world, {4, 2, 0}, {44, 60, 40}, kAirMaterial);
    return world;
}
}
TEST_CASE("Water shot onto a hillside spreads out instead of standing up as walls", "[water]") {
    VoxelWorld world = HillTank();
    WaterSimulation water(world, nullptr);
    water.FillBox({4, 2, 0}, {44, 58, 40}, kFull);
    Run(water, 120);
    Fill(world, {0, 22, 14}, {4, 34, 26}, kAirMaterial);
    // Regression: without breaking waves the jet pushed ragged walls of water, 12 voxels high, ahead of it.
    f32 sum = 0.0f;
    int samples = 0;
    for (int i = 0; i < 180; ++i) {
        water.Step();
        if (i < 70 || i % 5 != 0) continue;
        f32 deepest = 0, wall = 0; int wet = 0;
        for (int tx = -5; tx < 0; ++tx) for (int tz = -4; tz < 4; ++tz) {
            const auto* t = water.FindTile({tx, 0, tz});
            if (!t) continue;
            for (int set = 0; set < 2; ++set) for (const auto& f : t->faces[set]) {
                const auto& a = t->spans[f.a]; const auto& b = t->spans[f.b];
                if (a.depth <= 0 || b.depth <= 0 || a.Airborne() || b.Airborne()) continue;
                const f32 step = std::abs(a.Top() - b.Top()) - std::abs(a.floor - b.floor);
                wall = std::max(wall, step);
            }
            for (const auto& s : t->spans) if (s.depth > 0) { ++wet; deepest = std::max(deepest, s.depth); }
        }
        sum += wall;
        ++samples;
        CHECK(wet > 1000);
        CHECK(deepest < 20.0f);
    }
    INFO("average height of the steepest step " << sum / static_cast<f32>(samples));
    CHECK(sum / static_cast<f32>(samples) < 7.0f);
}

TEST_CASE("Poured water falls as a jet and spreads, it does not pile up", "[water]") {
    // Regression: pouring filled a whole ball every frame, and the water stood in a tower above it.
    const f64 height = GENERATE(8.0, 80.0); // the tool pours just above the ground it is aimed at
    const int callsPerStep = GENERATE(1, 3); // the frame rate makes no difference
    VoxelWorld world;
    Fill(world, {-96, -4, -96}, {96, 0, 96}, materials::Stone);
    WaterSimulation water(world, nullptr);
    f32 highest = 0.0f;
    for (int i = 0; i < 180; ++i) {
        water.PrepareBox({-7, static_cast<i32>(height) - 1, -7}, {8, static_cast<i32>(height) + 1, 8});
        for (int c = 0; c < callsPerStep; ++c) {
            water.PourPrepared({0.5, height, 0.5}, 6.0, 1.0 / 60.0 / callsPerStep);
        }
        water.Step();
        for (i32 tx = -3; tx < 3; ++tx)
            for (i32 tz = -3; tz < 3; ++tz)
                if (const auto* t = water.FindTile({tx, 0, tz}))
                    for (const auto& s : t->spans) highest = s.depth > 0.0f ? std::max(highest, s.Top()) : highest;
    }
    CHECK(highest < 20.0f);
    const f64 poured = static_cast<f64>(water.TotalWater()) / kFull;
    CHECK(std::abs(poured / (WaterSimulation::PourRate(6.0) * 3.0) - 1.0) < 0.02);
}

namespace {
// Ground up to y = 20 for z >= 0, a river bed at y = -30 for z < 0, the river's surface at y = 0.
constexpr RiverBox kRiver{-4000, -4000, 4000, 0, 0.0f};
VoxelWorld Bank() {
    VoxelWorld world;
    Fill(world, {-96, -40, -96}, {96, -30, 0}, materials::Stone);
    Fill(world, {-96, -40, 0}, {96, 20, 96}, materials::Stone);
    return world;
}
} // namespace

TEST_CASE("A still river costs nothing, however large", "[water][river]") {
    VoxelWorld world = Bank();
    WaterSimulation water(world, nullptr);
    water.SetRiver(kRiver);
    Run(water, 10);
    CHECK(water.TileCount() == 0);
    CHECK_FALSE(water.HasWork());
    WaterView view;
    view.SetRiver(kRiver);
    CHECK(view.SubmergedFraction(5.0, -10.0, -5.0) == 1.0f);
    CHECK(view.SubmergedFraction(5.0, 3.0, -5.0) == 0.0f);
    CHECK(view.SubmergedFraction(5.0, -10.0, 5.0) == 0.0f);
    CHECK(view.SurfaceAt(5.0, 8.0, -3000.0) == 0.0f);
}

TEST_CASE("The river fills a hole blasted into its bank, up to its own level", "[water][river]") {
    VoxelWorld world = Bank();
    WaterSimulation water(world, nullptr);
    water.SetRiver(kRiver);
    // A cellar behind the wall, then the wall goes.
    Fill(world, {-10, -20, 6}, {10, 10, 40}, kAirMaterial);
    water.NoteWorldChange({-10, -20, 6}, {10, 10, 40});
    Run(water, 60);
    CHECK(water.Level({0, -20, 20}) == 0);
    Fill(world, {-4, -12, 0}, {4, -4, 6}, kAirMaterial);
    water.NoteWorldChange({-4, -12, 0}, {4, -4, 6});
    f32 highest = -100.0f;
    for (int i = 0; i < 900; ++i) {
        water.Step();
        if (const auto* t = water.FindTile({0, 0, 0}))
            for (const auto& s : t->spans) highest = s.depth > 0.0f && !s.Airborne() ? std::max(highest, s.Top()) : highest;
    }
    const f64 surface = SurfaceHeight(water, 0, 30, -20, 10) - 20.0;
    CHECK(surface > -1.0);
    CHECK(surface < 1.0);
    CHECK(highest < 8.0f);
    CHECK(water.TileCount() < 60); // the river itself stays unloaded
    // It calms down and then costs nothing.
    for (int i = 0; i < 3000 && water.AwakeTileCount() > 0; ++i) water.Step();
    CHECK(water.AwakeTileCount() == 0);
}

TEST_CASE("A blasted river bed stays under water, and water poured into the river is gone", "[water][river]") {
    VoxelWorld world = Bank();
    WaterSimulation water(world, nullptr);
    water.SetRiver(kRiver);
    Fill(world, {-8, -36, -40}, {8, -30, -24}, kAirMaterial);
    water.NoteWorldChange({-8, -36, -40}, {8, -30, -24});
    Run(water, 5);
    CHECK(water.Level({0, -36, -32}) == kFull);
    water.PrepareBox({-6, 30, -38}, {6, 32, -26});
    for (int i = 0; i < 60; ++i) {
        water.PourPrepared({0.0, 30.0, -32.0}, 5.0, 1.0 / 60.0);
        water.Step();
    }
    Run(water, 900);
    CHECK(water.TotalWater() == 0);
    CHECK(water.TileCount() == 0);
}

// Prints a hash of all water after a wild scene: equal numbers from two builds mean equal behaviour.
TEST_CASE("Water fingerprint", "[.bench][waterhash]") {
    for (const bool river : {false, true}) {
        VoxelWorld world;
        Fill(world, {-160, -40, -160}, {160, 0, 160}, materials::Stone);
        for (i32 step = 0; step < 8; ++step) { // a slope
            Fill(world, {40 + step * 12, 0, -160}, {160, (step + 1) * 3, 160}, materials::Stone);
        }
        Fill(world, {-41, 0, -41}, {41, 60, 41}, materials::Concrete); // a tank
        Fill(world, {-38, 3, -38}, {38, 60, 38}, kAirMaterial);
        WaterSimulation water(world, {});
        if (river) {
            Fill(world, {-160, -38, -160}, {160, 0, -90}, kAirMaterial);
            water.SetRiver({.minX = -160, .minZ = -160, .maxX = 160, .maxZ = -90, .level = -1.0f});
        }
        water.FillBox({-38, 3, -38}, {38, 55, 38});
        for (int i = 0; i < 20; ++i) {
            water.Step();
        }
        Fill(world, {38, 4, -10}, {41, 24, 6}, kAirMaterial); // holes
        Fill(world, {-20, 10, -41}, {-8, 30, -38}, kAirMaterial);
        if (river) {
            Fill(world, {-60, -30, -90}, {60, 0, -60}, kAirMaterial); // the bank
            water.NoteWorldChange({-60, -30, -90}, {60, 0, -60});
        }
        f64 ms = 0.0;
        for (int i = 0; i < 240; ++i) {
            if (i == 120) {
                Fill(world, {-41, 0, 20}, {-20, 60, 41}, kAirMaterial); // a corner gone
            }
            ms += water.Step().milliseconds;
        }
        u64 hash = 14695981039346656037ull;
        u32 wet = 0;
        for (i32 z = -5; z < 5; ++z) {
            for (i32 x = -5; x < 5; ++x) {
                if (const auto* tile = water.FindTile({x, 0, z})) {
                    for (const auto& s : tile->spans) {
                        if (s.depth > 0.0f && !s.river) {
                            hash = (hash ^ std::bit_cast<u32>(s.depth) ^ (u64{std::bit_cast<u32>(s.base)} << 32)) * 1099511628211ull;
                            ++wet;
                        }
                    }
                }
            }
        }
        std::printf("fingerprint river %d: hash %016llx, wet %u, total %llu, droplets %zu, %.2f ms per step\n", river ? 1 : 0,
                    static_cast<unsigned long long>(hash), wet, static_cast<unsigned long long>(water.TotalWater()),
                    water.Parcels().size(), ms / 240.0);
    }
}
