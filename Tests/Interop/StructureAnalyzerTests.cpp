// Differential tests: the Rust structural analysis (through the C ABI) must find exactly the same
// falling clusters as the C++ reference implementation (FindDetachedClusters followed by
// FindOverstressedParts) on random damaged structures.

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <map>
#include <random>
#include <set>
#include <tuple>
#include <vector>

#include "Interop/StructureAnalyzer.h"
#include "Voxel/Connectivity.h"
#include "Voxel/Materials.h"
#include "Voxel/StructuralAnalysis.h"
#include "Voxel/VoxelWorld.h"

using namespace nova;
using namespace nova::voxel;

namespace {

using VoxelKey = std::tuple<i32, i32, i32>;
// kind (0 detached, 1 overstressed) -> sorted voxel lists of every cluster, sorted.
using ClusterSet = std::map<int, std::vector<std::vector<VoxelKey>>>;

void Fill(VoxelWorld& world, VoxelCoord min, VoxelCoord max, MaterialId m) {
    world.EditBox(min, max, true, [m](VoxelCoord, Voxel) { return Voxel{m}; });
}

VoxelWorld CloneWorld(const VoxelWorld& world) {
    VoxelWorld copy;
    world.ForEachChunk([&](ChunkCoord c, const Chunk& chunk) { copy.InsertChunk(c, std::make_unique<Chunk>(chunk)); });
    return copy;
}

std::vector<VoxelKey> VoxelsOf(const DetachedCluster& c) {
    std::vector<VoxelKey> out;
    for (i32 y = 0; y < c.size[1]; ++y)
        for (i32 z = 0; z < c.size[2]; ++z)
            for (i32 x = 0; x < c.size[0]; ++x)
                if (c.materials[c.Index(x, y, z)] != kAirMaterial) out.emplace_back(c.min.x + x, c.min.y + y, c.min.z + z);
    std::sort(out.begin(), out.end());
    return out;
}

void Normalize(ClusterSet& set) {
    for (auto& [kind, clusters] : set) std::sort(clusters.begin(), clusters.end());
}

// The world: stone ground filling chunk layer y = -1 (a uniform solid chunk layer, which anchors),
// random brick / concrete / wood boxes above it, then a spherical blast carved out.
VoxelWorld RandomScene(std::mt19937& rng, std::array<f64, 3>& blastCenter, f64& blastRadius) {
    VoxelWorld world;
    Fill(world, {-64, -32, -64}, {64, 0, 64}, materials::Stone);
    std::uniform_int_distribution<int> pos(-56, 48), height(0, 60), size(2, 24), thin(2, 6), mat(0, 2);
    const MaterialId structural[] = {materials::Brick, materials::Concrete, materials::Wood};
    for (int i = 0; i < 14; ++i) {
        const VoxelCoord min{pos(rng), height(rng), pos(rng)};
        // Mostly walls and slabs: one thin axis.
        std::array<int, 3> s{size(rng), size(rng), size(rng)};
        s[static_cast<size_t>(i % 3)] = thin(rng);
        Fill(world, min, {min.x + s[0], min.y + s[1], min.z + s[2]}, structural[mat(rng)]);
    }
    // A few posts so that some structures stand on the ground.
    for (int i = 0; i < 6; ++i) {
        const VoxelCoord min{pos(rng), 0, pos(rng)};
        Fill(world, min, {min.x + 3, min.y + height(rng) + 4, min.z + 3}, structural[mat(rng)]);
    }
    // A cantilever: a post with a beam reaching 20..110 voxels out (often beyond its span).
    std::uniform_int_distribution<int> rootX(-56, 8), beamLength(20, 110);
    const VoxelCoord root{rootX(rng), 0, pos(rng)};
    const int length = beamLength(rng);
    const MaterialId beamMaterial = structural[mat(rng)];
    Fill(world, root, {root.x + 4, 30, root.z + 4}, beamMaterial);
    Fill(world, {root.x, 26, root.z}, {root.x + length, 30, root.z + 4}, beamMaterial);

    std::uniform_real_distribution<f64> c(-40.0, 40.0), cy(2.0, 50.0), r(4.0, 18.0);
    blastCenter = {c(rng), cy(rng), c(rng)};
    blastRadius = r(rng);
    if (rng() % 2 == 0) {
        // Damage right above the beam: nothing is carved, but the beam is checked.
        blastCenter = {root.x + length * 0.5, 31.5, root.z + 2.0};
        blastRadius = 1.0;
    }
    const f64 r2 = blastRadius * blastRadius;
    world.EditBox({static_cast<i32>(std::floor(blastCenter[0] - blastRadius)), static_cast<i32>(std::floor(blastCenter[1] - blastRadius)),
                   static_cast<i32>(std::floor(blastCenter[2] - blastRadius))},
                  {static_cast<i32>(std::ceil(blastCenter[0] + blastRadius)) + 1, static_cast<i32>(std::ceil(blastCenter[1] + blastRadius)) + 1,
                   static_cast<i32>(std::ceil(blastCenter[2] + blastRadius)) + 1},
                  false, [&](VoxelCoord v, Voxel current) {
                      const f64 dx = v.x + 0.5 - blastCenter[0], dy = v.y + 0.5 - blastCenter[1], dz = v.z + 0.5 - blastCenter[2];
                      return dx * dx + dy * dy + dz * dz < r2 ? kAir : current;
                  });
    return world;
}

ClusterSet CppReference(VoxelWorld world, const MaterialRegistry& materials, const std::array<f64, 3>& center, f64 radius,
                        i32 groundY) {
    ClusterSet result;
    const auto known = [](ChunkCoord) { return true; };
    const auto seeds = CollectExposedSolidInSphere(world, center, radius + 2.0);
    ConnectivitySettings cs;
    cs.groundY = groundY;
    for (const DetachedCluster& c : FindDetachedClusters(world, seeds, cs, known)) {
        result[0].push_back(VoxelsOf(c));
        for (const auto& [x, y, z] : result[0].back()) world.SetVoxel({x, y, z}, kAir); // as the debris system does
    }
    StressSettings ss;
    ss.groundY = groundY;
    for (const DetachedCluster& c : FindOverstressedParts(world, seeds, materials, ss, known)) {
        result[1].push_back(VoxelsOf(c));
    }
    Normalize(result);
    return result;
}

ClusterSet RustAnalysis(const VoxelWorld& world, const MaterialRegistry& materials, const std::array<f64, 3>& center,
                        f64 radius, i32 groundY, interop::StructureResult* outResult = nullptr) {
    // Region: every chunk with content plus a margin; outside is air on all sides, like the
    // missing chunks the C++ reference sees.
    auto snapshot = interop::StructureSnapshot::Capture(world, {-4, -2, -4}, {8, 6, 8}, true, [](ChunkCoord) { return true; });
    snapshot.openFaces = 0x3F;
    const auto classes = interop::StructureClassTable::FromMaterials(materials);
    auto analyzer = interop::StructureAnalyzer::Create();
    REQUIRE(analyzer.has_value());
    const interop::StructureDamage damage{center, radius + 2.0};
    const auto analyzed = (*analyzer)->Analyze(snapshot, classes,
                                               {.groundY = groundY, .maxClusterVoxels = 150'000, .maxStructureVoxels = 300'000, .checkLoads = false},
                                               std::span(&damage, 1));
    REQUIRE(analyzed.has_value());
    ClusterSet result;
    for (const auto& c : analyzed->clusters) {
        std::vector<VoxelKey> voxels;
        for (const VoxelCoord& v : c.voxels) voxels.emplace_back(v.x, v.y, v.z);
        std::sort(voxels.begin(), voxels.end());
        result[c.kind == interop::StructureCluster::Kind::Detached ? 0 : 1].push_back(std::move(voxels));
    }
    Normalize(result);
    if (outResult) *outResult = *analyzed;
    return result;
}

size_t CountVoxels(const ClusterSet& set, int kind) {
    size_t n = 0;
    if (const auto it = set.find(kind); it != set.end())
        for (const auto& c : it->second) n += c.size();
    return n;
}

} // namespace

TEST_CASE("Material classes for the Rust analysis", "[interop][structure]") {
    const MaterialRegistry materials = MaterialRegistry::CreateDefault();
    const auto table = interop::StructureClassTable::FromMaterials(materials);
    CHECK(table.materialClass[kAirMaterial] == 0);
    CHECK(table.materialClass[materials::Stone] == 1);
    CHECK(table.materialClass[materials::Dirt] == 1);
    CHECK(table.materialClass[60000] == 1); // unknown ids count as ground
    const u8 brick = table.materialClass[materials::Brick];
    CHECK(brick >= 2);
    CHECK(table.maxSpan[brick] == 40);
    CHECK(table.maxSpan[table.materialClass[materials::Concrete]] == 80);
}

TEST_CASE("Rust structural analysis matches the C++ reference on random damaged structures", "[interop][structure]") {
    const MaterialRegistry materials = MaterialRegistry::CreateDefault();
    size_t detachedTotal = 0, overstressedTotal = 0;
    for (u32 seed = 1; seed <= 30; ++seed) {
        std::mt19937 rng(seed);
        std::array<f64, 3> center{};
        f64 radius = 0.0;
        const VoxelWorld world = RandomScene(rng, center, radius);
        const ClusterSet expected = CppReference(CloneWorld(world), materials, center, radius, -48);
        const ClusterSet actual = RustAnalysis(world, materials, center, radius, -48);
        INFO("scene " << seed << ": C++ " << CountVoxels(expected, 0) << " detached / " << CountVoxels(expected, 1)
                      << " overstressed voxels, Rust " << CountVoxels(actual, 0) << " / " << CountVoxels(actual, 1));
        CHECK(actual == expected);
        detachedTotal += CountVoxels(expected, 0);
        overstressedTotal += CountVoxels(expected, 1);
    }
    // The random scenes must actually exercise both kinds of collapse.
    CHECK(detachedTotal > 0);
    CHECK(overstressedTotal > 0);
}

TEST_CASE("Unloaded chunks in a snapshot anchor what touches them", "[interop][structure]") {
    // A brick slab floating at y = 40..44 with one end inside an unloaded chunk: not detached.
    const MaterialRegistry materials = MaterialRegistry::CreateDefault();
    VoxelWorld world;
    Fill(world, {-64, -32, -64}, {64, 0, 64}, materials::Stone);
    Fill(world, {0, 40, 0}, {40, 44, 4}, materials::Brick);
    auto snapshot = interop::StructureSnapshot::Capture(world, {-2, -1, -2}, {4, 3, 4}, true,
                                                        [](ChunkCoord c) { return c.x != 1; }); // chunk x = 1 unloaded
    const auto classes = interop::StructureClassTable::FromMaterials(materials);
    auto analyzer = interop::StructureAnalyzer::Create();
    REQUIRE(analyzer.has_value());
    const interop::StructureDamage damage{{10.0, 42.0, 2.0}, 12.0};
    const auto result = (*analyzer)->Analyze(snapshot, classes, {}, std::span(&damage, 1));
    REQUIRE(result.has_value());
    for (const auto& c : result->clusters) {
        CHECK(c.kind != interop::StructureCluster::Kind::Detached);
    }
}

TEST_CASE("A snapshot taken in parts equals one taken at once", "[structure]") {
    VoxelWorld world;
    world.EditBox({-40, -10, -40}, {40, 30, 40}, true, [](VoxelCoord v, Voxel) { return Voxel{static_cast<MaterialId>(1 + (v.x & 1))}; });
    const auto known = [](ChunkCoord c) { return c.x != 1; };
    const auto whole = interop::StructureSnapshot::Capture(world, {-3, -2, -3}, {6, 4, 7}, true, known);
    auto parts = interop::StructureSnapshot::Begin({-3, -2, -3}, {6, 4, 7}, true);
    int calls = 1;
    while (!parts.Continue(world, known, 0.0)) {
        ++calls;
    }
    CHECK(calls > 1);
    CHECK(parts.chunks == whole.chunks);
    CHECK(parts.unknown == whole.unknown);
    CHECK(parts.versions == whole.versions);
    CHECK(whole.MaterialAt({-39, 0, 5}) == 2);
    CHECK(whole.MaterialAt({-39, 100, 5}) == kAirMaterial);
}
