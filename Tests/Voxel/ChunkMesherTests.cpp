#include <catch2/catch_test_macros.hpp>

#include <array>
#include <map>
#include <random>

#include "ReferenceMesher.h"
#include "Voxel/ChunkMesher.h"
#include "Voxel/VoxelWorld.h"

using namespace nova;
using namespace nova::voxel;

namespace {

ChunkMeshData Mesh(const VoxelWorld& world, ChunkCoord coord, MeshingAlgorithm algorithm) {
    ChunkNeighborhood neighborhood;
    neighborhood.Gather(world, coord);
    ChunkMeshData mesh;
    MeshChunk(neighborhood, algorithm, mesh);
    return mesh;
}

// Total face area in voxel faces (a 3x2 quad counts 6).
long long SurfaceArea(const ChunkMeshData& mesh) {
    long long area = 0;
    for (size_t q = 0; q < mesh.vertices.size(); q += 4) {
        const auto a = UnpackChunkVertex(mesh.vertices[q]);
        const auto c = UnpackChunkVertex(mesh.vertices[q + 2]);
        const long long dx = std::abs(static_cast<long long>(c.x) - a.x);
        const long long dy = std::abs(static_cast<long long>(c.y) - a.y);
        const long long dz = std::abs(static_cast<long long>(c.z) - a.z);
        // One of the three is zero (the quad is axis aligned); multiply the other two.
        area += (dx == 0 ? 1 : dx) * (dy == 0 ? 1 : dy) * (dz == 0 ? 1 : dz);
    }
    return area;
}

std::map<Face, int> QuadsPerFace(const ChunkMeshData& mesh) {
    std::map<Face, int> counts;
    for (size_t q = 0; q < mesh.vertices.size(); q += 4) {
        ++counts[UnpackChunkVertex(mesh.vertices[q]).face];
    }
    return counts;
}

void FillBox(VoxelWorld& world, VoxelCoord min, VoxelCoord max, Voxel voxel) {
    for (int y = min.y; y < max.y; ++y) {
        for (int z = min.z; z < max.z; ++z) {
            for (int x = min.x; x < max.x; ++x) {
                world.SetVoxel({x, y, z}, voxel);
            }
        }
    }
}

} // namespace

TEST_CASE("Vertex packing round-trips", "[voxel][mesher]") {
    const ChunkVertex v = PackChunkVertex(32, 17, 0, Face::NegZ, 513);
    const auto u = UnpackChunkVertex(v);
    CHECK(u.x == 32);
    CHECK(u.y == 17);
    CHECK(u.z == 0);
    CHECK(u.face == Face::NegZ);
    CHECK(u.material == 513);
}

TEST_CASE("An empty chunk produces no mesh", "[voxel][mesher]") {
    VoxelWorld world;
    CHECK(Mesh(world, {0, 0, 0}, MeshingAlgorithm::Greedy).IsEmpty());
}

TEST_CASE("A single voxel produces six outward, clockwise quads", "[voxel][mesher]") {
    VoxelWorld world;
    world.SetVoxel({4, 5, 6}, Voxel{2});

    for (const auto algorithm : {MeshingAlgorithm::Naive, MeshingAlgorithm::Greedy}) {
        const ChunkMeshData mesh = Mesh(world, {0, 0, 0}, algorithm);
        REQUIRE(mesh.QuadCount() == 6);
        CHECK(QuadsPerFace(mesh).size() == 6);
        CHECK(mesh.boundsMin == std::array<nova::u32, 3>{4, 5, 6});
        CHECK(mesh.boundsMax == std::array<nova::u32, 3>{5, 6, 7});

        for (size_t q = 0; q < mesh.vertices.size(); q += 4) {
            const auto p0 = UnpackChunkVertex(mesh.vertices[q]);
            const auto p1 = UnpackChunkVertex(mesh.vertices[q + 1]);
            const auto p2 = UnpackChunkVertex(mesh.vertices[q + 2]);
            CHECK(p0.material == 2);
            // cross(p1 - p0, p2 - p0) must point along the face normal: with Direct3D's
            // default (clockwise = front) this is what makes the face visible from outside.
            const int ax = static_cast<int>(p1.x) - static_cast<int>(p0.x);
            const int ay = static_cast<int>(p1.y) - static_cast<int>(p0.y);
            const int az = static_cast<int>(p1.z) - static_cast<int>(p0.z);
            const int bx = static_cast<int>(p2.x) - static_cast<int>(p0.x);
            const int by = static_cast<int>(p2.y) - static_cast<int>(p0.y);
            const int bz = static_cast<int>(p2.z) - static_cast<int>(p0.z);
            const std::array<int, 3> cross = {ay * bz - az * by, az * bx - ax * bz, ax * by - ay * bx};
            CHECK(cross == kFaceNormals[static_cast<size_t>(p0.face)]);
        }
    }
}

TEST_CASE("Greedy meshing merges coplanar faces, naive does not", "[voxel][mesher]") {
    VoxelWorld world;
    FillBox(world, {0, 0, 0}, {4, 1, 1}, Voxel{1}); // 4 x 1 x 1 bar

    const ChunkMeshData naive = Mesh(world, {0, 0, 0}, MeshingAlgorithm::Naive);
    const ChunkMeshData greedy = Mesh(world, {0, 0, 0}, MeshingAlgorithm::Greedy);
    CHECK(naive.QuadCount() == 18); // 4 voxels * 4 long sides + 2 caps
    CHECK(greedy.QuadCount() == 6);
    CHECK(SurfaceArea(naive) == 18);
    CHECK(SurfaceArea(greedy) == 18);
}

TEST_CASE("A full chunk greedy-meshes to one quad per side", "[voxel][mesher]") {
    VoxelWorld world;
    auto chunk = std::make_unique<Chunk>();
    chunk->Fill(Voxel{1});
    world.InsertChunk({0, 0, 0}, std::move(chunk));

    const ChunkMeshData greedy = Mesh(world, {0, 0, 0}, MeshingAlgorithm::Greedy);
    CHECK(greedy.QuadCount() == 6);
    CHECK(SurfaceArea(greedy) == 6LL * kChunkArea);

    const ChunkMeshData naive = Mesh(world, {0, 0, 0}, MeshingAlgorithm::Naive);
    CHECK(naive.QuadCount() == 6u * kChunkArea);
}

TEST_CASE("Different materials are never merged", "[voxel][mesher]") {
    VoxelWorld world;
    world.SetVoxel({0, 0, 0}, Voxel{1});
    world.SetVoxel({1, 0, 0}, Voxel{2});
    const ChunkMeshData greedy = Mesh(world, {0, 0, 0}, MeshingAlgorithm::Greedy);
    CHECK(greedy.QuadCount() == 10); // two cubes sharing one hidden face pair
    CHECK(SurfaceArea(greedy) == 10);
}

TEST_CASE("Faces against a solid neighbouring chunk are hidden", "[voxel][mesher]") {
    VoxelWorld world;
    for (const ChunkCoord c : {ChunkCoord{0, 0, 0}, ChunkCoord{1, 0, 0}}) {
        auto chunk = std::make_unique<Chunk>();
        chunk->Fill(Voxel{1});
        world.InsertChunk(c, std::move(chunk));
    }
    const ChunkMeshData mesh = Mesh(world, {0, 0, 0}, MeshingAlgorithm::Greedy);
    const auto perFace = QuadsPerFace(mesh);
    CHECK(mesh.QuadCount() == 5);
    CHECK_FALSE(perFace.contains(Face::PosX)); // shared wall with chunk (1,0,0)
    CHECK(perFace.contains(Face::NegX));
}

TEST_CASE("Checkerboard worst case stays within kMaxQuadsPerChunk", "[voxel][mesher]") {
    auto chunk = std::make_unique<Chunk>();
    for (int y = 0; y < kChunkEdge; ++y) {
        for (int z = 0; z < kChunkEdge; ++z) {
            for (int x = 0; x < kChunkEdge; ++x) {
                if ((x + y + z) % 2 == 0) {
                    chunk->Set(x, y, z, Voxel{1});
                }
            }
        }
    }
    VoxelWorld world;
    world.InsertChunk({0, 0, 0}, std::move(chunk));
    const ChunkMeshData mesh = Mesh(world, {0, 0, 0}, MeshingAlgorithm::Greedy);
    CHECK(mesh.QuadCount() == kMaxQuadsPerChunk);
}

TEST_CASE("Ambient occlusion: a lone cube is unoccluded, an inner corner is darkened", "[voxel][mesher][ao]") {
    VoxelWorld world;
    FillBox(world, {4, 4, 4}, {5, 5, 5}, Voxel{1});
    const ChunkMeshData lone = Mesh(world, {0, 0, 0}, MeshingAlgorithm::Greedy);
    for (const ChunkVertex& v : lone.vertices) {
        CHECK(UnpackChunkVertex(v).ao == 3u);
    }

    // A floor with a wall standing on it: floor vertices along the wall's foot are occluded.
    VoxelWorld corner;
    FillBox(corner, {0, 0, 0}, {10, 1, 10}, Voxel{1}); // floor, top face at y = 1
    FillBox(corner, {0, 1, 5}, {10, 6, 6}, Voxel{1});  // wall along x at z = 5
    const ChunkMeshData mesh = Mesh(corner, {0, 0, 0}, MeshingAlgorithm::Greedy);
    bool sawOccludedFloor = false;
    bool sawOpenFloor = false;
    for (const ChunkVertex& v : mesh.vertices) {
        const auto u = UnpackChunkVertex(v);
        if (u.face != Face::PosY || u.y != 1) {
            continue;
        }
        if (u.z == 5 || u.z == 6) {
            CHECK(u.ao < 3u); // at the foot of the wall
            sawOccludedFloor = true;
        }
        if (u.z == 0 || u.z == 10) {
            sawOpenFloor |= u.ao == 3u;
        }
    }
    CHECK(sawOccludedFloor);
    CHECK(sawOpenFloor);
    // Surface area is unchanged by AO (it only splits quads, never adds faces).
    CHECK(SurfaceArea(mesh) == SurfaceArea(Mesh(corner, {0, 0, 0}, MeshingAlgorithm::Naive)));
}

TEST_CASE("The bit-mask mesher gives exactly what the simple one gives", "[voxel][mesher]") {
    std::mt19937 random(20261222);
    const auto pick = [&](int n) { return static_cast<int>(random() % static_cast<unsigned>(n)); };
    for (int scene = 0; scene < 60; ++scene) {
        VoxelWorld world;
        if (scene % 3 == 0) { // noise, sparse to dense, over the chunk borders too
            const int share = 1 + pick(99);
            for (int y = -1; y <= 32; ++y) {
                for (int z = -1; z <= 32; ++z) {
                    for (int x = -1; x <= 32; ++x) {
                        if (pick(100) < share) {
                            world.SetVoxel({x, y, z}, Voxel{static_cast<MaterialId>(1 + pick(3))});
                        }
                    }
                }
            }
        } else { // boxes, some of them carved out again
            for (int box = 0; box < 14; ++box) {
                const VoxelCoord min{pick(34) - 2, pick(34) - 2, pick(34) - 2};
                const VoxelCoord max{min.x + 1 + pick(36), min.y + 1 + pick(12), min.z + 1 + pick(36)};
                FillBox(world, min, max, box % 4 == 3 ? kAir : Voxel{static_cast<MaterialId>(1 + pick(4))});
            }
        }
        ChunkNeighborhood neighborhood;
        neighborhood.Gather(world, {0, 0, 0});
        for (const MeshingAlgorithm algorithm : {MeshingAlgorithm::Greedy, MeshingAlgorithm::Naive}) {
            ChunkMeshData expected, actual;
            reference::MeshChunk(neighborhood, algorithm, expected);
            MeshChunk(neighborhood, algorithm, actual);
            REQUIRE(actual.vertices.size() == expected.vertices.size());
            REQUIRE(std::equal(actual.vertices.begin(), actual.vertices.end(), expected.vertices.begin(),
                               [](ChunkVertex a, ChunkVertex b) { return a.position == b.position && a.attributes == b.attributes; }));
            REQUIRE(actual.boundsMin == expected.boundsMin);
            REQUIRE(actual.boundsMax == expected.boundsMax);
            // The renderer skips faces that look away, so it relies on this order.
            REQUIRE(std::is_sorted(actual.vertices.begin(), actual.vertices.end(), [](ChunkVertex a, ChunkVertex b) {
                return UnpackChunkVertex(a).face < UnpackChunkVertex(b).face;
            }));
        }
    }
}

TEST_CASE("A coarse mesh covers the exact one, and leaves no gap to its neighbours", "[voxel][mesher]") {
    std::mt19937 random(20261224);
    const auto pick = [&](int n) { return static_cast<int>(random() % static_cast<unsigned>(n)); };
    for (int scene = 0; scene < 12; ++scene) {
        VoxelWorld world;
        const auto height = [&, a = pick(20), b = 1 + pick(5), c = 1 + pick(7)](int x, int z) { return 4 + a + (x + 40) / b % 7 + (z + 40) / c % 5; };
        for (int z = -33; z <= 65; ++z) {
            for (int x = -33; x <= 65; ++x) {
                FillBox(world, {x, -3, z}, {x + 1, height(x, z), z + 1}, Voxel{static_cast<MaterialId>(1 + (x + z + 80) / 9 % 3)});
            }
        }
        ChunkNeighborhood neighborhood;
        neighborhood.Gather(world, {0, 0, 0});
        const ChunkMeshData exact = Mesh(world, {0, 0, 0}, MeshingAlgorithm::Greedy);
        size_t quads = exact.QuadCount();
        for (u32 level = 0; level <= kMaxMeshLevel; ++level) {
            ChunkMeshData mesh;
            MeshChunkCoarse(neighborhood, level, mesh);
            REQUIRE_FALSE(mesh.IsEmpty());
            CHECK(mesh.QuadCount() <= quads);
            quads = mesh.QuadCount();
            if (level == 0) {
                CHECK(mesh.vertices.size() == exact.vertices.size());
            }
            const u32 cell = 1u << level;
            // The uppermost face over every column, and which parts of the side at x = 32 are shut.
            std::array<u32, static_cast<size_t>(kChunkArea)> top{};
            std::array<bool, static_cast<size_t>(kChunkArea)> side{};
            bool onGrid = true;
            for (size_t q = 0; q < mesh.vertices.size(); q += 4) {
                std::array<u32, 3> lo{99, 99, 99}, hi{0, 0, 0};
                for (size_t k = 0; k < 4; ++k) {
                    const auto v = UnpackChunkVertex(mesh.vertices[q + k]);
                    const std::array<u32, 3> p{v.x, v.y, v.z};
                    for (size_t a = 0; a < 3; ++a) {
                        onGrid &= p[a] % cell == 0 && p[a] <= 32u;
                        lo[a] = std::min(lo[a], p[a]);
                        hi[a] = std::max(hi[a], p[a]);
                    }
                }
                const Face face = UnpackChunkVertex(mesh.vertices[q]).face;
                if (face == Face::PosY) {
                    for (u32 z = lo[2]; z < hi[2]; ++z) {
                        for (u32 x = lo[0]; x < hi[0]; ++x) {
                            top[x + z * 32u] = std::max(top[x + z * 32u], hi[1]);
                        }
                    }
                } else if (face == Face::PosX && lo[0] == 32u) {
                    for (u32 y = lo[1]; y < hi[1]; ++y) {
                        for (u32 z = lo[2]; z < hi[2]; ++z) {
                            side[z + y * 32u] = true;
                        }
                    }
                }
            }
            CHECK(onGrid);
            bool covers = true, near = true, shut = true;
            for (int z = 0; z < kChunkEdge; ++z) {
                for (int x = 0; x < kChunkEdge; ++x) {
                    const u32 is = static_cast<u32>(height(x, z)), drawn = top[static_cast<size_t>(x + z * 32)];
                    covers &= drawn >= is;
                    near &= drawn <= is + cell - 1 + 12; // the bumps are 12 high in all
                }
                // Next to it the ground is height(32, z): what the mesh shows above that must have a wall.
                const u32 next = static_cast<u32>(height(32, z));
                for (u32 y = next; y < top[static_cast<size_t>(31 + z * 32)]; ++y) {
                    shut &= side[static_cast<size_t>(z) + y * 32u];
                }
            }
            CHECK(covers);
            CHECK(near);
            CHECK(shut);
        }
    }
}
