#include <catch2/catch_test_macros.hpp>

#include <algorithm>

#include "Voxel/VoxelWorld.h"

using namespace nova::voxel;

namespace {

bool Contains(const std::vector<ChunkCoord>& coords, ChunkCoord c) {
    return std::find(coords.begin(), coords.end(), c) != coords.end();
}

} // namespace

TEST_CASE("Missing chunks read as air and air writes allocate nothing", "[voxel][world]") {
    VoxelWorld world;
    CHECK(world.GetVoxel({100, -5, 3}) == kAir);
    world.SetVoxel({100, -5, 3}, kAir);
    CHECK(world.ChunkCount() == 0);
    CHECK(world.TakeDirtyChunks().empty());
}

TEST_CASE("SetVoxel creates chunks on demand, including negative coordinates", "[voxel][world]") {
    VoxelWorld world;
    world.SetVoxel({-1, -1, -1}, Voxel{3});
    CHECK(world.ChunkCount() == 1);
    CHECK(world.FindChunk({-1, -1, -1}) != nullptr);
    CHECK(world.GetVoxel({-1, -1, -1}).material == 3);
    CHECK(world.SolidVoxelCount() == 1);

    world.SetVoxel({-1, -1, -1}, kAir);
    CHECK(world.ChunkCount() == 0); // empty chunks are released
}

TEST_CASE("Interior edits dirty one chunk, boundary edits dirty the neighbour too", "[voxel][world]") {
    VoxelWorld world;
    world.SetVoxel({10, 10, 10}, Voxel{1});
    auto dirty = world.TakeDirtyChunks();
    CHECK(dirty.size() == 1);
    CHECK(Contains(dirty, {0, 0, 0}));
    CHECK(world.TakeDirtyChunks().empty()); // taking clears the set

    world.SetVoxel({0, 10, 31}, Voxel{1}); // on the -X and +Z faces of chunk (0,0,0)
    dirty = world.TakeDirtyChunks();
    CHECK(dirty.size() == 3);
    CHECK(Contains(dirty, {0, 0, 0}));
    CHECK(Contains(dirty, {-1, 0, 0}));
    CHECK(Contains(dirty, {0, 0, 1}));
}

TEST_CASE("Writing the same value does not dirty anything", "[voxel][world]") {
    VoxelWorld world;
    world.SetVoxel({1, 1, 1}, Voxel{2});
    (void)world.TakeDirtyChunks();
    world.SetVoxel({1, 1, 1}, Voxel{2});
    CHECK(world.TakeDirtyChunks().empty());
}

TEST_CASE("InsertChunk stores generated chunks and dirties neighbours", "[voxel][world]") {
    VoxelWorld world;
    auto chunk = std::make_unique<Chunk>();
    chunk->Set(0, 0, 0, Voxel{5});
    world.InsertChunk({2, 0, 0}, std::move(chunk));

    CHECK(world.GetVoxel({64, 0, 0}).material == 5);
    const auto dirty = world.TakeDirtyChunks();
    CHECK(dirty.size() == 7);
    CHECK(Contains(dirty, {2, 0, 0}));
    CHECK(Contains(dirty, {1, 0, 0}));
    CHECK(Contains(dirty, {2, -1, 0}));

    world.InsertChunk({3, 0, 0}, std::make_unique<Chunk>()); // empty: not stored
    CHECK(world.ChunkCount() == 1);
}
