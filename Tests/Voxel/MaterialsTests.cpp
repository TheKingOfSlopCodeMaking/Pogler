#include <catch2/catch_test_macros.hpp>

#include "Voxel/Materials.h"

using namespace nova::voxel;

TEST_CASE("Air is always material 0", "[voxel][materials]") {
    const MaterialRegistry registry;
    REQUIRE(registry.Count() == 1);
    REQUIRE(registry.Find(kAirMaterial) != nullptr);
    CHECK(registry.Find(kAirMaterial)->name == "air");
}

TEST_CASE("Default materials match their named IDs", "[voxel][materials]") {
    const MaterialRegistry registry = MaterialRegistry::CreateDefault();
    CHECK(registry.FindByName("stone") == materials::Stone);
    CHECK(registry.FindByName("grass") == materials::Grass);
    CHECK(registry.FindByName("brick") == materials::Brick);
    CHECK(registry.FindByName("metal") == materials::Metal);
    CHECK(registry.FindByName("masonry") == materials::Masonry);
    CHECK(registry.Count() == 11);
}

TEST_CASE("Register rejects duplicates and empty names", "[voxel][materials]") {
    MaterialRegistry registry;
    const auto glass = registry.Register({"glass", {0.8f, 0.9f, 1.0f}});
    REQUIRE(glass.has_value());
    CHECK(*glass == 1);
    CHECK_FALSE(registry.Register({"glass", {}}).has_value());
    CHECK_FALSE(registry.Register({"", {}}).has_value());
    CHECK(registry.Find(42) == nullptr);
}
