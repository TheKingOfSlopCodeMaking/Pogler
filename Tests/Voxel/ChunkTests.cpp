#include <catch2/catch_test_macros.hpp>

#include <vector>

#include <nova_ffi.h>

#include "Voxel/Chunk.h"

using namespace nova;
using namespace nova::voxel;

TEST_CASE("New chunks are uniform air and cost almost nothing", "[voxel][chunk]") {
    Chunk chunk;
    CHECK(chunk.IsEmpty());
    CHECK(chunk.IsUniform());
    CHECK(chunk.BitsPerVoxel() == 0);
    CHECK(chunk.SolidCount() == 0);
    CHECK(chunk.Get(0, 0, 0) == kAir);
    CHECK(chunk.MemoryBytes() <= 16);
}

TEST_CASE("Set and Get round-trip and keep the solid count", "[voxel][chunk]") {
    Chunk chunk;
    chunk.Set(1, 2, 3, Voxel{7});
    CHECK(chunk.Get(1, 2, 3).material == 7);
    CHECK(chunk.Get(0, 0, 0) == kAir);
    CHECK(chunk.SolidCount() == 1);
    CHECK(chunk.BitsPerVoxel() == 1);

    chunk.Set(1, 2, 3, Voxel{9}); // solid -> solid, third palette entry
    CHECK(chunk.SolidCount() == 1);
    CHECK(chunk.BitsPerVoxel() == 2);

    chunk.Set(1, 2, 3, kAir);
    CHECK(chunk.SolidCount() == 0);
    CHECK(chunk.IsEmpty());

    chunk.Fill(Voxel{4});
    CHECK(chunk.SolidCount() == static_cast<unsigned>(kChunkVolume));
    CHECK(chunk.IsUniform());
    chunk.Fill(kAir);
    CHECK(chunk.IsEmpty());
}

TEST_CASE("Index width grows 0 -> 1 -> 2 -> 4 -> 8 -> 16 bits and data survives", "[voxel][chunk]") {
    Chunk chunk;
    const int counts[] = {2, 3, 5, 17, 257};
    const unsigned expectedBits[] = {1, 2, 4, 8, 16};
    int written = 1; // air is entry 0
    for (size_t step = 0; step < 5; ++step) {
        for (; written < counts[step]; ++written) {
            chunk.Set(written % kChunkEdge, written / (kChunkEdge * kChunkEdge), (written / kChunkEdge) % kChunkEdge,
                      Voxel{static_cast<MaterialId>(written)});
        }
        CHECK(chunk.BitsPerVoxel() == expectedBits[step]);
    }
    for (int i = 1; i < written; ++i) {
        CHECK(chunk.Get(i % kChunkEdge, i / (kChunkEdge * kChunkEdge), (i / kChunkEdge) % kChunkEdge).material == i);
    }
    CHECK(chunk.SolidCount() == static_cast<unsigned>(written - 1));
}

TEST_CASE("FromMaterials picks the smallest width and round-trips", "[voxel][chunk]") {
    std::vector<MaterialId> materials(static_cast<size_t>(kChunkVolume), kAirMaterial);
    for (size_t i = 0; i < materials.size(); ++i) {
        materials[i] = static_cast<MaterialId>(i % 3 == 0 ? 0 : (i % 3 == 1 ? 5 : 900));
    }
    const Chunk chunk = Chunk::FromMaterials(materials);
    CHECK(chunk.BitsPerVoxel() == 2);
    CHECK(chunk.Palette().size() == 3);
    CHECK(chunk.MemoryBytes() <= 8 * 1024 + 64); // vs 64 KiB dense

    std::vector<MaterialId> decoded(materials.size());
    chunk.DecodeMaterials(decoded);
    CHECK(decoded == materials);

    std::vector<Voxel> row(static_cast<size_t>(kChunkEdge));
    chunk.DecodeRow(3, 7, row.data());
    for (int x = 0; x < kChunkEdge; ++x) {
        CHECK(row[static_cast<size_t>(x)] == chunk.Get(x, 3, 7));
    }

    const Chunk solidStone = Chunk::FromMaterials(std::vector<MaterialId>(static_cast<size_t>(kChunkVolume), 1));
    CHECK(solidStone.IsUniform());
    CHECK(solidStone.SolidCount() == static_cast<unsigned>(kChunkVolume));
}

TEST_CASE("Compact drops unused palette entries", "[voxel][chunk]") {
    Chunk chunk;
    for (MaterialId m = 1; m <= 5; ++m) {
        chunk.Set(0, 0, 0, Voxel{m}); // leaves entries 1..4 unused
    }
    CHECK(chunk.Palette().size() == 6);
    CHECK(chunk.BitsPerVoxel() == 4);
    chunk.Compact();
    CHECK(chunk.Palette().size() == 2);
    CHECK(chunk.BitsPerVoxel() == 1);
    CHECK(chunk.Get(0, 0, 0).material == 5);
}

TEST_CASE("C++ chunk layout matches the Rust layout (XZY)", "[voxel][chunk][interop]") {
    const NovaChunkDims dims{kChunkEdge, kChunkEdge, kChunkEdge};
    for (int y : {0, 1, 17, kChunkEdge - 1}) {
        for (int z : {0, 5, kChunkEdge - 1}) {
            for (int x : {0, 3, kChunkEdge - 1}) {
                uint64_t rustIndex = 0;
                REQUIRE(nova_voxel_linear_index(dims, static_cast<uint32_t>(x), static_cast<uint32_t>(y),
                                                static_cast<uint32_t>(z), &rustIndex) == NOVA_STATUS_OK);
                CHECK(Chunk::Index(x, y, z) == rustIndex);
            }
        }
    }
}

TEST_CASE("SetRow does what Set does for every bit", "[voxel][chunk]") {
    Chunk rows, single;
    u32 random = 12345;
    const auto next = [&] { return random = random * 1664525u + 1013904223u; };
    for (int n = 0; n < 3000; ++n) {
        const i32 y = static_cast<i32>(next() >> 27), z = static_cast<i32>(next() >> 27);
        const u32 mask = n % 7 == 0 ? ~0u : (next() ^ (next() >> 16));
        const Voxel voxel{static_cast<MaterialId>((next() >> 20) % 23)}; // 0 = air
        rows.SetRow(y, z, mask, voxel);
        u32 solid = 0;
        for (i32 x = 0; x < kChunkEdge; ++x) {
            if ((mask >> x) & 1u) {
                single.Set(x, y, z, voxel);
            }
            solid |= single.Get(x, y, z).IsSolid() ? 1u << x : 0u;
        }
        REQUIRE(rows.SolidRow(y, z) == solid);
        REQUIRE(rows.SolidCount() == single.SolidCount());
    }
    bool same = true;
    for (i32 i = 0; i < static_cast<i32>(kChunkVolume); ++i) {
        const i32 x = i % kChunkEdge, z = i / kChunkEdge % kChunkEdge, y = i / (kChunkEdge * kChunkEdge);
        same = same && rows.Get(x, y, z) == single.Get(x, y, z);
    }
    CHECK(same);
}
