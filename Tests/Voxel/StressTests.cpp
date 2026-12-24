// Span-based structural stress: overhangs that reach too far from their supports break off.

#include <catch2/catch_test_macros.hpp>

#include <vector>

#include "Voxel/Materials.h"
#include "Voxel/StructuralAnalysis.h"
#include "Voxel/VoxelWorld.h"

using namespace nova;
using namespace nova::voxel;

namespace {

void Fill(VoxelWorld& world, VoxelCoord min, VoxelCoord max, MaterialId m) {
    world.EditBox(min, max, true, [m](VoxelCoord, Voxel) { return Voxel{m}; });
}

std::vector<VoxelCoord> AllSolid(const VoxelWorld& world, VoxelCoord min, VoxelCoord max) {
    std::vector<VoxelCoord> out;
    for (int y = min.y; y < max.y; ++y)
        for (int z = min.z; z < max.z; ++z)
            for (int x = min.x; x < max.x; ++x)
                if (world.GetVoxel({x, y, z}).IsSolid()) out.push_back({x, y, z});
    return out;
}

const ChunkKnownFunction kAllKnown = [](ChunkCoord) { return true; };

// Stone ground with a 4x40x4 brick column standing on it.
VoxelWorld ColumnOnGround() {
    VoxelWorld world;
    Fill(world, {-40, -10, -20}, {120, 0, 20}, materials::Stone);
    Fill(world, {0, 0, 0}, {4, 40, 4}, materials::Brick);
    return world;
}

} // namespace

TEST_CASE("A short brick cantilever holds", "[voxel][stress]") {
    const MaterialRegistry materials = MaterialRegistry::CreateDefault();
    VoxelWorld world = ColumnOnGround();
    Fill(world, {4, 36, 0}, {34, 40, 4}, materials::Brick); // 30 voxels (75 cm) out: < 1 m span
    const auto seeds = AllSolid(world, {0, 30, 0}, {40, 41, 4});
    CHECK(FindOverstressedParts(world, seeds, materials, {}, kAllKnown).empty());
}

TEST_CASE("A long brick cantilever breaks beyond its span", "[voxel][stress]") {
    const MaterialRegistry materials = MaterialRegistry::CreateDefault();
    VoxelWorld world = ColumnOnGround();
    Fill(world, {4, 36, 0}, {64, 40, 4}, materials::Brick); // 60 voxels (1.5 m) out
    const auto seeds = AllSolid(world, {0, 30, 0}, {70, 41, 4});
    const auto broken = FindOverstressedParts(world, seeds, materials, {}, kAllKnown);
    REQUIRE(broken.size() == 1);
    // Brick spans 40 voxels from the column's outer face (x = 3): x >= 44 breaks off.
    CHECK(broken[0].min.x == 44);
    CHECK(broken[0].size[0] == 64 - 44);
    CHECK(broken[0].voxelCount == 20u * 4u * 4u);
}

TEST_CASE("Concrete reaches further than brick", "[voxel][stress]") {
    const MaterialRegistry materials = MaterialRegistry::CreateDefault();
    VoxelWorld world = ColumnOnGround();
    Fill(world, {4, 36, 0}, {64, 40, 4}, materials::Concrete); // same 1.5 m, concrete spans 2 m
    const auto seeds = AllSolid(world, {0, 30, 0}, {70, 41, 4});
    CHECK(FindOverstressedParts(world, seeds, materials, {}, kAllKnown).empty());
}

TEST_CASE("A slab on two posts holds, and loses its far end when one post goes", "[voxel][stress]") {
    const MaterialRegistry materials = MaterialRegistry::CreateDefault();
    VoxelWorld world = ColumnOnGround();
    Fill(world, {100, 0, 0}, {104, 40, 4}, materials::Brick);  // second post, 100 voxels away
    Fill(world, {0, 40, 0}, {104, 44, 4}, materials::Concrete); // 2.6 m slab across both
    const auto seeds = AllSolid(world, {0, 38, 0}, {104, 45, 4});
    CHECK(FindOverstressedParts(world, seeds, materials, {}, kAllKnown).empty()); // max 48 from a post

    Fill(world, {100, 0, 0}, {104, 40, 4}, kAirMaterial); // blow the second post away
    const auto broken = FindOverstressedParts(world, AllSolid(world, {0, 38, 0}, {104, 45, 4}), materials, {}, kAllKnown);
    REQUIRE(broken.size() == 1);
    CHECK(broken[0].min.x == 84); // concrete spans 80 from the remaining post's face (x = 3)
}

TEST_CASE("Natural ground is never broken by the stress check", "[voxel][stress]") {
    const MaterialRegistry materials = MaterialRegistry::CreateDefault();
    VoxelWorld world;
    Fill(world, {-40, -10, -20}, {120, 0, 20}, materials::Stone);
    Fill(world, {0, 0, 0}, {100, 4, 4}, materials::Dirt); // a long dirt ledge
    const auto seeds = AllSolid(world, {0, 0, 0}, {100, 5, 4});
    CHECK(FindOverstressedParts(world, seeds, materials, {}, kAllKnown).empty());
}
