// Large structures: whether they stand does not depend on how large they are.

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <set>

#include "Core/Time.h"
#include "Voxel/SupportGraph.h"
#include "Voxel/VoxelWorld.h"

using namespace nova;
using namespace nova::voxel;

namespace {

void Fill(VoxelWorld& world, VoxelCoord min, VoxelCoord max, MaterialId m) {
    world.EditBox(min, max, true, [m](VoxelCoord, Voxel) { return Voxel{m}; });
}

struct Site {
    VoxelWorld world;
    MaterialRegistry materials = MaterialRegistry::CreateDefault();
    SupportGraph graph{materials};

    Site() { Fill(world, {-700, -32, -320}, {700, 0, 320}, materials::Stone); }

    // A hall of masonry, 1000 x 320 x 400 voxels (25 x 8 x 10 m), with a ground floor `gap` voxels high.
    void Hall(i32 gap) {
        Fill(world, {-500, 0, -200}, {500, 320, 200}, materials::Masonry);
        for (i32 x = -480; x < 480; x += 40) {
            for (i32 z = -180; z < 180; z += 40) {
                Fill(world, {x, 20, z}, {x + 28, 300, z + 28}, kAirMaterial);
            }
        }
        if (gap > 0) {
            Fill(world, {-500, 0, -200}, {500, gap, 200}, kAirMaterial);
        }
    }
    SupportGraph::Report Look() {
        std::vector<SupportGraph::Change> changes;
        for (const ChunkCoord& c : world.TakeChangedChunks()) {
            changes.push_back({c, world.Version(c), world.ShareChunk(c)});
        }
        graph.Update(changes);
        return graph.FindFalling({.groundY = -16, .isKnown = [](ChunkCoord) { return true; }});
    }
};

} // namespace

TEST_CASE("A building stands, and falls as a whole without its ground floor", "[voxel][support]") {
    Site site;
    site.Hall(0);
    REQUIRE(site.Look().masses.empty());

    Fill(site.world, {-500, 0, -200}, {500, 70, 200}, kAirMaterial);
    const auto report = site.Look();
    REQUIRE(report.masses.size() == 1);
    REQUIRE(report.masses[0].reason == SupportGraph::Reason::Loose);
    REQUIRE(report.masses[0].voxels > 40'000'000); // far more than the exact check looks at
}

TEST_CASE("A building on a single thin post is too heavy for it", "[voxel][support]") {
    Site site;
    site.Hall(70);
    Fill(site.world, {-10, 0, -10}, {10, 70, 10}, materials::Masonry);
    const auto report = site.Look();
    REQUIRE_FALSE(report.masses.empty());
    REQUIRE(report.masses[0].voxels > 30'000'000);
}

TEST_CASE("A part that only hangs on by its side breaks off where it reaches too far", "[voxel][support]") {
    Site site;
    site.Hall(0);
    // Nothing under the middle 20 meters any more; both ends stand.
    Fill(site.world, {-400, 0, -200}, {400, 70, 200}, kAirMaterial);
    const auto report = site.Look();
    REQUIRE_FALSE(report.masses.empty());
    const SupportGraph::Mass& mass = report.masses[0];
    REQUIRE(mass.reason != SupportGraph::Reason::Loose);
    REQUIRE(mass.voxels > 15'000'000);
    REQUIRE(std::none_of(mass.parts.begin(), mass.parts.end(),
                         [](const SupportGraph::PartRef& p) { return p.chunk.x >= ChunkOf({470, 0, 0}).x; }));
}

TEST_CASE("What touches chunks that are not loaded is held by them", "[voxel][support]") {
    Site site;
    Fill(site.world, {0, 64, 0}, {64, 96, 32}, materials::Brick); // in the air, touching x = 64
    REQUIRE(site.Look().masses.size() == 1);
    const auto report = site.graph.FindFalling({.groundY = -16, .isKnown = [](ChunkCoord c) { return c.x < 2; }});
    REQUIRE(report.masses.empty());
}

TEST_CASE("Blocks of a mass hold every voxel of it once, and leave the rest", "[voxel][support]") {
    Site site;
    site.Hall(70);
    Fill(site.world, {-500, 40, 0}, {-460, 64, 30}, materials::Wood); // in the same chunks as the hall, not touching it
    Fill(site.world, {-500, 0, 0}, {-460, 40, 30}, materials::Wood);
    const auto report = site.Look();
    REQUIRE(report.masses.size() == 1);
    u64 total = 0;
    std::set<std::tuple<i32, i32, i32>> seen;
    const auto blocks = site.graph.Divide(report.masses[0], 2'000'000);
    REQUIRE(blocks.size() > 10);
    for (const auto& refs : blocks) {
        const SupportGraph::Block block = site.graph.CutOut(refs);
        REQUIRE(block.grid.voxelCount > 0);
        REQUIRE(block.grid.size[0] <= SupportGraph::kMaxBlockChunks * kChunkEdge);
        total += block.grid.voxelCount;
        for (const SupportGraph::TakenChunk& t : block.taken) {
            REQUIRE(seen.insert({t.coord.x, t.coord.y, t.coord.z}).second); // here every chunk goes to one block
            const Chunk* before = site.world.FindChunk(t.coord);
            u32 inBlock = 0;
            const VoxelCoord o = ChunkOrigin(t.coord);
            for (i32 i = 0; i < kChunkVolume; ++i) {
                const i32 x = i % 32, z = i / 32 % 32, y = i / 1024;
                const MaterialId m = block.grid.materials[block.grid.Index(o.x + x - block.grid.min.x, o.y + y - block.grid.min.y, o.z + z - block.grid.min.z)];
                const MaterialId rest = t.rest ? t.rest->Get(x, y, z).material : kAirMaterial;
                const MaterialId was = before->Get(x, y, z).material;
                if ((m != kAirMaterial && rest != kAirMaterial) || was != (m != kAirMaterial ? m : rest)) {
                    FAIL("a voxel was lost or doubled");
                }
                inBlock += m != kAirMaterial ? 1u : 0u;
            }
            REQUIRE(inBlock > 0);
            site.world.ReplaceChunk(t.coord, t.rest);
        }
    }
    REQUIRE(total == report.masses[0].voxels);
    REQUIRE(site.Look().masses.empty());
    REQUIRE(site.world.GetVoxel({-480, 20, 10}).material == materials::Wood); // stays
}

TEST_CASE("The voxels of many crumbs are found in one go", "[support]") {
    const MaterialRegistry materials;
    VoxelWorld world;
    u32 made = 0;
    for (i32 y = 0; y < 32; y += 2) { // 4096 single voxels in one chunk, none touches another
        for (i32 z = 0; z < 32; z += 2) {
            for (i32 x = 0; x < 32; x += 2) {
                world.SetVoxel({x, 100 * 32 + y, z}, Voxel{materials::Brick});
                ++made;
            }
        }
    }
    SupportGraph graph(materials);
    std::vector<SupportGraph::Change> changes;
    world.ForEachChunk([&](ChunkCoord c, const Chunk&) { changes.push_back({c, world.Version(c), world.ShareChunk(c)}); });
    graph.Update(changes);
    const SupportGraph::Report report = graph.FindFalling({.isKnown = [](ChunkCoord) { return true; }});
    REQUIRE(report.masses.size() == made);
    std::vector<SupportGraph::PartRef> parts;
    for (const SupportGraph::Mass& m : report.masses) {
        CHECK(m.reason == SupportGraph::Reason::Loose);
        parts.insert(parts.end(), m.parts.begin(), m.parts.end());
    }
    const Stopwatch clock;
    const std::vector<VoxelCoord> voxels = graph.VoxelsOf(parts);
    CHECK(clock.Elapsed() < 0.1); // labelling the chunk once per crumb took half a second and more
    CHECK(voxels.size() == made);
    for (const VoxelCoord& v : voxels) {
        CHECK(world.GetVoxel(v).material == materials::Brick);
    }
}

TEST_CASE("A part that is strong by design still needs something under it", "[support]") {
    Site site;
    Fill(site.world, {0, 0, 0}, {32, 32, 32}, materials::Brick);
    Fill(site.world, {8, 32, 8}, {12, 64, 12}, materials::Brick); // a thin post
    Fill(site.world, {-64, 64, -64}, {96, 320, 96}, materials::Brick); // far too much for it
    std::unordered_set<ChunkCoord, ChunkCoordHash> strong;
    for (i32 y = 0; y < 10; ++y) {
        for (i32 z = -2; z < 3; ++z) {
            for (i32 x = -2; x < 3; ++x) {
                strong.insert({x, y, z});
            }
        }
    }
    REQUIRE_FALSE(site.Look().masses.empty());
    const auto known = [](ChunkCoord) { return true; };
    CHECK(site.graph.FindFalling({.groundY = 16, .isKnown = known, .strong = &strong}).masses.empty());
    Fill(site.world, {8, 32, 8}, {12, 64, 12}, kAirMaterial);
    (void)site.Look(); // takes in the change
    const auto report = site.graph.FindFalling({.groundY = 16, .isKnown = known, .strong = &strong});
    REQUIRE(report.masses.size() == 1);
    CHECK(report.masses[0].reason == SupportGraph::Reason::Loose);
}

TEST_CASE("Where the load is too much the feet are crushed, and nothing is lost", "[support]") {
    Site site;
    site.Hall(70);
    Fill(site.world, {-6, 0, -6}, {6, 70, 6}, materials::Masonry); // the whole hall on one thin post
    const auto report = site.Look();
    REQUIRE(report.masses.size() == 1);
    REQUIRE(report.masses[0].reason != SupportGraph::Reason::Loose);
    u64 whole = 0, crushed = 0;
    for (const auto& refs : site.graph.Divide(report.masses[0], 2'000'000)) {
        const SupportGraph::Block block = site.graph.CutOut(refs);
        whole += block.grid.voxelCount;
        for (const DetachedCluster& c : block.crushed) {
            crushed += c.voxelCount;
        }
        for (const SupportGraph::TakenChunk& t : block.taken) {
            site.world.ReplaceChunk(t.coord, t.rest);
        }
    }
    CHECK(crushed > 0);
    CHECK(whole + crushed == report.masses[0].voxels);
    CHECK(site.Look().masses.empty());
}

TEST_CASE("The weight of a bridge goes to its piers, not to whichever part comes first", "[voxel][support]") {
    // A deck 5 m wide of prestressed concrete on two piers 20 m apart.
    Site site;
    MaterialId bridge = kAirMaterial;
    for (const MaterialDesc& m : ModelBaseMaterials()) {
        if (m.name == "bridge") {
            bridge = *site.materials.Register(m);
        }
    }
    REQUIRE(bridge != kAirMaterial);
    site.graph = SupportGraph(site.materials);
    Fill(site.world, {-700, 60, -100}, {700, 74, 100}, bridge);
    for (const i32 x : {-400, 400}) {
        Fill(site.world, {x - 32, 0, -70}, {x + 32, 60, 70}, bridge);
    }
    const auto report = site.Look();
    INFO("worst load " << report.worstLoad);
    CHECK(report.masses.empty());
    // By hand: 20 m of deck, 87 t, on both long sides of a pier 3.5 m wide: well under a third of the limit.
    CHECK(report.worstLoad < 2.0f);
}
