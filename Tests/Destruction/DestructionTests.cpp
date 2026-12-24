#include <catch2/catch_test_macros.hpp>

#include <cmath>

#include "Destruction/DestructionSystem.h"
#include "Jobs/ParallelFor.h"
#include "Voxel/Materials.h"
#include "Voxel/VoxelWorld.h"

using namespace nova;
using namespace nova::voxel;
using nova::destruction::DestructionKind;
using nova::destruction::DestructionSystem;

namespace {

// A 4x4x4-chunk block (128^3 voxels) of one material.
VoxelWorld SolidBlock(MaterialId material) {
    VoxelWorld world;
    for (int y = 0; y < 4; ++y) {
        for (int z = 0; z < 4; ++z) {
            for (int x = 0; x < 4; ++x) {
                world.InsertChunk({x, y, z}, std::make_unique<Chunk>(Voxel{material}));
            }
        }
    }
    (void)world.TakeDirtyChunks();
    return world;
}

constexpr VoxelSpacePoint kCenter{64.0, 64.0, 64.0};

} // namespace

TEST_CASE("A full-power explosion in sand carves a near-spherical crater", "[destruction]") {
    const MaterialRegistry materials = MaterialRegistry::CreateDefault();
    VoxelWorld world = SolidBlock(materials::Sand);
    DestructionSystem destruction(world, materials);

    const u64 before = world.SolidVoxelCount();
    const auto event = destruction.Explode(kCenter, 20.0f, 1.0f);
    CHECK(event.kind == DestructionKind::Explosion);
    CHECK(world.SolidVoxelCount() == before - event.voxelsChanged);

    // Sand (strength 0.15) breaks where 1 - (d/r)^2 > 0.15 +- 0.08, i.e. out to ~0.92 r.
    const double fullSphere = 4.0 / 3.0 * 3.14159265 * 20.0 * 20.0 * 20.0;
    CHECK(static_cast<double>(event.voxelsChanged) > 0.6 * fullSphere);
    CHECK(static_cast<double>(event.voxelsChanged) < 1.0 * fullSphere);
    REQUIRE(event.removedByMaterial.size() == 1);
    CHECK(event.removedByMaterial[0].first == materials::Sand);

    CHECK(world.GetVoxel({64, 64, 64}) == kAir);         // center gone
    CHECK(world.GetVoxel({64, 64, 90}).IsSolid());       // outside the radius untouched
    CHECK(world.IsModified({2, 2, 2}));
    CHECK_FALSE(world.TakeDirtyChunks().empty());       // the mesher will re-mesh it
}

TEST_CASE("Stronger materials resist the same explosion", "[destruction]") {
    const MaterialRegistry materials = MaterialRegistry::CreateDefault();
    VoxelWorld sand = SolidBlock(materials::Sand);
    VoxelWorld concrete = SolidBlock(materials::Concrete);
    VoxelWorld metal = SolidBlock(materials::Metal);
    DestructionSystem a(sand, materials);
    DestructionSystem b(concrete, materials);
    DestructionSystem c(metal, materials);

    const auto inSand = a.Explode(kCenter, 20.0f, 1.0f);
    const auto inConcrete = b.Explode(kCenter, 20.0f, 1.0f);
    const auto inMetal = c.Explode(kCenter, 20.0f, 1.0f);
    CHECK(inSand.voxelsChanged > inConcrete.voxelsChanged);
    CHECK(inConcrete.voxelsChanged > inMetal.voxelsChanged);
    CHECK(inMetal.voxelsResisted > inMetal.voxelsChanged);

    // A weak blast cannot scratch metal at all (power 0.5 < 0.92 - 0.08).
    VoxelWorld metal2 = SolidBlock(materials::Metal);
    DestructionSystem d(metal2, materials);
    CHECK(d.Explode(kCenter, 10.0f, 0.5f).voxelsChanged == 0);
}

TEST_CASE("Destruction is deterministic", "[destruction]") {
    const MaterialRegistry materials = MaterialRegistry::CreateDefault();
    VoxelWorld w1 = SolidBlock(materials::Brick);
    VoxelWorld w2 = SolidBlock(materials::Brick);
    DestructionSystem d1(w1, materials);
    DestructionSystem d2(w2, materials);
    const auto e1 = d1.Explode({50.3, 70.1, 61.9}, 17.5f, 0.9f);
    const auto e2 = d2.Explode({50.3, 70.1, 61.9}, 17.5f, 0.9f);
    CHECK(e1.voxelsChanged == e2.voxelsChanged);
    CHECK(w1.SolidVoxelCount() == w2.SolidVoxelCount());
}

TEST_CASE("Cuts have a sharp edge; build fills only air", "[destruction]") {
    const MaterialRegistry materials = MaterialRegistry::CreateDefault();
    VoxelWorld world = SolidBlock(materials::Brick);
    DestructionSystem destruction(world, materials);

    const auto cut = destruction.Cut(kCenter, 4.0f, 0.9f);
    // Every voxel center within r = 4 of a corner point: 4/3 pi r^3 ~ 268 (+- jitter: none here,
    // brick strength 0.55 is far below 0.9 - 0.02).
    CHECK(cut.voxelsChanged > 240);
    CHECK(cut.voxelsChanged < 300);
    CHECK(cut.voxelsResisted == 0);

    const auto build = destruction.Build(kCenter, 4.0f, materials::Concrete);
    CHECK(build.kind == DestructionKind::Build);
    CHECK(build.voxelsChanged == cut.voxelsChanged); // refills exactly the hole
    CHECK(world.GetVoxel({64, 64, 64}).material == materials::Concrete);

    VoxelWorld empty;
    DestructionSystem builder(empty, materials);
    CHECK(builder.Build({0.0, 0.0, 0.0}, 3.0f, materials::Wood).voxelsChanged > 0);
    CHECK(empty.ChunkCount() == 8); // a sphere around a chunk corner touches 8 chunks
}

TEST_CASE("Events are queued and handed out once", "[destruction]") {
    const MaterialRegistry materials = MaterialRegistry::CreateDefault();
    VoxelWorld world = SolidBlock(materials::Dirt);
    DestructionSystem destruction(world, materials);
    destruction.Explode(kCenter, 5.0f, 1.0f);
    destruction.Cut(kCenter, 2.0f, 1.0f);
    const auto events = destruction.TakeEvents();
    REQUIRE(events.size() == 2);
    CHECK(events[0].id == 1);
    CHECK(events[1].id == 2);
    CHECK(events[1].kind == DestructionKind::Cut);
    CHECK(destruction.TakeEvents().empty());
    CHECK(destruction.TotalVoxelsRemoved() == events[0].voxelsChanged + events[1].voxelsChanged);
}

TEST_CASE("Impacts dig craters that grow with their energy", "[destruction]") {
    const MaterialRegistry materials = MaterialRegistry::CreateDefault();
    const auto removed = [&](MaterialId material, f32 energy) -> u64 {
        VoxelWorld world;
        world.EditBox({-32, -32, -32}, {32, 0, 32}, true, [&](VoxelCoord, Voxel) { return Voxel{material}; });
        DestructionSystem destruction(world, materials);
        const auto event = destruction.Impact({0.0, 0.0, 0.0}, energy);
        return event ? event->voxelsChanged : 0;
    };
    CHECK(removed(voxel::materials::Dirt, 100.0f) == 0); // a small stone
    CHECK(removed(voxel::materials::Dirt, 5'000.0f) > 0);
    CHECK(removed(voxel::materials::Dirt, 50'000.0f) > removed(voxel::materials::Dirt, 5'000.0f));
    CHECK(removed(voxel::materials::Brick, 1'000.0f) == 0);
    CHECK(removed(voxel::materials::Brick, 50'000.0f) > 0);
    CHECK(removed(voxel::materials::Brick, 50'000.0f) < removed(voxel::materials::Dirt, 50'000.0f));
}

TEST_CASE("Destruction on several threads follows the rule voxel by voxel", "[destruction]") {
    const MaterialRegistry materials = MaterialRegistry::CreateDefault();
    const auto build = [] {
        VoxelWorld world;
        world.EditBox({-50, -50, -50}, {50, 50, 50}, true, [](VoxelCoord v, Voxel) {
            const i32 stripe = ((v.x + 50) / 7 + (v.y + 50) / 5 + (v.z + 50) / 3) % 6;
            return Voxel{static_cast<MaterialId>(stripe)}; // 0 = air
        });
        (void)world.TakeDirtyChunks();
        return world;
    };
    jobs::JobSystem jobs(4);
    for (const DestructionKind kind : {DestructionKind::Explosion, DestructionKind::Cut}) {
        const VoxelWorld before = build();
        VoxelWorld world = build();
        world.SetParallel([&](u32 count, const std::function<void(u32)>& fn) { jobs::ParallelFor(jobs, count, fn); });
        DestructionSystem destruction(world, materials);
        const bool deferred = kind == DestructionKind::Explosion;
        if (deferred) {
            destruction.DeferCopies();
        }
        const VoxelSpacePoint center{3.3, -2.7, 8.1};
        const f32 radius = 37.4f, power = 0.62f;
        auto event = deferred ? destruction.Explode(center, radius, power) : destruction.Cut(center, radius, power);
        REQUIRE(event.removed);
        CHECK(static_cast<bool>(event.copyRemoved) == deferred);
        if (event.copyRemoved) {
            event.copyRemoved();
        }
        const DetachedCluster& removed = *event.removed;
        u64 gone = 0, resisted = 0, wrong = 0;
        for (i32 y = -50; y < 50; ++y) {
            for (i32 z = -50; z < 50; ++z) {
                for (i32 x = -50; x < 50; ++x) {
                    const Voxel was = before.GetVoxel({x, y, z});
                    const f64 dx = x + 0.5 - center[0], dy = y + 0.5 - center[1], dz = z + 0.5 - center[2];
                    const f64 d = std::sqrt(dx * dx + dy * dy + dz * dz);
                    const bool reached = was.IsSolid() && d < static_cast<f64>(radius);
                    const bool breaks = reached && destruction::VoxelDamage(kind, power, d, static_cast<f64>(radius), {x, y, z}) >
                                                       materials.Find(was.material)->strength;
                    gone += breaks ? 1u : 0u;
                    resisted += reached && !breaks ? 1u : 0u;
                    wrong += world.GetVoxel({x, y, z}) == (breaks ? kAir : was) ? 0u : 1u;
                    const i32 gx = x - removed.min.x, gy = y - removed.min.y, gz = z - removed.min.z;
                    const bool inside = gx >= 0 && gy >= 0 && gz >= 0 && gx < removed.size[0] && gy < removed.size[1] && gz < removed.size[2];
                    const MaterialId copied = inside ? removed.materials[removed.Index(gx, gy, gz)] : kAirMaterial;
                    wrong += copied == (breaks ? was.material : kAirMaterial) ? 0u : 1u;
                }
            }
        }
        CHECK(wrong == 0);
        CHECK(gone > 1000);
        CHECK(event.voxelsChanged == gone);
        CHECK(event.voxelsResisted == resisted);
        CHECK(removed.voxelCount == gone);
        u64 counted = 0;
        for (const auto& [material, count] : event.removedByMaterial) {
            counted += count;
        }
        CHECK(counted == gone);
    }
}
