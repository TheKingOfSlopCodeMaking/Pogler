// The line of structural checks: no damage may ever get lost in it, whenever it comes in, and what
// changed since a check looked at the world is noticed.

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <map>
#include <set>
#include <thread>

#include "Jobs/JobSystem.h"
#include "Runtime/StructureChecks.h"
#include "Voxel/Materials.h"
#include "Voxel/VoxelWorld.h"

using namespace nova;
using namespace nova::voxel;

namespace {

void Fill(VoxelWorld& world, VoxelCoord min, VoxelCoord max, MaterialId m) {
    world.EditBox(min, max, true, [m](VoxelCoord, Voxel) { return Voxel{m}; });
}

destruction::DestructionEvent Damage(u64 id, f64 x, f64 y, f64 z, f32 radius) {
    destruction::DestructionEvent e;
    e.id = id;
    e.center = {x, y, z};
    e.radius = radius;
    e.voxelsChanged = 1;
    return e;
}

// Flat ground with a row of brick pillars, each with a gap: their tops are loose.
struct Site {
    VoxelWorld world;
    MaterialRegistry materials = MaterialRegistry::CreateDefault();
    interop::StructureClassTable classes = interop::StructureClassTable::FromMaterials(materials);
    std::shared_ptr<interop::StructureBlockCache> cache = std::make_shared<interop::StructureBlockCache>();
    jobs::JobSystem jobs{2};

    static constexpr int kPillars = 40;
    static i32 PillarX(int i) { return i * 60 - 1200; }

    Site() {
        Fill(world, {-1300, -32, -64}, {1300, 0, 64}, materials::Stone);
        for (int i = 0; i < kPillars; ++i) {
            Fill(world, {PillarX(i), 0, 0}, {PillarX(i) + 6, 40, 6}, materials::Brick);
            Fill(world, {PillarX(i), 10, 0}, {PillarX(i) + 6, 14, 6}, kAirMaterial);
        }
    }

    [[nodiscard]] StructureChecks Line(StructureChecks::Depth depth) {
        auto analyzer = interop::StructureAnalyzer::Create();
        REQUIRE(analyzer.has_value());
        return StructureChecks(world, [](ChunkCoord) { return true; }, jobs, std::move(*analyzer), cache, depth);
    }
    [[nodiscard]] StructureChecks::Setup Setup() const {
        return {.classes = &classes, .materials = &materials, .minChunkY = -1, .maxChunkY = 3};
    }
    // Waits for the next result.
    StructureCheck& Next(StructureChecks& line) {
        StructureCheck* check = line.Update(Setup());
        for (int i = 0; i < 20'000 && !check; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            check = line.Update(Setup());
        }
        REQUIRE(check != nullptr);
        return *check;
    }
};

} // namespace

TEST_CASE("Damage that comes in while a check is under way is never forgotten", "[runtime][structure]") {
    Site site;
    StructureChecks line = site.Line(StructureChecks::Depth::CutLoose);
    // One event before every single call: while it captures, analyses and is applied (which takes the
    // owner several steps).
    std::map<u64, int> seen;
    std::set<i32> fallen; // pillars
    u64 next = 0;
    int applying = 0;
    for (int call = 0; call < 20'000 && (next < Site::kPillars || !line.IsIdle()); ++call) {
        if (next < Site::kPillars) {
            const int pillar = static_cast<int>(next * 7 % Site::kPillars); // here and there
            line.Add(Damage(++next, Site::PillarX(pillar) + 3.0, 12.0, 3.0, 5.0f));
        }
        StructureCheck* check = line.Update(site.Setup());
        if (check && ++applying == 3) {
            applying = 0;
            for (const auto& e : check->events) {
                ++seen[e.id];
            }
            REQUIRE(check->result.has_value());
            for (const auto& c : check->result->clusters) {
                fallen.insert(c.min.x);
            }
            line.Finish();
        } else if (!check) {
            std::this_thread::sleep_for(std::chrono::microseconds(200));
        }
    }
    REQUIRE(line.IsIdle());
    CHECK(seen.size() == Site::kPillars);
    CHECK(std::all_of(seen.begin(), seen.end(), [](const auto& s) { return s.second == 1; }));
    CHECK(fallen.size() == Site::kPillars);
}

TEST_CASE("A quick check finds what is cut loose, a full one also what is too long", "[runtime][structure]") {
    Site site;
    // A brick arm reaching out 80 voxels (it holds 40).
    Fill(site.world, {-1200, 30, 20}, {-1194, 36, 100}, materials::Brick);
    Fill(site.world, {-1200, 0, 14}, {-1194, 36, 20}, materials::Brick);
    const auto damage = Damage(1, -1197.0, 20.0, 12.0, 24.0f);
    const auto kinds = [&](StructureChecks::Depth depth) {
        StructureChecks line = site.Line(depth);
        line.Add(damage);
        std::pair<size_t, size_t> found;
        for (const auto& c : site.Next(line).result->clusters) {
            ++(c.kind == interop::StructureCluster::Kind::Detached ? found.first : found.second);
        }
        return found;
    };
    CHECK(kinds(StructureChecks::Depth::CutLoose) == std::pair<size_t, size_t>{1, 0});
    const auto full = kinds(StructureChecks::Depth::Everything);
    CHECK(full.first == 1);
    CHECK(full.second >= 1);
}

TEST_CASE("A check notices what became of its parts meanwhile", "[runtime][structure]") {
    Site site;
    StructureChecks line = site.Line(StructureChecks::Depth::CutLoose);
    line.Add(Damage(1, Site::PillarX(3) + 3.0, 12.0, 3.0, 5.0f));
    line.Add(Damage(2, Site::PillarX(4) + 3.0, 12.0, 3.0, 5.0f));
    StructureCheck& check = site.Next(line);
    REQUIRE(check.parts.size() == 2);
    const auto& a = *check.parts[0]->piece.grid;
    const auto& b = *check.parts[1]->piece.grid;
    REQUIRE(a.voxelCount == 6 * 26 * 6);
    CHECK(check.parts[0]->voxels.size() == a.voxelCount);
    CHECK(StillThere(site.world, a, check.captured));

    // Something else in the same chunks: does not matter.
    Fill(site.world, {a.min.x, a.min.y, a.min.z + 10}, {a.min.x + 2, a.min.y + 2, a.min.z + 12}, materials::Wood);
    CHECK(StillThere(site.world, a, check.captured));

    // A slice out of the middle.
    Fill(site.world, {a.min.x, 20, 0}, {a.min.x + 6, 22, 6}, kAirMaterial);
    CHECK_FALSE(StillThere(site.world, a, check.captured));
    CHECK(WhatIsLeft(ShareChunksOf(site.world, a), a).voxelCount == 6 * 24 * 6);
    CHECK(StillThere(site.world, b, check.captured));
    Fill(site.world, b.min, {b.min.x + 6, 40, 6}, kAirMaterial);
    CHECK(WhatIsLeft(ShareChunksOf(site.world, b), b).voxelCount == 0);
}

TEST_CASE("Chunks known from an earlier check are not read again, changed ones are", "[runtime][structure]") {
    Site site;
    StructureChecks line = site.Line(StructureChecks::Depth::CutLoose);
    const auto loose = [&] {
        line.Add(Damage(1, Site::PillarX(5) + 3.0, 12.0, 3.0, 5.0f));
        const size_t n = site.Next(line).result->clusters.size();
        line.Finish();
        return n;
    };
    CHECK(loose() == 1);
    const size_t known = site.cache->Size();
    CHECK(known > 0);
    CHECK(loose() == 1);
    CHECK(site.cache->Size() == known);
    Fill(site.world, {Site::PillarX(5), 10, 0}, {Site::PillarX(5) + 6, 14, 6}, materials::Brick); // mended
    CHECK(loose() == 0);
}

TEST_CASE("Clearing the checks forgets the damage and the check at hand", "[runtime][structure]") {
    Site site;
    StructureChecks line = site.Line(StructureChecks::Depth::CutLoose);
    line.Add(Damage(1, Site::PillarX(5) + 3.0, 12.0, 3.0, 5.0f));
    REQUIRE(line.Update(site.Setup()) == nullptr);
    line.Clear();
    line.Add(Damage(2, Site::PillarX(8) + 3.0, 12.0, 3.0, 5.0f));
    const StructureCheck& check = site.Next(line);
    REQUIRE(check.events.size() == 1);
    CHECK(check.events[0].id == 2);
}

TEST_CASE("A block that does not hang together becomes separate parts", "[structure]") {
    voxel::MaterialRegistry materials;
    voxel::SupportGraph::Block block;
    block.grid.min = {100, 40, -20};
    block.grid.size = {60, 20, 20};
    block.grid.materials.assign(60 * 20 * 20, voxel::kAirMaterial);
    const auto fill = [&](i32 x0, i32 x1, i32 edge) {
        for (i32 y = 0; y < edge; ++y) {
            for (i32 z = 0; z < edge; ++z) {
                for (i32 x = x0; x < x1; ++x) {
                    block.grid.materials[block.grid.Index(x, y, z)] = voxel::materials::Brick;
                    ++block.grid.voxelCount;
                }
            }
        }
    };
    fill(0, 3, 3);    // a clump beside it
    fill(5, 21, 18);  // large enough for a body of its own
    fill(30, 60, 20); // the block
    const u64 all = block.grid.voxelCount;
    const LoosePart part = PrepareBlock(std::move(block), materials);
    CHECK(part.piece.grid->voxelCount == 30u * 20 * 20);
    CHECK(part.piece.grid->min == voxel::VoxelCoord{130, 40, -20});
    REQUIRE(part.others.size() == 1);
    CHECK(part.others[0].grid->min == voxel::VoxelCoord{105, 40, -20});
    REQUIRE(part.bits.size() == 1);
    CHECK(part.bits[0].voxelCount == 27);
    CHECK(part.bits[0].min == voxel::VoxelCoord{100, 40, -20});
    CHECK(part.Everything()->voxelCount == all);
}
