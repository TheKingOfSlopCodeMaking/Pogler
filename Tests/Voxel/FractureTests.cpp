// Shattering debris into Voronoi fragments.

#include <cmath>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <span>
#include <vector>

#include "Voxel/BoxDecomposition.h"
#include "Voxel/Fracture.h"
#include "Voxel/Materials.h"

using namespace nova;
using namespace nova::voxel;

namespace {

DetachedCluster SolidBox(i32 sx, i32 sy, i32 sz, MaterialId m) {
    DetachedCluster c;
    c.size = {sx, sy, sz};
    c.materials.assign(static_cast<size_t>(sx) * sy * sz, m);
    c.voxelCount = c.materials.size();
    return c;
}

bool IsConnected(const DetachedCluster& f) {
    std::vector<bool> seen(f.materials.size(), false);
    std::vector<std::array<i32, 3>> stack;
    for (i32 y = 0; y < f.size[1] && stack.empty(); ++y)
        for (i32 z = 0; z < f.size[2] && stack.empty(); ++z)
            for (i32 x = 0; x < f.size[0] && stack.empty(); ++x)
                if (f.materials[f.Index(x, y, z)] != kAirMaterial) {
                    stack.push_back({x, y, z});
                    seen[f.Index(x, y, z)] = true;
                }
    u64 reached = 0;
    constexpr std::array<std::array<i32, 3>, 6> steps = {{{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}}};
    while (!stack.empty()) {
        const auto v = stack.back();
        stack.pop_back();
        ++reached;
        for (const auto& s : steps) {
            const i32 x = v[0] + s[0], y = v[1] + s[1], z = v[2] + s[2];
            if (x < 0 || y < 0 || z < 0 || x >= f.size[0] || y >= f.size[1] || z >= f.size[2]) continue;
            const size_t i = f.Index(x, y, z);
            if (!seen[i] && f.materials[i] != kAirMaterial) {
                seen[i] = true;
                stack.push_back({x, y, z});
            }
        }
    }
    return reached == f.voxelCount;
}

} // namespace

TEST_CASE("Fracture keeps every voxel exactly once, in connected fragments", "[voxel][fracture]") {
    const DetachedCluster piece = SolidBox(20, 12, 16, materials::Stone);
    const auto fragments = SplitIntoFragments(piece, 6, 42);
    REQUIRE(fragments.size() >= 6);

    std::vector<int> owners(piece.materials.size(), 0);
    u64 total = 0;
    for (const DetachedCluster& f : fragments) {
        CHECK(IsConnected(f));
        u64 counted = 0;
        for (i32 y = 0; y < f.size[1]; ++y)
            for (i32 z = 0; z < f.size[2]; ++z)
                for (i32 x = 0; x < f.size[0]; ++x)
                    if (f.materials[f.Index(x, y, z)] != kAirMaterial) {
                        ++counted;
                        ++owners[piece.Index(f.min.x + x, f.min.y + y, f.min.z + z)];
                    }
        CHECK(counted == f.voxelCount);
        total += f.voxelCount;
    }
    CHECK(total == piece.voxelCount);
    for (const int o : owners) {
        CHECK(o == 1);
    }
}

TEST_CASE("Fracture is deterministic for a seed", "[voxel][fracture]") {
    const DetachedCluster piece = SolidBox(10, 10, 10, materials::Brick);
    const auto a = SplitIntoFragments(piece, 4, 7);
    const auto b = SplitIntoFragments(piece, 4, 7);
    REQUIRE(a.size() == b.size());
    for (size_t i = 0; i < a.size(); ++i) {
        CHECK(a[i].min == b[i].min);
        CHECK(a[i].voxelCount == b[i].voxelCount);
        CHECK(a[i].materials == b[i].materials);
    }
}

TEST_CASE("Fracture of a hollow piece splits disconnected cell parts", "[voxel][fracture]") {
    // A ring (hollow square) cut into 2 cells: Voronoi cells of a ring can each hold two
    // separate arcs, which must come out as separate fragments.
    DetachedCluster ring = SolidBox(16, 2, 16, materials::Stone);
    u64 removed = 0;
    for (i32 y = 0; y < 2; ++y)
        for (i32 z = 3; z < 13; ++z)
            for (i32 x = 3; x < 13; ++x) {
                ring.materials[ring.Index(x, y, z)] = kAirMaterial;
                ++removed;
            }
    ring.voxelCount -= removed;
    const auto fragments = SplitIntoFragments(ring, 2, 3);
    u64 total = 0;
    for (const auto& f : fragments) {
        CHECK(IsConnected(f));
        total += f.voxelCount;
    }
    CHECK(total == ring.voxelCount);
    CHECK(fragments.size() >= 2);
}

TEST_CASE("Fracture keeps materials", "[voxel][fracture]") {
    DetachedCluster piece = SolidBox(8, 8, 8, materials::Brick);
    for (i32 z = 0; z < 8; ++z)
        for (i32 x = 0; x < 8; ++x) piece.materials[piece.Index(x, 0, z)] = materials::Concrete;
    u64 concrete = 0;
    for (const auto& f : SplitIntoFragments(piece, 3, 11))
        for (const MaterialId m : f.materials) concrete += m == materials::Concrete ? 1u : 0u;
    CHECK(concrete == 64u);
}

TEST_CASE("Heavier pieces break at lower speeds and into more parts", "[voxel][fracture]") {
    CHECK(BreakSpeed(0.6f, 4000.0f) < BreakSpeed(0.6f, 100.0f));
    CHECK(BreakSpeed(0.6f, 100.0f) < BreakSpeed(0.6f, 5.0f));
    CHECK(BreakSpeed(0.9f, 100.0f) > BreakSpeed(0.3f, 100.0f)); // stronger materials hold longer
    const auto fragmentsAt5MetersPerSecond = [](f32 mass) { return FragmentCount(0.5f * mass * 25.0f, 0.6f, 16); };
    CHECK(fragmentsAt5MetersPerSecond(5.0f) == 2);
    CHECK(fragmentsAt5MetersPerSecond(500.0f) > 4);
    CHECK(fragmentsAt5MetersPerSecond(5000.0f) > fragmentsAt5MetersPerSecond(500.0f));
    CHECK(FragmentCount(1e9f, 0.6f, 16) == 16);
}

TEST_CASE("Fragments are smaller around the point of impact", "[voxel][fracture]") {
    DetachedCluster beam;
    beam.size = {120, 12, 12};
    beam.materials.assign(120 * 12 * 12, materials::Brick);
    beam.voxelCount = beam.materials.size();
    f64 nearSum = 0.0, farSum = 0.0;
    for (u64 seed = 1; seed <= 20; ++seed) {
        const auto fragments = SplitIntoFragments(beam, 16, seed, std::array<f32, 3>{0.0f, 6.0f, 6.0f});
        u64 total = 0;
        int nearCount = 0, farCount = 0;
        for (const DetachedCluster& f : fragments) {
            total += f.voxelCount;
            (f.min.x + f.size[0] / 2 < 60 ? nearCount : farCount) += f.voxelCount > 20 ? 1 : 0;
        }
        CHECK(total == beam.voxelCount);
        nearSum += nearCount;
        farSum += farCount;
    }
    CHECK(nearSum > farSum * 1.5);
}

namespace {

// Every solid voxel in exactly one box; returns the air in the boxes as a part of their volume.
f64 AirInCover(std::span<const MaterialId> grid, std::array<i32, 3> dims, const std::vector<VoxelBox>& boxes) {
    std::vector<int> covered(grid.size(), 0);
    f64 volume = 0;
    for (const VoxelBox& b : boxes) {
        volume += static_cast<f64>(b.Volume());
        for (i32 y = b.min[1]; y < b.max[1]; ++y)
            for (i32 z = b.min[2]; z < b.max[2]; ++z)
                for (i32 x = b.min[0]; x < b.max[0]; ++x) ++covered[static_cast<size_t>(x + dims[0] * (z + dims[2] * y))];
    }
    f64 solid = 0;
    bool exact = true;
    for (size_t i = 0; i < grid.size(); ++i) {
        solid += grid[i] != kAirMaterial ? 1 : 0;
        exact = exact && covered[i] <= 1 && (grid[i] == kAirMaterial || covered[i] == 1);
    }
    CHECK(exact);
    return 1.0 - solid / volume;
}

} // namespace

TEST_CASE("A few boxes cover a jagged piece closely", "[voxel][fracture]") {
    // A ball: hundreds of boxes when exact.
    const std::array<i32, 3> dims{40, 40, 40};
    std::vector<MaterialId> grid(40 * 40 * 40, kAirMaterial);
    for (int y = 0; y < 40; ++y)
        for (int z = 0; z < 40; ++z)
            for (int x = 0; x < 40; ++x)
                if ((x - 20) * (x - 20) + (y - 20) * (y - 20) + (z - 20) * (z - 20) < 380)
                    grid[static_cast<size_t>(x + 40 * (z + 40 * y))] = materials::Masonry;
    REQUIRE(DecomposeIntoBoxes(grid, dims, false).size() > 200);
    const auto few = CoverWithBoxes(grid, dims, 40, 0.0f);
    CHECK(few.size() == 40);
    CHECK(AirInCover(grid, dims, few) < 0.2);
    CHECK(AirInCover(grid, dims, CoverWithBoxes(grid, dims, 160, 0.0f)) < 0.1);

    // An L of two walls is exactly two boxes, and it stops there.
    std::vector<MaterialId> walls(20 * 20 * 20, kAirMaterial);
    for (int y = 0; y < 20; ++y)
        for (int z = 0; z < 20; ++z)
            for (int x = 0; x < 20; ++x)
                if (x < 3 || z < 3) walls[static_cast<size_t>(x + 20 * (z + 20 * y))] = materials::Brick;
    const auto two = CoverWithBoxes(walls, {20, 20, 20}, 40, 0.0f);
    CHECK(two.size() == 2);
    CHECK(AirInCover(walls, {20, 20, 20}, two) == 0.0);

    // A thin plate with holes stays thin.
    std::vector<MaterialId> plate(40 * 40, materials::Wood);
    for (size_t i = 0; i < plate.size(); i += 7) plate[i] = kAirMaterial;
    const auto thin = CoverWithBoxes(plate, {40, 1, 40}, 8, 0.0f);
    CHECK(thin.size() == 8);
    CHECK(AirInCover(plate, {40, 1, 40}, thin) < 0.2);

    // Single voxels far apart, fewer boxes than voxels, and nothing at all.
    std::vector<MaterialId> dots(30 * 30 * 30, kAirMaterial);
    for (size_t i = 0; i < dots.size(); i += 997) dots[i] = materials::Stone;
    AirInCover(dots, {30, 30, 30}, CoverWithBoxes(dots, {30, 30, 30}, 5, 0.0f));
    CHECK(AirInCover(dots, {30, 30, 30}, CoverWithBoxes(dots, {30, 30, 30}, 1000, 0.0f)) == 0.0);
    CHECK(CoverWithBoxes(std::vector<MaterialId>(27, kAirMaterial), {3, 3, 3}, 5, 0.0f).empty());
}
