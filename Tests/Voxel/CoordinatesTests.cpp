#include <catch2/catch_test_macros.hpp>

#include <unordered_set>

#include "Voxel/Coordinates.h"

using namespace nova::voxel;

TEST_CASE("FloorDiv and FloorMod round toward negative infinity", "[voxel][coords]") {
    CHECK(FloorDiv(0, 32) == 0);
    CHECK(FloorDiv(31, 32) == 0);
    CHECK(FloorDiv(32, 32) == 1);
    CHECK(FloorDiv(-1, 32) == -1);
    CHECK(FloorDiv(-32, 32) == -1);
    CHECK(FloorDiv(-33, 32) == -2);

    CHECK(FloorMod(5, 32) == 5);
    CHECK(FloorMod(-1, 32) == 31);
    CHECK(FloorMod(-32, 32) == 0);
    CHECK(FloorMod(-33, 32) == 31);
}

TEST_CASE("Voxel coordinates split into chunk + local and back", "[voxel][coords]") {
    for (int x : {-65, -33, -32, -1, 0, 1, 31, 32, 100}) {
        for (int y : {-1, 0, 31, 64}) {
            const VoxelCoord v{x, y, -x};
            const ChunkCoord c = ChunkOf(v);
            const LocalCoord l = LocalOf(v);
            CHECK(l.x >= 0);
            CHECK(l.x < kChunkEdge);
            CHECK(l.y >= 0);
            CHECK(l.y < kChunkEdge);
            CHECK(ToGlobal(c, l) == v);
        }
    }
    CHECK(ChunkOf({-1, 0, 0}) == ChunkCoord{-1, 0, 0});
    CHECK(LocalOf({-1, 0, 0}) == LocalCoord{kChunkEdge - 1, 0, 0});
}

TEST_CASE("Chunk geometry follows the 2.5 cm voxel size", "[voxel][coords]") {
    CHECK(kChunkEdge == 32);
    CHECK(kChunkVolume == 32 * 32 * 32);
    CHECK(kChunkWorldSize == 0.8f);
}

TEST_CASE("ChunkCoordHash separates neighbouring coordinates", "[voxel][coords]") {
    std::unordered_set<size_t> hashes;
    ChunkCoordHash hash;
    for (int x = -4; x < 4; ++x) {
        for (int y = -4; y < 4; ++y) {
            for (int z = -4; z < 4; ++z) {
                hashes.insert(hash({x, y, z}));
            }
        }
    }
    CHECK(hashes.size() == 512);
}
