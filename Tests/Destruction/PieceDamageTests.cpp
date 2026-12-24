#include <catch2/catch_test_macros.hpp>

#include <algorithm>

#include "Destruction/PieceDamage.h"
#include "Voxel/Fracture.h"
#include "Voxel/Materials.h"
#include "Voxel/VoxelRaycast.h"
#include "Voxel/VoxelWorld.h"

using namespace nova;
using namespace nova::destruction;

namespace {
voxel::DetachedCluster Block(std::array<i32, 3> size, voxel::MaterialId m) {
    voxel::DetachedCluster c;
    c.size = size;
    c.materials.assign(static_cast<size_t>(size[0]) * static_cast<size_t>(size[1]) * static_cast<size_t>(size[2]), m);
    c.voxelCount = c.materials.size();
    return c;
}
u64 CountSolid(const voxel::DetachedCluster& c) {
    return static_cast<u64>(std::count_if(c.materials.begin(), c.materials.end(),
                                          [](voxel::MaterialId m) { return m != voxel::kAirMaterial; }));
}
} // namespace

TEST_CASE("A blast takes the same voxels out of a loose piece as out of the world", "[destruction][debris]") {
    const voxel::MaterialRegistry materials = voxel::MaterialRegistry::CreateDefault();
    for (const DestructionKind kind : {DestructionKind::Explosion, DestructionKind::Cut}) {
        for (const voxel::MaterialId m : {voxel::materials::Brick, voxel::materials::Concrete, voxel::materials::Metal}) {
            voxel::VoxelWorld world;
            world.EditBox({0, 0, 0}, {24, 20, 16}, true, [m](voxel::VoxelCoord, voxel::Voxel) { return voxel::Voxel{m}; });
            DestructionSystem system(world, materials);
            const DestructionEvent event = kind == DestructionKind::Cut ? system.Cut({12.3, 19.0, 8.1}, 5.0f, 0.95f)
                                                                        : system.Explode({12.3, 19.0, 8.1}, 9.0f, 1.0f);
            voxel::DetachedCluster piece = Block({24, 20, 16}, m);
            const u64 removed = DamagePiece(piece, {{kind, {12.3, 19.0, 8.1}, event.radius, event.power}}, materials);
            CHECK(removed == event.voxelsChanged);
            CHECK(removed > 0);
            CHECK(piece.voxelCount == CountSolid(piece));
            u32 different = 0;
            for (i32 y = 0; y < 20; ++y)
                for (i32 z = 0; z < 16; ++z)
                    for (i32 x = 0; x < 24; ++x)
                        different += world.GetVoxel({x, y, z}).material != piece.materials[piece.Index(x, y, z)] ? 1u : 0u;
            CHECK(different == 0);
        }
    }
}

TEST_CASE("Cutting a loose beam through leaves two pieces and loses nothing else", "[destruction][debris]") {
    const voxel::MaterialRegistry materials = voxel::MaterialRegistry::CreateDefault();
    voxel::DetachedCluster beam = Block({40, 4, 4}, voxel::materials::Wood);
    const u64 removed = DamagePiece(beam, {{DestructionKind::Cut, {20.0, 2.0, 2.0}, 4.0f, 0.95f}}, materials);
    REQUIRE(removed > 0);
    const auto parts = voxel::SplitIntoFragments(beam, 1, 1);
    REQUIRE(parts.size() == 2);
    CHECK(parts[0].voxelCount + parts[1].voxelCount + removed == 40u * 4u * 4u);
}

TEST_CASE("Hits that miss a piece, or destroy all of it", "[destruction][debris]") {
    const voxel::MaterialRegistry materials = voxel::MaterialRegistry::CreateDefault();
    voxel::DetachedCluster piece = Block({6, 6, 6}, voxel::materials::Brick);
    CHECK(DamagePiece(piece, {{DestructionKind::Explosion, {30.0, 3.0, 3.0}, 10.0f, 1.0f}}, materials) == 0);
    CHECK(piece.voxelCount == 216);
    CHECK(DamagePiece(piece, {{DestructionKind::Explosion, {3.0, 3.0, 3.0}, 30.0f, 1.0f}}, materials) == 216);
    CHECK(piece.voxelCount == 0);
    CHECK(voxel::SplitIntoFragments(piece, 1, 1).empty());
}

TEST_CASE("A ray finds the first solid voxel of a loose piece", "[raycast][debris]") {
    voxel::DetachedCluster piece = Block({8, 8, 8}, voxel::materials::Wood);
    for (i32 x = 0; x < 3; ++x) piece.materials[piece.Index(x, 4, 4)] = voxel::kAirMaterial;
    const auto hit = voxel::RaycastPiece(piece, {-10.0, 4.5, 4.5}, {1.0, 0.0, 0.0}, 100.0);
    REQUIRE(hit);
    CHECK(hit->voxel == voxel::VoxelCoord{3, 4, 4});
    CHECK(hit->distance == 13.0);
    CHECK(hit->normal == std::array<i32, 3>{-1, 0, 0});
    CHECK_FALSE(voxel::RaycastPiece(piece, {-10.0, 9.5, 4.5}, {1.0, 0.0, 0.0}, 100.0));
}
