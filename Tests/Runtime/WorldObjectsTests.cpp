#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <thread>

#include "Jobs/JobSystem.h"
#include "Runtime/ObjectSpec.h"
#include "Runtime/WorldObjects.h"
#include "Voxel/VoxelWorld.h"

using namespace nova;
using namespace nova::voxel;

namespace {

// Flat ground up to y = 0 (voxels), of stone, made when it is first needed.
struct Ground {
    MaterialRegistry materials = MaterialRegistry::CreateDefault();
    ObjectLibrary library{std::filesystem::path(NOVA_PROJECT_DIR) / "Models", materials};
    jobs::JobSystem jobs{4};
    VoxelWorld world;
    WorldObjects objects{library,
                         [](ChunkCoord c, std::vector<MaterialId>& buffer) {
                             if (c.y < 0) {
                                 std::ranges::fill(buffer, materials::Stone);
                             }
                         },
                         [](f64, f64) { return 0; }, -64};

    Ground() {
        objects.Start({.voxels = world, .jobs = jobs, .isLoaded = [](ChunkCoord c) { return std::abs(c.x) < 40 && std::abs(c.z) < 40 && c.y >= -2 && c.y < 30; },
                       .wasGenerated = [](ChunkCoord) { return false; }});
    }
    WorldObjects::Finished Settle() {
        WorldObjects::Finished last;
        for (int i = 0; i < 6000 && objects.IsBusy(); ++i) {
            library.Update();
            objects.Update(0.01);
            for (auto& f : objects.TakeFinished()) {
                last = f;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        CHECK_FALSE(objects.IsBusy());
        return last;
    }
    [[nodiscard]] u64 Above() const { // solid voxels over the ground
        u64 n = 0;
        world.ForEachChunk([&](ChunkCoord c, const Chunk& chunk) { n += c.y >= 0 ? chunk.SolidCount() : 0u; });
        return n;
    }
};

ObjectSpec Parsed(std::string_view text) {
    auto spec = ObjectSpec::Parse(text);
    REQUIRE(spec);
    return *spec;
}

} // namespace

TEST_CASE("Objects are read back from the text they write", "[objects]") {
    for (const char* text : {"model highway/lamp 1.000 2.500 -3.000 45.00 -10.00 5.00", "relief 1.000 0.000 2.000 0.00 0.00 0.00 20.000 15.000 1.000 4.000 9.000 7",
                             "road 1 0 0.000 2.500 0.000 5.000 3.000 -40.000"}) {
        CHECK(Parsed(text).Text() == text);
    }
}

TEST_CASE("Objects from strangers cannot leave the library or the world", "[objects]") {
    for (const char* text : {"", "model", "model ../../secret 0 0 0 0 0 0", "model C:/x 0 0 0 0 0 0", "model /x 0 0 0 0 0 0", "model a\\b 0 0 0 0 0 0",
                             "model a 0 0 0 0 0", "model a 0 0 nan 0 0 0", "model a 1e30 0 0 0 0 0", "road 1 1 0 0 0", "road 1 1 0 0 0 1 1",
                             "relief 0 0 0 0 0 0 1 1 1 1 1 -4", "house 1 2 3"}) {
        INFO(text);
        CHECK_FALSE(ObjectSpec::Parse(text));
    }
    std::string road = "road 1 1";
    for (int i = 0; i < 100; ++i) {
        road += " 1 2 3";
    }
    CHECK_FALSE(ObjectSpec::Parse(road));
    CHECK(Parsed("relief 0 0 0 0 0 0 1e9 1e9 1 900 1 1").relief.width == kReliefLargest);
}

TEST_CASE("An object is built, moved and removed, and the ground comes back", "[objects]") {
    Ground g;
    const ObjectSpec here = Parsed("relief 0 -0.5 0 0 0 0 4 4 1 1 3 1");
    g.objects.Change(5, here);
    auto done = g.Settle();
    CHECK(done.problem.empty());
    CHECK(done.voxels > 160u * 160u * 20u);
    const u64 whole = g.Above();
    CHECK(whole > 0);
    CHECK(g.world.GetVoxel({0, -10, 0}).material != kAirMaterial);
    REQUIRE(g.objects.Find(5));
    CHECK(g.objects.At({0, 10, 0}, g.world.GetVoxel({0, 10, 0}).material) == g.objects.Find(5));

    ObjectSpec there = here;
    there.position[0] = 10.0f;
    g.objects.Change(5, there);
    g.Settle();
    CHECK(g.Above() == whole);
    CHECK(g.world.GetVoxel({0, 10, 0}).material == kAirMaterial);
    CHECK(g.world.GetVoxel({0, -10, 0}).material == materials::Stone); // the ground it stood in
    CHECK(g.objects.All().size() == 1);

    g.objects.Change(5, std::nullopt);
    g.Settle();
    CHECK(g.Above() == 0);
    CHECK(g.objects.All().empty());
}

TEST_CASE("What was knocked out of an object stays out, and what was built over it stays", "[objects]") {
    Ground g;
    ObjectSpec spec = Parsed("relief 0 0 0 0 0 0 4 4 1 0 3 1");
    g.objects.Change(1, spec);
    g.Settle();
    g.world.SetVoxel({3, 10, 3}, {});
    g.world.SetVoxel({4, 10, 3}, Voxel{materials::Wood});
    g.objects.Change(1, std::nullopt);
    g.Settle();
    CHECK(g.world.GetVoxel({3, 10, 3}).material == kAirMaterial);
    CHECK(g.world.GetVoxel({4, 10, 3}).material == materials::Wood);
    CHECK(g.Above() == 1);
}

TEST_CASE("Removing one of two objects brings the other back where they overlap", "[objects]") {
    Ground g;
    g.objects.Change(1, Parsed("relief 0 0 0 0 0 0 4 4 1 0 3 1"));
    g.Settle();
    const u64 one = g.Above();
    g.objects.Change(2, Parsed("model highway/iron_wall 0 0 0 90 0 0"));
    const auto built = g.Settle();
    CHECK(built.problem.empty());
    CHECK(g.Above() > one);
    g.objects.Change(2, std::nullopt);
    g.Settle();
    CHECK(g.Above() == one);
}

TEST_CASE("Objects that cannot be built say why and change nothing", "[objects]") {
    Ground g;
    g.objects.Change(1, Parsed("model no/such 0 0 0 0 0 0"));
    CHECK(g.Settle().problem.find("no/such") != std::string::npos);
    g.objects.Change(2, Parsed("relief 500 0 0 0 0 0 4 4 1 0 3 1"));
    CHECK(g.Settle().problem.find("world") != std::string::npos);
    CHECK(g.Above() == 0);
    CHECK(g.objects.All().empty());
}

TEST_CASE("Bending a road leaves the part alone that was not bent", "[objects][road]") {
    Ground g;
    ObjectSpec road = Parsed("road 1 1 0 2.5 -25 0 2.5 -12 0 2.5 0 0 2.5 12 0 2.5 25");
    g.objects.Change(1, road);
    CHECK(g.Settle().problem.empty());
    g.world.SetVoxel({0, 95, -900}, {}); // a hole near the beginning
    const auto surface = g.world.GetVoxel({0, 95, 700}).material;
    CHECK(surface != kAirMaterial);
    road.points.back()[0] = 9.0f;
    g.objects.Change(1, road);
    const auto done = g.Settle();
    CHECK(done.problem.empty());
    CHECK(done.seconds < 20.0);
    CHECK(g.world.GetVoxel({0, 95, -900}).material == kAirMaterial);
    CHECK(g.world.GetVoxel({340, 95, 960}).material != kAirMaterial);
    CHECK(g.world.GetVoxel({0, 95, 990}).material == kAirMaterial);
    g.objects.Change(1, std::nullopt);
    g.Settle();
    CHECK(g.Above() == 0);
}

TEST_CASE("The list of objects survives saving, and is taken over without building", "[objects]") {
    Ground g;
    g.objects.Change(77, Parsed("relief 0 0 0 0 0 0 4 4 1 0 3 1"));
    g.Settle();
    const auto list = WorldObjects::ReadList(g.objects.List());
    REQUIRE(list);
    REQUIRE(list->size() == 1);
    CHECK((*list)[0].first == 77);
    Ground other;
    other.objects.Adopt(*list);
    other.Settle();
    CHECK(other.Above() == 0);
    REQUIRE(other.objects.Find(77));
    CHECK_FALSE(WorldObjects::ReadList("nonsense"));
    CHECK_FALSE(WorldObjects::ReadList("NOVA-OBJECTS 1\n0 model a 0 0 0 0 0 0\n"));
}
