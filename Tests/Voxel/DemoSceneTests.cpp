#include <catch2/catch_test_macros.hpp>

#include <vector>

#include "Voxel/Chunk.h"
#include "Voxel/DemoScene.h"
#include "Voxel/Materials.h"

using namespace nova::voxel;

namespace {

constexpr int kGround = 20; // flat test terrain: solid below y = 20

std::vector<MaterialId> FlatTerrainChunk(ChunkCoord coord) {
    std::vector<MaterialId> m(static_cast<size_t>(kChunkVolume), kAirMaterial);
    const VoxelCoord o = ChunkOrigin(coord);
    for (int ly = 0; ly < kChunkEdge; ++ly) {
        for (int lz = 0; lz < kChunkEdge; ++lz) {
            for (int lx = 0; lx < kChunkEdge; ++lx) {
                if (o.y + ly < kGround) {
                    m[Chunk::Index(lx, ly, lz)] = materials::Dirt;
                }
            }
        }
    }
    return m;
}

MaterialId At(const DemoStructures& s, VoxelCoord v) {
    const ChunkCoord c = ChunkOf(v);
    std::vector<MaterialId> m = FlatTerrainChunk(c);
    s.Stamp(c, m);
    const LocalCoord l = LocalOf(v);
    return m[Chunk::Index(l.x, l.y, l.z)];
}

} // namespace

TEST_CASE("Structures anchor to the sampled terrain height", "[voxel][demo]") {
    const DemoStructures s([](int, int) { return kGround; });
    CHECK(s.HouseFloorY() == kGround);
    CHECK(s.TowerBaseY() == kGround);
}

TEST_CASE("House walls, floor, door and carved site", "[voxel][demo]") {
    const DemoStructures s([](int, int) { return kGround; });
    CHECK(At(s, {49, kGround + 40, -30}) == materials::Brick);      // west wall
    CHECK(At(s, {100, kGround, -10}) == materials::Concrete);       // floor slab
    CHECK(At(s, {100, kGround + 10, -10}) == kAirMaterial);         // interior
    CHECK(At(s, {100, kGround + 10, -50}) == kAirMaterial);         // doorway in the south wall
    CHECK(At(s, {100, kGround - 5, -10}) == materials::Stone);      // foundation
    CHECK(At(s, {45, kGround - 1, -10}) == materials::Dirt);        // site margin below floor: terrain kept
    CHECK(At(s, {120, kGround + 97, 0}) == kAirMaterial);           // roof blast hole
    CHECK(At(s, {60, kGround + 97, -40}) == materials::Concrete);   // intact roof
}

TEST_CASE("Water tank is an open concrete box", "[voxel][demo]") {
    const DemoStructures s([](int, int) { return kGround; });
    const DemoStructures::Box inside = s.WaterTankInterior();
    CHECK(At(s, {inside.min.x, kGround + 10, inside.min.z}) == kAirMaterial);        // interior
    CHECK(At(s, {inside.min.x - 1, kGround + 10, inside.min.z}) == materials::Concrete); // wall
    CHECK(At(s, {inside.min.x, kGround - 1, inside.min.z}) == materials::Concrete);  // floor
    CHECK(At(s, {inside.min.x, inside.max.y + 5, inside.min.z}) == kAirMaterial);     // open top
}

TEST_CASE("Tower and crates are placed, far chunks untouched", "[voxel][demo]") {
    const DemoStructures s([](int, int) { return kGround; });
    CHECK(At(s, {-120 + 20, kGround + 50, -100}) == materials::Masonry); // tower wall
    CHECK(At(s, {-120, kGround + 50, -100}) == kAirMaterial);          // hollow inside
    CHECK(At(s, {-40, kGround, 140}) == materials::Metal);             // crate on the ground
    CHECK_FALSE(s.Intersects({40, 0, 40}));

    std::vector<MaterialId> far = FlatTerrainChunk({40, 0, 40});
    const std::vector<MaterialId> before = far;
    s.Stamp({40, 0, 40}, far);
    CHECK(far == before);
}

TEST_CASE("The fence follows uneven ground", "[voxel][demo]") {
    const DemoStructures s([](int x, int) { return x < 0 ? 10 : 30; });
    CHECK(At(s, {-64, 10, 96}) == materials::Wood); // post on low ground
    CHECK(At(s, {64, 30, 96}) == materials::Wood);  // post on high ground
    CHECK(At(s, {-58, 25, 96}) == materials::Wood); // rail 15 voxels above low ground
    CHECK(At(s, {70, 45, 96}) == materials::Wood);  // rail 15 voxels above high ground
    CHECK(At(s, {70, 55, 96}) == kAirMaterial);     // between rails, between posts
}
