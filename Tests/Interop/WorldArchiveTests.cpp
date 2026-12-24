// Save/load round trip through the C++ wrapper and the Rust world_format crate.

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <fstream>
#include <vector>

#include "Interop/WorldArchive.h"
#include "Voxel/VoxelWorld.h"

using namespace nova;
using namespace nova::voxel;

namespace {

std::filesystem::path TempFile(const char* name) {
    return std::filesystem::temp_directory_path() / name;
}

std::vector<MaterialId> Decode(const Chunk& chunk) {
    std::vector<MaterialId> m(static_cast<size_t>(kChunkVolume));
    chunk.DecodeMaterials(m);
    return m;
}

VoxelWorld MakeWorld() {
    VoxelWorld world;
    auto uniform = std::make_unique<Chunk>(Voxel{1});
    world.InsertChunk({0, -1, 0}, std::move(uniform));

    std::vector<MaterialId> mixed(static_cast<size_t>(kChunkVolume));
    for (size_t i = 0; i < mixed.size(); ++i) {
        mixed[i] = static_cast<MaterialId>(i % 7 == 0 ? 0 : 1 + i % 5);
    }
    world.InsertChunk({-3, 2, 5}, std::make_unique<Chunk>(Chunk::FromMaterials(mixed)));
    world.SetVoxel({100, 100, 100}, Voxel{9});
    return world;
}

} // namespace

TEST_CASE("A saved world loads back identically", "[interop][save]") {
    const auto path = TempFile("nova_cpp_roundtrip.nova");
    const VoxelWorld world = MakeWorld();

    const auto saved = interop::SaveWorld(path, 4242, world);
    REQUIRE(saved.has_value());
    CHECK(*saved == 3);

    const auto loaded = interop::LoadWorld(path);
    REQUIRE(loaded.has_value());
    CHECK(loaded->seed == 4242);
    REQUIRE(loaded->chunks.size() == 3);
    world.ForEachChunk([&](ChunkCoord coord, const Chunk& original) {
        const auto it = loaded->chunks.find(coord);
        REQUIRE(it != loaded->chunks.end());
        CHECK(Decode(*it->second) == Decode(original));
        CHECK(it->second->SolidCount() == original.SolidCount());
    });
    std::filesystem::remove(path);
}

TEST_CASE("Corrupted and missing world files are rejected", "[interop][save]") {
    const auto path = TempFile("nova_cpp_corrupt.nova");
    REQUIRE(interop::SaveWorld(path, 1, MakeWorld()).has_value());

    {
        std::fstream file(path, std::ios::in | std::ios::out | std::ios::binary);
        file.seekg(-10, std::ios::end);
        char byte = 0;
        file.read(&byte, 1);
        byte = static_cast<char>(byte ^ 0xFF); // guaranteed to change the byte
        file.seekp(-10, std::ios::end);
        file.write(&byte, 1);
    }
    const auto corrupt = interop::LoadWorld(path);
    REQUIRE_FALSE(corrupt.has_value());
    CHECK(corrupt.error().message.find("NOVA_STATUS_CORRUPT_DATA") != std::string::npos);
    std::filesystem::remove(path);

    const auto missing = interop::LoadWorld(TempFile("nova_cpp_does_not_exist.nova"));
    REQUIRE_FALSE(missing.has_value());
    CHECK(missing.error().message.find("NOVA_STATUS_IO_ERROR") != std::string::npos);
}
