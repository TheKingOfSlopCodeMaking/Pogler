#include <catch2/catch_test_macros.hpp>

#include "Runtime/PlacedModels.h"
#include "Runtime/Scene.h"
#include "Voxel/Chunk.h"

using namespace nova;
using namespace nova::voxel;

TEST_CASE("A scene file is read, with paths next to it", "[runtime][scene]") {
    const auto scene = Scene::Parse("# a comment\nNOVA-SCENE 1\ntime 18.5\nclouds 0.6 # more\r\n"
                                    "river -100 -80 100 0 0 -2\nground -20 0 20 10 1 stone\n"
                                    "model ../Models/a.rhai 1 2.5 -3\nboat b.rhai 0 -5 90\nhero h.rhai 2 3 180\ncamera 1 2 3 4 5\n",
                                    "folder");
    REQUIRE(scene);
    CHECK(scene->hour == 18.5f);
    CHECK(scene->clouds == 0.6f);
    REQUIRE(scene->models.size() == 1);
    CHECK(scene->models[0].path == std::filesystem::path("folder") / "../Models/a.rhai");
    CHECK(scene->models[0].y == 2.5f);
    REQUIRE(scene->boat);
    CHECK(scene->boat->heading == 90.0f);
    REQUIRE(scene->hero);
    const water::RiverBox river = scene->RiverVoxels();
    CHECK(river.minX == -4000);
    CHECK(river.maxZ == 0);
    CHECK(river.level == 0.0f);
}

TEST_CASE("Mistakes in a scene are reported with their line", "[runtime][scene]") {
    for (const char* text : {"", "time 3\n", "NOVA-SCENE 2\n", "NOVA-SCENE 1\ntime\n", "NOVA-SCENE 1\ntime 1 2\n",
                             "NOVA-SCENE 1\nriver 0 0 1 1 -3 -2\n", "NOVA-SCENE 1\nground 0 0 1 1 1 cheese\n",
                             "NOVA-SCENE 1\nmodel a.rhai 1 2\n", "NOVA-SCENE 1\ntime nan\n", "NOVA-SCENE 1\nboat b 0 0 0\n",
                             "NOVA-SCENE 1\nwhat 1\n"}) {
        INFO(text);
        CHECK_FALSE(Scene::Parse(text, ""));
    }
    CHECK(Scene::Parse("NOVA-SCENE 1\n\ntime x\n", "").error().message.starts_with("line 3"));
}

TEST_CASE("The ground of a scene fills its chunks, and only those are loaded", "[runtime][scene]") {
    const auto scene = Scene::Parse("NOVA-SCENE 1\nbottom -3.2\nriver -400 -400 400 0 0 -2\nground -8 0 8 8 1 stone\n"
                                    "ground -8 -16 8 0 -2 sand\n", "");
    REQUIRE(scene);
    std::vector<MaterialId> buffer(static_cast<size_t>(kChunkVolume), kAirMaterial);
    CHECK(scene->FillGround({0, 0, 0}, buffer) == static_cast<u32>(kChunkVolume)); // up to 1 m = 40 voxels
    std::fill(buffer.begin(), buffer.end(), kAirMaterial);
    CHECK(scene->FillGround({0, 1, 0}, buffer) == 8u * kChunkEdge * kChunkEdge);
    std::fill(buffer.begin(), buffer.end(), kAirMaterial);
    CHECK(scene->FillGround({0, -1, -1}, buffer) == 0u); // water
    const PlacedModels none;
    const StreamingSettings s = scene->Streaming(none);
    REQUIRE(s.area);
    CHECK(s.minChunkY == -4);
    CHECK(s.area->MayHaveContent({0, 0, 0}));
    CHECK(s.area->MayHaveContent({9, -4, -20}));
    CHECK_FALSE(s.area->MayHaveContent({0, 2, 0}));
    CHECK_FALSE(s.area->MayHaveContent({30, -4, 0}));
    CHECK(s.area->Contains({15, -4, 0}));
    CHECK_FALSE(s.area->Contains({200, 0, 0}));
    // What a saved world changed in the air above is loaded as well.
    const ChunkCoord changed[] = {{0, 2, 0}};
    CHECK(scene->Streaming(none, changed).area->MayHaveContent({0, 2, 0}));
}

TEST_CASE("Under the quay of the Danube scene there is no hollow for the river to run into", "[runtime][scene]") {
    const auto scene = Scene::Load(std::filesystem::path(NOVA_PROJECT_DIR) / "Scenes" / "danube.scene");
    REQUIRE(scene);
    // The quay models reach down to y = -1 m; from the river's edge (z = 0) on it is solid below that.
    std::vector<MaterialId> buffer(static_cast<size_t>(kChunkVolume), kAirMaterial);
    for (i32 x = -50; x < 50; ++x) {
        std::fill(buffer.begin(), buffer.end(), kAirMaterial);
        CHECK(scene->FillGround({x, -3, 0}, buffer) == static_cast<u32>(kChunkVolume));
    }
}

TEST_CASE("The hills scene is a large landscape with nothing else on it", "[runtime][scene]") {
    const auto scene = Scene::Load(std::filesystem::path(NOVA_PROJECT_DIR) / "Scenes" / "hills.scene");
    REQUIRE(scene);
    REQUIRE(scene->hills);
    CHECK(scene->models.empty());
    CHECK(scene->objects.empty());
    REQUIRE(scene->hero);
    CHECK(scene->car);
    const auto [x0, z0, x1, z1] = scene->hills->Bounds();
    CHECK(x1 - x0 >= 200 * 40);
    CHECK(z1 - z0 >= 200 * 40);
    const PlacedModels none;
    const StreamingSettings s = scene->Streaming(none);
    REQUIRE(s.area);
    for (const auto& [x, z] : {std::array{0, 0}, std::array{-3900, 100}, std::array{2000, -2500}}) {
        const i32 ground = scene->GroundAt(x, z);
        CHECK(ground == scene->hills->Top(x, z));
        CHECK(s.area->MayHaveContent(ChunkOf({x, ground - 1, z})));
        CHECK_FALSE(s.area->MayHaveContent(ChunkOf({x, ground + 200, z})));
        CHECK(s.area->Contains(ChunkOf({x, 50 * 40, z}))); // room to build
    }
}

TEST_CASE("Hills in a scene need sensible numbers", "[runtime][scene]") {
    CHECK(Scene::Parse("NOVA-SCENE 1\nhills -10 -10 10 10 1 5 12 3\nclearing 0 0 4\n", "").has_value());
    CHECK_FALSE(Scene::Parse("NOVA-SCENE 1\nhills 10 -10 -10 10 1 5 12 3\n", "").has_value());
    CHECK_FALSE(Scene::Parse("NOVA-SCENE 1\nhills -10 -10 10 10 1 5 12\n", "").has_value());
    CHECK_FALSE(Scene::Parse("NOVA-SCENE 1\nclearing 0 0 4\n", "").has_value());
}

TEST_CASE("Objects of the in-game editor and room to build are read from a scene", "[runtime][scene]") {
    const auto scene = Scene::Parse("NOVA-SCENE 1\narea -10 -20 30 40 60\nobject model highway/lamp 1 2 3 90 0 5\n"
                                    "object road 1 0 0 1 0 10 2 5\n",
                                    "folder");
    REQUIRE(scene);
    REQUIRE(scene->area);
    REQUIRE(scene->objects.size() == 2);
    CHECK(scene->objects[0].model == "highway/lamp");
    CHECK(scene->objects[0].degrees[0] == 90.0f);
    CHECK(scene->objects[1].points.size() == 2);
    for (const char* bad : {"object", "object model ../secret 0 0 0 0 0 0", "object road 1 0 0 1 0", "area 1 1 0 0 5", "area 0 0 1"}) {
        CHECK_FALSE(Scene::Parse(std::string("NOVA-SCENE 1\n") + bad + "\n", "folder"));
    }
}
