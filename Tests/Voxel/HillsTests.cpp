#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <vector>

#include "Voxel/Chunk.h"
#include "Voxel/Hills.h"
#include "Voxel/Materials.h"

using namespace nova;
using namespace nova::voxel;

namespace {
constexpr HillsSettings kLand{-30, -25, 30, 25, 0.6f, 12, 20, 5};
}

TEST_CASE("Hills are the same every time, and all of them can be walked over", "[voxel][hills]") {
    const Hills a(kLand), b(kLand);
    const auto [x0, z0, x1, z1] = a.Bounds();
    CHECK(x0 == -1200);
    CHECK(z1 == 1000);
    i32 lowest = std::numeric_limits<i32>::max(), highest = std::numeric_limits<i32>::min();
    bool same = true;
    i32 steepest = 0;
    for (i32 z = z0; z < z1; z += 7) {
        for (i32 x = x0; x + 1 < x1; x += 5) {
            const i32 top = a.Top(x, z);
            same &= top == b.Top(x, z);
            lowest = std::min(lowest, top);
            highest = std::max(highest, top);
            steepest = std::max(steepest, std::abs(a.Top(x + 1, z) - top));
        }
    }
    CHECK(same);
    CHECK(lowest >= 24); // the base, 0.6 m
    CHECK(highest <= 24 + 12 * 40 + 1);
    CHECK(highest - lowest > 4 * 40); // hills, not a plain
    CHECK(steepest <= 6);
}

TEST_CASE("A clearing in the hills is level", "[voxel][hills]") {
    const HillsClearing clearing{4, -3, 6};
    const Hills hills(kLand, {&clearing, 1});
    const i32 middle = hills.Top(160, -120);
    for (const auto& [dx, dz] : {std::array{0, 200}, std::array{200, 0}, std::array{-160, -120}, std::array{100, 30}}) {
        CHECK(hills.Top(160 + dx, -120 + dz) == middle);
    }
}

TEST_CASE("The chunks of the hills hold what Top and HighestIn say", "[voxel][hills]") {
    const Hills hills(kLand);
    for (const auto& [cx, cz] : {std::array{0, 0}, std::array{-20, 9}, std::array{37, -31}, std::array{-38, 5}, std::array{12, 31}}) {
        const i32 highest = hills.HighestIn(cx, cz);
        i32 found = std::numeric_limits<i32>::min();
        std::vector<MaterialId> buffer(static_cast<size_t>(kChunkVolume));
        for (i32 cy = -2; cy <= highest / kChunkEdge + 1; ++cy) {
            std::fill(buffer.begin(), buffer.end(), kAirMaterial);
            const u32 solid = hills.Fill({cx, cy, cz}, buffer);
            u32 counted = 0;
            bool right = true;
            for (i32 z = 0; z < kChunkEdge; ++z) {
                for (i32 x = 0; x < kChunkEdge; ++x) {
                    const i32 wx = cx * kChunkEdge + x, wz = cz * kChunkEdge + z;
                    const i32 top = hills.Contains(wx, wz) ? hills.Top(wx, wz) : std::numeric_limits<i32>::min();
                    found = std::max(found, top);
                    for (i32 y = 0; y < kChunkEdge; ++y) {
                        const bool here = buffer[Chunk::Index(x, y, z)] != kAirMaterial;
                        counted += here ? 1u : 0u;
                        right &= here == (cy * kChunkEdge + y < top);
                    }
                }
            }
            CHECK(right);
            CHECK(counted == solid);
        }
        CHECK(found <= highest);
        CHECK(found >= highest - 6);
    }
    CHECK(hills.HighestIn(100, 0) == std::numeric_limits<i32>::min());
}

TEST_CASE("Deep down the hills are stone, and only there", "[voxel][hills]") {
    const Hills hills(kLand);
    std::vector<MaterialId> buffer(static_cast<size_t>(kChunkVolume));
    u32 deep = 0, others = 0;
    for (i32 cz = -31; cz < 31; cz += 5) {
        for (i32 cx = -38; cx < 38; cx += 3) {
            for (i32 cy = -1; cy < 8; ++cy) {
                std::fill(buffer.begin(), buffer.end(), kAirMaterial);
                (void)hills.Fill({cx, cy, cz}, buffer);
                const bool all = std::ranges::all_of(buffer, [](MaterialId m) { return m == materials::Stone; });
                if (hills.IsStone({cx, cy, cz})) {
                    CHECK(all);
                    ++deep;
                } else {
                    others += all ? 1u : 0u;
                }
            }
        }
    }
    CHECK(deep > 100);
    CHECK(others < deep / 4); // it finds most of them
    CHECK_FALSE(hills.IsStone({200, -1, 0}));
}

TEST_CASE("Hills map", "[.map]") {
    for (u32 seed = 1; seed <= 12; ++seed) {
        const Hills hills({-100, -100, 100, 100, 0.6f, 17, 30, seed});
        std::printf("seed %u: middle %.1f m\n", seed, hills.Top(0, 0) / 40.0);
        for (i32 z = 3800; z >= -4000; z -= 500) {
            for (i32 x = -3900; x < 4000; x += 260) {
                std::printf("%c", "0123456789ABCDEFGHIJ"[std::clamp(hills.Top(x, z) / 40, 0, 19)]);
            }
            std::printf("\n");
        }
    }
}
