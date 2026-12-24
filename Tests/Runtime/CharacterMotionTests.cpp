#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "Runtime/CharacterMotion.h"

using namespace nova;
using Catch::Approx;
using State = CharacterMotion::State;

namespace {

CharacterSurroundings Ground(std::function<i32(i32, i32)> height) { // height = first free voxel
    return {.solid = [height](i32 x, i32 y, i32 z) { return y < height(x, z); }};
}
void Run(CharacterMotion& c, f64 seconds, const CharacterInput& input, const CharacterSurroundings& world) {
    for (f64 t = 0; t < seconds; t += 0.01) {
        c.Update(0.01, input, world);
    }
}

} // namespace

TEST_CASE("A character falls onto the ground, stands and runs", "[runtime][character]") {
    const auto world = Ground([](i32, i32) { return 0; });
    CharacterMotion c;
    c.Place({0, 50, 0});
    Run(c, 1.0, {}, world);
    CHECK(c.CurrentState() == State::Ground);
    CHECK(c.Feet()[1] == 0.0);
    Run(c, 2.0, {.moveZ = 1.0}, world);
    CHECK(c.CurrentState() == State::Ground);
    CHECK(c.Feet()[2] == Approx(2.0 * 4.4 * 40.0).epsilon(0.08));
    const f64 z = c.Feet()[2];
    Run(c, 1.0, {}, world);
    CHECK(c.Velocity()[2] == Approx(0.0).margin(0.1));
    CHECK(c.Feet()[2] - z < 25.0);
}

TEST_CASE("A character walks stairs up and down but stops at a wall", "[runtime][character]") {
    // 15 cm steps, 25 cm deep, up to 1.5 m, then a high wall.
    const auto world = Ground([](i32, i32 z) { return z < 40 ? 0 : z >= 300 ? 400 : std::min((z - 40) / 10 * 6 + 6, 60); });
    CharacterMotion c;
    c.Place({0, 0, 0});
    Run(c, 3.0, {.moveZ = 1.0}, world);
    CHECK(c.Feet()[1] == 60.0);
    CHECK(c.Feet()[2] == Approx(300.0 - CharacterMotion::kHalfWidth));
    bool flew = false;
    for (int i = 0; i < 300; ++i) {
        c.Update(0.01, {.moveZ = -0.6}, world);
        flew |= c.CurrentState() == State::Air;
    }
    CHECK(c.Feet()[1] == 0.0);
    CHECK_FALSE(flew);
}

TEST_CASE("A character does not fit under a low ceiling and never enters solid voxels", "[runtime][character]") {
    CharacterSurroundings world;
    world.solid = [](i32 x, i32 y, i32 z) { return y < 0 || (z > 50 && y >= 60) || (x > 30 && y < 25) || (x + z) % 37 == 0 && y < 6; };
    CharacterMotion c;
    c.Place({0, 6, 0});
    u32 seed = 1;
    for (int i = 0; i < 2000; ++i) {
        seed = seed * 1664525 + 1013904223;
        const f64 a = (seed >> 8) % 628 / 100.0;
        c.Update(0.02, {.moveX = std::cos(a / 4 + i / 200), .moveZ = std::sin(a), .sprint = (i / 50) % 2 == 0, .jump = i % 40 < 5}, world);
        REQUIRE(CharacterMotion::Fits(c.Feet(), world));
        REQUIRE(c.Feet()[2] < 51.0);
    }
}

TEST_CASE("A character jumps, and climbs a ledge it faces but not a high wall", "[runtime][character]") {
    const auto flat = Ground([](i32, i32) { return 0; });
    CharacterMotion c;
    c.Place({0, 0, 0});
    Run(c, 0.1, {}, flat);
    f64 top = 0;
    for (int i = 0; i < 100; ++i) {
        c.Update(0.01, {.jump = true}, flat); // held: jumps once
        top = std::max(top, c.Feet()[1]);
    }
    CHECK(top == Approx(37.0).margin(3.0));
    CHECK(c.CurrentState() == State::Ground);
    for (const i32 height : {50, 120}) {
        const auto ledge = Ground([height](i32, i32 z) { return z >= 40 ? height : 0; });
        c.Place({0, 0, 20});
        Run(c, 0.2, {}, ledge);
        Run(c, 1.5, {.moveZ = 1.0, .jump = true}, ledge);
        CHECK(c.Feet()[1] == (height == 50 ? 50.0 : 0.0));
    }
}

TEST_CASE("A character swims with its head above water and climbs out onto a quay", "[runtime][character]") {
    auto world = Ground([](i32, i32 z) { return z >= 200 ? 40 : -90; }); // quay 1 m above the water
    world.waterSurface = [](f64, f64 y, f64 z) { return z < 200 && y < 40 ? std::optional(0.0f) : std::nullopt; };
    CharacterMotion c;
    c.Place({0, 30, 0});
    Run(c, 4.0, {}, world);
    CHECK(c.CurrentState() == State::Swimming);
    CHECK(c.Feet()[1] == Approx(-57.0).margin(1.5));
    Run(c, 4.0, {.moveZ = 1.0}, world);
    CHECK(c.Feet()[2] == Approx(193.0));
    CHECK(c.CurrentState() == State::Swimming);
    Run(c, 2.0, {.moveZ = 1.0, .jump = true}, world);
    CHECK(c.Feet()[1] == 40.0);
    CHECK(c.Feet()[2] > 205.0);
}

TEST_CASE("A character stands on loose objects, is carried by them and is stopped by them", "[runtime][character]") {
    auto world = Ground([](i32, i32) { return 0; });
    // A box: x -20..20, y 20..30, z 60..100.
    world.objectDistance = [](const voxel::VoxelSpacePoint& p, const voxel::VoxelSpacePoint& d, f64 reach) -> std::optional<f64> {
        f64 low = 0, high = reach;
        const f64 a[3] = {-20, 20, 60}, b[3] = {20, 30, 100};
        for (size_t i = 0; i < 3; ++i) {
            if (d[i] == 0.0) {
                if (p[i] < a[i] || p[i] > b[i]) {
                    return std::nullopt;
                }
                continue;
            }
            const f64 t0 = (a[i] - p[i]) / d[i], t1 = (b[i] - p[i]) / d[i];
            low = std::max(low, std::min(t0, t1));
            high = std::min(high, std::max(t0, t1));
        }
        return low <= high ? std::optional(low) : std::nullopt;
    };
    CharacterMotion c;
    c.Place({0, 60, 80});
    Run(c, 1.0, {}, world);
    CHECK(c.OnObject());
    CHECK(c.Feet()[1] == Approx(30.0));
    c.SetCarrier({40.0, 0.0, 0.0});
    Run(c, 0.25, {}, world);
    CHECK(c.Feet()[0] == Approx(10.0).margin(1.0));

    world.objectDistance = [f = world.objectDistance](const voxel::VoxelSpacePoint& p, const voxel::VoxelSpacePoint& d, f64 reach) {
        return f({p[0], p[1] - 20.0, p[2]}, d, reach); // now 40..50 high
    };
    c.Place({0, 0, 20});
    Run(c, 2.0, {.moveZ = 1.0}, world);
    CHECK(c.Feet()[2] == Approx(53.0).margin(8.0));
}
