// The looks at the whole world: what is left hanging is found, also when nobody hit anything.

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <thread>

#include "Core/Time.h"
#include "Jobs/JobSystem.h"
#include "Runtime/MassChecks.h"
#include "Voxel/Materials.h"
#include "Voxel/VoxelWorld.h"

using namespace nova;
using namespace nova::voxel;

namespace {

void Fill(VoxelWorld& world, VoxelCoord min, VoxelCoord max, MaterialId m) {
    world.EditBox(min, max, true, [m](VoxelCoord, Voxel) { return Voxel{m}; });
}

struct Site {
    VoxelWorld world;
    MaterialRegistry materials = MaterialRegistry::CreateDefault();
    jobs::JobSystem jobs{2};
    MassChecks checks{world, jobs};

    Site() { Fill(world, {-64, -32, -64}, {64, 0, 64}, materials::Stone); }

    MassChecks::Look* Wait(f64 seconds) {
        Stopwatch clock;
        while (clock.Elapsed() < seconds) {
            if (MassChecks::Look* look = checks.Update({.materials = &materials, .groundY = -16, .isKnown = [](ChunkCoord) { return true; }})) {
                return look;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return nullptr;
    }
};

} // namespace

TEST_CASE("Rubble that settled on something that is gone is found without another hit", "[runtime][support]") {
    Site site;
    REQUIRE(site.Wait(10.0) != nullptr); // the first look, after loading
    site.checks.Finish();
    REQUIRE(site.Wait(0.2) == nullptr);
    REQUIRE(site.checks.IsIdle());

    Fill(site.world, {3, 40, 3}, {5, 42, 5}, materials::Brick); // came to rest in the air
    site.checks.NoteFilled();
    REQUIRE_FALSE(site.checks.IsIdle());
    const MassChecks::Look* look = site.Wait(10.0);
    REQUIRE(look != nullptr);
    CHECK(look->crumbCount == 1);
    CHECK(look->crumbs.size() == 8);
    site.checks.Finish();
}
