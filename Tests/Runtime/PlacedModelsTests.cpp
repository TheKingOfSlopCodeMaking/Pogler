#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <fstream>

#include "Interop/ModelFile.h"
#include "Runtime/PlacedModels.h"
#include "Voxel/Chunk.h"

using namespace nova;
using namespace nova::voxel;

TEST_CASE("Placed models stand on a foundation and keep their materials when saved", "[runtime][model]") {
    // A folder with accents: paths are stored as UTF-8.
    const auto folder = std::filesystem::temp_directory_path() / L"nova_placed_t\u00e9szt";
    std::filesystem::remove_all(folder);
    std::filesystem::create_directories(folder);
    VoxelModel model;
    model.size = {8, 4, 8};
    model.palette = {{"a", "masonry", {10, 20, 30}}, {"b", "wood", {90, 20, 30}, 2.0f}};
    model.voxels.assign(8 * 4 * 8, 1);
    model.voxels.back() = 2;
    model.voxels[model.Index(0, 0, 0)] = 0; // no foundation under a gap
    REQUIRE(interop::SaveModel(folder / "m.nvm", model));

    const auto ground = [](i32 x, i32) { return x < 0 ? 2 : 5; }; // a step under the middle
    MaterialRegistry materials = MaterialRegistry::CreateDefault();
    PlacedModels placed;
    REQUIRE(placed.Add(folder / "m.nvm", 0, 0, ground, materials));
    CHECK(placed.Origin(0) == VoxelCoord{-4, 6, -4});
    CHECK(placed.TopVoxel() == 10);

    const auto stamped = [](const PlacedModels& from, ChunkCoord c) {
        std::vector<MaterialId> buffer(static_cast<size_t>(kChunkVolume), kAirMaterial);
        from.Stamp(c, buffer);
        return buffer;
    };
    const auto at = [](const std::vector<MaterialId>& b, i32 x, i32 y, i32 z) {
        return b[static_cast<size_t>(x + kChunkEdge * (z + kChunkEdge * y))];
    };
    const auto left = stamped(placed, {-1, 0, -1});
    CHECK(at(left, 31, 6, 31) >= MaterialRegistry::CreateDefault().Count()); // the model
    CHECK(at(left, 31, 5, 31) == materials::Stone);                          // under it
    CHECK(at(left, 28, 5, 28) == kAirMaterial);
    CHECK(at(left, 31, 10, 31) == kAirMaterial);

    REQUIRE(placed.Save(folder / "w.models", materials));
    MaterialRegistry other = MaterialRegistry::CreateDefault();
    PlacedModels loaded;
    REQUIRE(loaded.Load(folder / "w.models", other));
    REQUIRE(loaded.Count() == 1);
    CHECK(other.Count() == materials.Count());
    CHECK(stamped(loaded, {-1, 0, -1}) == left);
    REQUIRE(loaded.Add(folder / "m.nvm", 0, 0, ground, other)); // the same again
    CHECK(loaded.Count() == 1);

    std::filesystem::remove(folder / "m.nvm");
    PlacedModels gone;
    MaterialRegistry third = MaterialRegistry::CreateDefault();
    CHECK(gone.Load(folder / "w.models", third));
    CHECK(gone.Empty());
    CHECK(third.Count() == materials.Count()); // saved chunks may still use them
    std::ofstream(folder / "bad.models") << "something else\n";
    CHECK_FALSE(gone.Load(folder / "bad.models", third));
    CHECK(gone.Load(folder / "none.models", third));
    std::filesystem::remove_all(folder);
}
