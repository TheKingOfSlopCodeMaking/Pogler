// Rust terrain through the C ABI and the C++ wrapper, including concurrent use from jobs.

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <vector>

#include "Interop/TerrainGenerator.h"
#include "Jobs/JobSystem.h"
#include "Voxel/Chunk.h"
#include "Voxel/Materials.h"

using namespace nova;
using namespace nova::voxel;

namespace {

std::unique_ptr<interop::TerrainGenerator> MakeTerrain(u64 seed) {
    auto terrain = interop::TerrainGenerator::Create(seed, {.stone = materials::Stone,
                                                            .dirt = materials::Dirt,
                                                            .grass = materials::Grass,
                                                            .sand = materials::Sand,
                                                            .snow = materials::Snow});
    REQUIRE(terrain.has_value());
    return std::move(*terrain);
}

} // namespace

TEST_CASE("Rust terrain fills chunks consistently with its heightfield", "[interop][terrain]") {
    const auto terrain = MakeTerrain(1337);
    const int height = terrain->SurfaceHeight(5, 9);
    const ChunkCoord coord = ChunkOf({5, height - 1, 9});

    std::vector<MaterialId> materials(static_cast<size_t>(kChunkVolume));
    const auto solid = terrain->GenerateChunk(coord, materials);
    REQUIRE(solid.has_value());
    CHECK(*solid > 0);

    const Chunk chunk = Chunk::FromMaterials(materials);
    CHECK(chunk.SolidCount() == *solid);
    const LocalCoord surface = LocalOf({5, height - 1, 9});
    const MaterialId top = chunk.Get(surface).material;
    CHECK((top == materials::Grass || top == materials::Sand || top == materials::Snow));
}

TEST_CASE("Rust terrain rejects a wrong buffer size", "[interop][terrain]") {
    const auto terrain = MakeTerrain(1);
    std::vector<MaterialId> tooSmall(100);
    CHECK_FALSE(terrain->GenerateChunk({0, 0, 0}, tooSmall).has_value());
}

TEST_CASE("One generator is safely shared by many worker threads", "[interop][terrain][jobs]") {
    const auto terrain = MakeTerrain(42);
    jobs::JobSystem jobs(4);
    std::atomic<u64> totalSolid{0};
    std::atomic<int> failures{0};
    for (int x = -4; x < 4; ++x) {
        for (int z = -4; z < 4; ++z) {
            jobs.Submit([&, x, z] {
                std::vector<MaterialId> buffer(static_cast<size_t>(kChunkVolume));
                const auto solid = terrain->GenerateChunk({x, 0, z}, buffer);
                if (!solid) {
                    failures.fetch_add(1);
                } else {
                    totalSolid.fetch_add(*solid);
                }
            });
        }
    }
    jobs.WaitIdle();
    CHECK(failures.load() == 0);

    // Same work single-threaded must give the same total.
    u64 expected = 0;
    std::vector<MaterialId> buffer(static_cast<size_t>(kChunkVolume));
    for (int x = -4; x < 4; ++x) {
        for (int z = -4; z < 4; ++z) {
            expected += *terrain->GenerateChunk({x, 0, z}, buffer);
        }
    }
    CHECK(totalSolid.load() == expected);
}
