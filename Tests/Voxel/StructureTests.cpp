// Box decomposition (collision shapes) and connectivity (what falls down).

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <vector>

#include "Voxel/BoxDecomposition.h"
#include "Voxel/Connectivity.h"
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

ChunkKnownFunction AllKnown() {
    return [](ChunkCoord) { return true; };
}

} // namespace

TEST_CASE("Box decomposition covers every solid voxel exactly once", "[voxel][boxes]") {
    const std::array<int, 3> dims{7, 5, 6};
    std::vector<MaterialId> grid(7 * 5 * 6, kAirMaterial);
    for (size_t i = 0; i < grid.size(); ++i) {
        grid[i] = (i * 37 % 11) < 7 ? static_cast<MaterialId>(1 + i % 2) : kAirMaterial;
    }
    for (const bool split : {false, true}) {
        const auto boxes = DecomposeIntoBoxes(grid, dims, split);
        std::vector<int> covered(grid.size(), 0);
        for (const VoxelBox& b : boxes) {
            for (int y = b.min[1]; y < b.max[1]; ++y)
                for (int z = b.min[2]; z < b.max[2]; ++z)
                    for (int x = b.min[0]; x < b.max[0]; ++x) {
                        const size_t i = static_cast<size_t>(x + 7 * (z + 6 * y));
                        ++covered[i];
                        CHECK(grid[i] != kAirMaterial);
                        if (split) CHECK(grid[i] == b.material);
                    }
        }
        for (size_t i = 0; i < grid.size(); ++i) {
            CHECK(covered[i] == (grid[i] != kAirMaterial ? 1 : 0));
        }
    }
}

TEST_CASE("A solid block becomes a single box", "[voxel][boxes]") {
    const std::vector<MaterialId> grid(4 * 3 * 2, 5);
    const auto boxes = DecomposeIntoBoxes(grid, {4, 3, 2}, true);
    REQUIRE(boxes.size() == 1);
    CHECK(boxes[0].Volume() == 24);
    CHECK(boxes[0].material == 5);
}

TEST_CASE("A pillar standing on the ground is anchored", "[voxel][connectivity]") {
    VoxelWorld world;
    Fill(world, {-16, -60, -16}, {16, -40, 16}, 1); // ground slab, reaches below groundY
    Fill(world, {0, -40, 0}, {4, 0, 4}, 7);        // pillar on top
    const auto seeds = AllSolid(world, {0, -10, 0}, {4, -9, 4});
    CHECK(FindDetachedClusters(world, seeds, {}, AllKnown()).empty());
}

TEST_CASE("Cutting a pillar at its base detaches the top", "[voxel][connectivity]") {
    VoxelWorld world;
    Fill(world, {-16, -60, -16}, {16, -40, 16}, 1);
    Fill(world, {0, -40, 0}, {4, 0, 4}, 7);
    Fill(world, {0, -30, 0}, {4, -28, 4}, 0); // cut through: 2 voxel gap

    const auto seeds = AllSolid(world, {-1, -32, -1}, {5, -26, 5});
    const auto clusters = FindDetachedClusters(world, seeds, {}, AllKnown());
    REQUIRE(clusters.size() == 1);
    const DetachedCluster& top = clusters[0];
    CHECK(top.min == VoxelCoord{0, -28, 0});
    CHECK(top.size == std::array<int, 3>{4, 28, 4});
    CHECK(top.voxelCount == 4u * 28u * 4u);
    CHECK(top.materials[top.Index(1, 5, 2)] == 7);
}

TEST_CASE("A beam held by one remaining support stays up", "[voxel][connectivity]") {
    VoxelWorld world;
    Fill(world, {-16, -60, -16}, {40, -40, 16}, 1);
    Fill(world, {0, -40, 0}, {2, -20, 2}, 7);   // left post
    Fill(world, {20, -40, 0}, {22, -20, 2}, 7); // right post
    Fill(world, {0, -20, 0}, {22, -18, 2}, 6);  // beam across
    Fill(world, {0, -35, 0}, {2, -33, 2}, 0);   // cut the left post only
    const auto seeds = AllSolid(world, {-1, -36, -1}, {3, -32, 3});
    CHECK(FindDetachedClusters(world, seeds, {}, AllKnown()).empty());
}

TEST_CASE("Unknown chunks and oversized components count as anchored", "[voxel][connectivity]") {
    VoxelWorld world;
    Fill(world, {0, 0, 0}, {4, 8, 4}, 7); // floating block, no ground at all
    const auto seeds = AllSolid(world, {0, 0, 0}, {4, 1, 4});

    CHECK(FindDetachedClusters(world, seeds, {}, AllKnown()).size() == 1);
    CHECK(FindDetachedClusters(world, seeds, {}, [](ChunkCoord c) { return c.y != -1; }).empty());
    CHECK(FindDetachedClusters(world, seeds, {.maxClusterVoxels = 50, .groundY = -48}, AllKnown()).empty());
}

TEST_CASE("Chunk versions change with every content change", "[voxel][edit]") {
    VoxelWorld world;
    CHECK(world.Version({0, 0, 0}) == 0);
    world.SetVoxel({1, 1, 1}, Voxel{2});
    const auto v1 = world.Version({0, 0, 0});
    CHECK(v1 != 0);
    world.SetVoxel({1, 2, 1}, Voxel{2});
    CHECK(world.Version({0, 0, 0}) != v1);
    world.RemoveChunk({0, 0, 0});
    CHECK(world.Version({0, 0, 0}) == 0);
}

TEST_CASE("Fragments left floating inside a crater are found (regression)", "[voxel][connectivity]") {
    // A ground slab, a tall pillar, and a blast that cut the pillar but left a small fragment
    // hanging inside the blast sphere. Seeding the whole sphere must report both the pillar top
    // and the fragment as detached; seeding only the outer shell missed the fragment, which then
    // held the falling pillar up in mid-air.
    VoxelWorld world;
    Fill(world, {-32, -60, -32}, {32, -40, 32}, 1);
    Fill(world, {0, -40, 0}, {4, 40, 4}, 7);
    Fill(world, {-12, -36, -12}, {16, 0, 16}, 0); // the crater
    Fill(world, {1, -20, 1}, {3, -18, 3}, 7);    // a 2x2x2 fragment left near the crater's center

    const auto seeds = CollectExposedSolidInSphere(world, {2.0, -18.0, 2.0}, 20.0 + 2.0);
    for (const VoxelCoord& s : seeds) {
        const bool exposed = !world.GetVoxel({s.x + 1, s.y, s.z}).IsSolid() || !world.GetVoxel({s.x - 1, s.y, s.z}).IsSolid() ||
                             !world.GetVoxel({s.x, s.y + 1, s.z}).IsSolid() || !world.GetVoxel({s.x, s.y - 1, s.z}).IsSolid() ||
                             !world.GetVoxel({s.x, s.y, s.z + 1}).IsSolid() || !world.GetVoxel({s.x, s.y, s.z - 1}).IsSolid();
        CHECK(exposed);
    }
    const auto clusters = FindDetachedClusters(world, seeds, {}, AllKnown());
    REQUIRE(clusters.size() == 2);
    const bool hasFragment = std::any_of(clusters.begin(), clusters.end(), [](const DetachedCluster& c) {
        return c.voxelCount == 8 && c.min == VoxelCoord{1, -20, 1};
    });
    const bool hasPillarTop = std::any_of(clusters.begin(), clusters.end(), [](const DetachedCluster& c) {
        return c.min == VoxelCoord{0, 0, 0} && c.size == std::array<int, 3>{4, 40, 4};
    });
    CHECK(hasFragment);
    CHECK(hasPillarTop);
}