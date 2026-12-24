#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <thread>
#include <vector>

#include "Voxel/ChunkStore.h"
#include "Voxel/VoxelRaycast.h"
#include "Voxel/VoxelWorld.h"

using namespace nova::voxel;

namespace {

bool Contains(const std::vector<ChunkCoord>& v, ChunkCoord c) {
    return std::find(v.begin(), v.end(), c) != v.end();
}

void FillChunk(VoxelWorld& world, ChunkCoord c, MaterialId m) {
    world.InsertChunk(c, std::make_unique<Chunk>(Voxel{m}));
}

} // namespace

TEST_CASE("EditBox edits across chunks and dirties only what changed", "[voxel][edit]") {
    VoxelWorld world;
    FillChunk(world, {0, 0, 0}, 1);
    FillChunk(world, {1, 0, 0}, 1);
    (void)world.TakeDirtyChunks();

    // Clear a 4x4x4 box straddling the x = 32 border, away from other borders.
    const auto changed = world.EditBox({30, 10, 10}, {34, 14, 14}, false, [](VoxelCoord, Voxel) { return kAir; });
    CHECK(changed == 64);
    CHECK(world.GetVoxel({31, 11, 11}) == kAir);
    CHECK(world.GetVoxel({32, 11, 11}) == kAir);
    CHECK(world.GetVoxel({29, 11, 11}).material == 1);

    const auto dirty = world.TakeDirtyChunks();
    CHECK(dirty.size() == 2); // both chunks; no y/z neighbours because no boundary there changed
    CHECK(Contains(dirty, {0, 0, 0}));
    CHECK(Contains(dirty, {1, 0, 0}));
    CHECK(world.IsModified({0, 0, 0}));
    CHECK(world.IsModified({1, 0, 0}));
}

TEST_CASE("EditBox boundary edits dirty the neighbour on that side", "[voxel][edit]") {
    VoxelWorld world;
    FillChunk(world, {0, 0, 0}, 1);
    (void)world.TakeDirtyChunks();
    world.EditBox({5, 0, 5}, {6, 1, 6}, false, [](VoxelCoord, Voxel) { return kAir; }); // y = 0 face
    const auto dirty = world.TakeDirtyChunks();
    CHECK(dirty.size() == 2);
    CHECK(Contains(dirty, {0, -1, 0}));
}

TEST_CASE("EditBox skips or creates missing chunks on request", "[voxel][edit]") {
    VoxelWorld world;
    auto place = [](VoxelCoord, Voxel) { return Voxel{4}; };
    CHECK(world.EditBox({0, 0, 0}, {2, 2, 2}, false, place) == 0);
    CHECK(world.ChunkCount() == 0);
    CHECK(world.EditBox({0, 0, 0}, {2, 2, 2}, true, place) == 8);
    CHECK(world.ChunkCount() == 1);
    CHECK(world.IsModified({0, 0, 0}));
}

TEST_CASE("Emptied chunks are released but stay modified; reinsertion clears it", "[voxel][edit]") {
    VoxelWorld world;
    FillChunk(world, {2, 0, 0}, 1);
    CHECK_FALSE(world.IsModified({2, 0, 0}));
    world.EditBox({64, 0, 0}, {96, 32, 32}, false, [](VoxelCoord, Voxel) { return kAir; });
    CHECK(world.FindChunk({2, 0, 0}) == nullptr);
    CHECK(world.IsModified({2, 0, 0}));
    FillChunk(world, {2, 0, 0}, 1);
    CHECK_FALSE(world.IsModified({2, 0, 0}));
    world.SetVoxel({64, 0, 0}, kAir);
    CHECK(world.IsModified({2, 0, 0}));
    world.RemoveChunk({2, 0, 0});
    CHECK_FALSE(world.IsModified({2, 0, 0}));
}

TEST_CASE("Raycast hits the first solid voxel with the entry face", "[voxel][raycast]") {
    VoxelWorld world;
    world.SetVoxel({10, 0, 0}, Voxel{3});
    world.SetVoxel({12, 0, 0}, Voxel{5});

    const auto hit = RaycastVoxels(world, {0.5, 0.5, 0.5}, {1.0, 0.0, 0.0}, 100.0);
    REQUIRE(hit.has_value());
    CHECK(hit->voxel == VoxelCoord{10, 0, 0});
    CHECK(hit->value.material == 3);
    CHECK(hit->normal == std::array<int, 3>{-1, 0, 0});
    CHECK(hit->distance == 9.5);
    CHECK(hit->point[0] == 10.0);

    CHECK_FALSE(RaycastVoxels(world, {0.5, 0.5, 0.5}, {1.0, 0.0, 0.0}, 9.0).has_value()); // too short
    CHECK_FALSE(RaycastVoxels(world, {0.5, 0.5, 0.5}, {0.0, 1.0, 0.0}, 100.0).has_value()); // misses
}

TEST_CASE("Raycast works with negative coordinates, diagonals and from inside", "[voxel][raycast]") {
    VoxelWorld world;
    world.SetVoxel({-40, -3, -40}, Voxel{2});
    const auto down = RaycastVoxels(world, {-39.5, 20.5, -39.5}, {0.0, -1.0, 0.0}, 100.0);
    REQUIRE(down.has_value());
    CHECK(down->voxel == VoxelCoord{-40, -3, -40});
    CHECK(down->normal == std::array<int, 3>{0, 1, 0});

    world.SetVoxel({5, 5, 5}, Voxel{2});
    const auto diagonal = RaycastVoxels(world, {0.5, 0.5, 0.5}, {1.0, 1.0, 1.0}, 100.0);
    REQUIRE(diagonal.has_value());
    CHECK(diagonal->voxel == VoxelCoord{5, 5, 5});

    const auto inside = RaycastVoxels(world, {5.5, 5.5, 5.5}, {1.0, 0.0, 0.0}, 10.0);
    REQUIRE(inside.has_value());
    CHECK(inside->distance == 0.0);
    CHECK(inside->normal == std::array<int, 3>{0, 0, 0});
}

TEST_CASE("ChunkStore copies on put and get, and tolerates concurrent readers", "[voxel][store]") {
    ChunkStore store;
    Chunk chunk(Voxel{7});
    store.Put({1, 2, 3}, chunk);
    chunk.Fill(Voxel{8}); // the store kept its own copy
    store.PutAir({4, 0, 0});

    auto copy = store.Copy({1, 2, 3});
    REQUIRE(copy != nullptr);
    CHECK(copy->Get(0, 0, 0).material == 7);
    CHECK(store.Copy({4, 0, 0})->IsEmpty());
    CHECK(store.Copy({9, 9, 9}) == nullptr);
    CHECK(store.Size() == 2);

    std::atomic<int> found{0};
    std::vector<std::jthread> readers;
    for (int t = 0; t < 4; ++t) {
        readers.emplace_back([&] {
            for (int i = 0; i < 200; ++i) {
                if (store.Copy({1, 2, 3})) {
                    found.fetch_add(1);
                }
            }
        });
    }
    for (int i = 0; i < 200; ++i) {
        store.Put({10, i, 0}, Chunk(Voxel{1}));
    }
    readers.clear();
    CHECK(found.load() == 800);
    CHECK(store.Size() == 202);
}

TEST_CASE("A shared chunk stays as it was when the world is edited", "[voxel][edit]") {
    VoxelWorld world;
    FillChunk(world, {0, 0, 0}, 1);
    const std::shared_ptr<const Chunk> before = world.ShareChunk({0, 0, 0});
    REQUIRE(before);
    CHECK(before.get() == world.FindChunk({0, 0, 0})); // shared, not copied

    world.SetVoxel({1, 2, 3}, kAir);
    CHECK(before->Get(1, 2, 3).material == 1);
    CHECK_FALSE(world.GetVoxel({1, 2, 3}).IsSolid());

    const Chunk* own = world.FindChunk({0, 0, 0}); // nobody else has this one: edited in place
    world.EditBox({0, 0, 0}, {4, 4, 4}, false, [](VoxelCoord, Voxel) { return kAir; });
    CHECK(world.FindChunk({0, 0, 0}) == own);
    CHECK(before->SolidCount() == static_cast<nova::u32>(kChunkVolume));
    CHECK(world.ShareChunk({5, 0, 0}) == nullptr);
}

TEST_CASE("ClearVoxels takes voxels out chunk by chunk", "[voxel][edit]") {
    VoxelWorld world;
    FillChunk(world, {0, 0, 0}, 1);
    FillChunk(world, {1, 0, 0}, 2);
    (void)world.TakeDirtyChunks();
    const nova::u64 untouched = world.Version({1, 0, 0});

    std::vector<ChunkCoord> chunks;
    nova::u32 total = 0;
    const auto take = [&](ChunkCoord c, std::vector<MaterialId>&& grid, nova::u32 count) {
        chunks.push_back(c);
        total += count;
        CHECK(std::count_if(grid.begin(), grid.end(), [](MaterialId m) { return m != kAirMaterial; }) == static_cast<std::ptrdiff_t>(count));
    };
    const std::vector<VoxelCoord> inside{{5, 5, 5}, {6, 5, 5}, {200, 5, 5}}; // the last one: no chunk there
    world.ClearVoxels(inside, take);
    CHECK(total == 2);
    CHECK(chunks == std::vector<ChunkCoord>{{0, 0, 0}});
    CHECK(world.Version({1, 0, 0}) == untouched);
    CHECK_FALSE(world.IsDirty({1, 0, 0}));

    const std::vector<VoxelCoord> border{{31, 5, 5}, {31, 5, 5}, {32, 5, 5}}; // the second is air by then
    world.ClearVoxels(border, take);
    CHECK(total == 4);
    CHECK(chunks.size() == 3);
    CHECK(world.IsDirty({1, 0, 0}));
    CHECK_FALSE(world.GetVoxel({32, 5, 5}).IsSolid());
}
