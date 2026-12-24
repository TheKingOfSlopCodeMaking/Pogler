#include <cmath>

#include <catch2/catch_test_macros.hpp>

#include "Voxel/LightCells.h"
#include "Voxel/VoxelWorld.h"

using namespace nova;
using namespace nova::voxel;

namespace {
LinearColor Unpack(u32 v) {
    const float scale = std::ldexp(1.0f, static_cast<int>(v >> 27) - 15 - 9);
    return {static_cast<float>(v & 511) * scale, static_cast<float>((v >> 9) & 511) * scale, static_cast<float>((v >> 18) & 511) * scale};
}
} // namespace

TEST_CASE("Shared-exponent colors keep their value", "[voxel][light]") {
    for (const LinearColor c : {LinearColor{1, 1, 1}, LinearColor{0.001f, 0.0005f, 0.0f}, LinearColor{300, 20, 1}, LinearColor{0.9999f, 0.5f, 0.25f}}) {
        const LinearColor u = Unpack(PackSharedExponent(c));
        const float largest = std::max({c.r, c.g, c.b});
        CHECK(std::abs(u.r - c.r) <= largest / 250.0f);
        CHECK(std::abs(u.g - c.g) <= largest / 250.0f);
        CHECK(std::abs(u.b - c.b) <= largest / 250.0f);
    }
    CHECK(PackSharedExponent({0, 0, 0}) == 0);
}

TEST_CASE("Light cells tell color, coverage and glow", "[voxel][light]") {
    VoxelWorld world;
    for (i32 y = 0; y < 4; ++y) {
        for (i32 z = 0; z < 4; ++z) {
            world.SetVoxel({5, y, z}, {MaterialId{1}}); // a one-voxel wall across cell (1, 0, 0)
        }
    }
    world.SetVoxel({12, 0, 0}, {MaterialId{2}}); // a single glowing voxel in cell (3, 0, 0)
    ChunkNeighborhood n;
    n.Gather(world, {0, 0, 0});
    const LightMaterial materials[] = {{}, {{0.25f, 0.25f, 0.25f}}, {{1.0f, 0.5f, 0.0f}, 4.0f}};
    ChunkLightCells cells;
    BuildLightCells(n, materials, cells);
    CHECK_FALSE(cells.empty);
    CHECK(cells.albedo[0] == 0);
    CHECK((cells.albedo[1] >> 24) == 255); // seen from the side it blocks everything
    CHECK((cells.albedo[1] & 0xFF) == 128);
    CHECK(cells.emission[1] == 0);
    CHECK((cells.albedo[3] >> 24) == 16);
    CHECK(std::abs(Unpack(cells.emission[3]).r - 4.0f) < 0.05f);
    CHECK(cells.glows);

    n.Gather(world, {5, 5, 5});
    BuildLightCells(n, materials, cells);
    CHECK(cells.empty);
}

TEST_CASE("Glowing cells next to each other are one lamp", "[voxel][light]") {
    ChunkLightCells cells;
    const auto set = [&](size_t x, size_t y, size_t z, u32 cover) {
        cells.albedo[x + 8 * (z + 8 * y)] = 0x00FFFFFFu | (cover << 24);
        cells.emission[x + 8 * (z + 8 * y)] = PackSharedExponent({8, 4, 2});
    };
    for (size_t y = 0; y < 2; ++y)
        for (size_t z = 0; z < 2; ++z)
            for (size_t x = 0; x < 2; ++x)
                set(x + 1, y + 1, z + 1, 255);
    set(7, 7, 7, 51);
    cells.empty = false;
    cells.glows = true;
    const auto blocks = FindGlow(cells, 4);
    REQUIRE(blocks.size() == 2);
    CHECK(blocks[0].center == std::array{2.0f, 2.0f, 2.0f});
    CHECK(blocks[0].halfSize == std::array{1.0f, 1.0f, 1.0f});
    CHECK(blocks[0].area == std::array{4.0f, 4.0f, 4.0f}); // cells behind others do not count
    CHECK(std::abs(blocks[0].emission.r - 8.0f) < 0.05f);
    CHECK(std::abs(blocks[1].area[0] - 0.2f) < 1e-4f);
    CHECK(FindGlow(cells, 8).size() == 1);
}

TEST_CASE("Coarse light cells give off as much light as the fine ones", "[voxel][light]") {
    ChunkLightCells fine;
    fine.empty = false;
    fine.glows = true;
    for (size_t y = 0; y < 4; ++y) { // a lamp one cell thick, facing z, half of the 4^3 block's width
        for (size_t x = 0; x < 2; ++x) {
            fine.albedo[x + 8 * (1 + 8 * y)] = 0xFFFFFFFFu;
            fine.emission[x + 8 * (1 + 8 * y)] = PackSharedExponent({10, 10, 10});
        }
    }
    ChunkLightCells coarse;
    CoarsenLightCells(&fine, {1, 2, 3}, coarse);
    const size_t at = 2 + 8 * (6 + 8 * 4);
    CHECK_FALSE(coarse.empty);
    CHECK(coarse.glows);
    const float cover = static_cast<float>(coarse.albedo[at] >> 24) / 255.0f;
    CHECK(std::abs(cover - 0.5f) < 0.01f);
    CHECK(std::abs(Unpack(coarse.emission[at]).r * cover - 5.0f) < 0.05f);
    CoarsenLightCells(nullptr, {1, 2, 3}, coarse);
    CHECK(coarse.empty);
    CHECK_FALSE(coarse.glows);
}
