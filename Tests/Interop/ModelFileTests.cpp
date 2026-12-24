#include <algorithm>
#include <filesystem>
#include <fstream>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "Interop/ModelFile.h"
#include "Voxel/Model.h"

using namespace nova;
using namespace nova::voxel;

namespace {

struct TempFolder {
    std::filesystem::path path;
    explicit TempFolder(const char* name) : path(std::filesystem::temp_directory_path() / name) {
        std::filesystem::create_directories(path);
    }
    ~TempFolder() {
        std::error_code ignored;
        std::filesystem::remove_all(path, ignored);
    }
};

void WriteText(const std::filesystem::path& path, const char* text) {
    std::ofstream(path, std::ios::binary) << text;
}

} // namespace

TEST_CASE("A modelling script becomes a model that survives saving", "[interop][model]") {
    const TempFolder folder("nova_model_test");
    WriteText(folder.path / "lamp.rhai",
              "model(40, 50, 20);\n"
              "material(\"stone\", \"#808080\", #{ shades: 3, gloss: 0.5, base: \"concrete\" });\n"
              "material(\"glow\", \"#ffcc00\", #{ emissive: 5 });\n"
              "box(stone, 0, 0, 0, 40, 5, 20);\n"
              "box(glow, 10, 5, 5, 4, 30, 4);\n"
              "light(#{ sun: 0, horizon: \"#102030\" });\n"
              "view(\"front\", 20, 20, -60, 20, 20, 10);\n");
    const auto model = interop::LoadModel(folder.path / "lamp.rhai");
    REQUIRE(model.has_value());
    CHECK(model->size == std::array<u32, 3>{40, 50, 20});
    REQUIRE(model->palette.size() == 4);
    CHECK(model->palette[0].base == "concrete");
    CHECK(model->palette[0].gloss == 0.5f);
    CHECK(model->palette[3].emissive == 5.0f);
    CHECK(model->SolidCount() == 40u * 5 * 20 + 4 * 30 * 4);
    CHECK(model->voxels[model->Index(11, 10, 6)] == 4);
    CHECK(model->environment.sunIntensity == 0.0f);
    CHECK(model->environment.horizon == std::array<u8, 3>{0x10, 0x20, 0x30});
    REQUIRE(model->views.size() == 1);
    CHECK(model->views[0].name == "front");

    REQUIRE(interop::SaveModel(folder.path / "lamp.nvm", *model).has_value());
    const auto again = interop::LoadModel(folder.path / "lamp.nvm");
    REQUIRE(again.has_value());
    CHECK(again->voxels == model->voxels);
    CHECK(again->palette == model->palette);
    CHECK(again->views == model->views);
    CHECK(again->environment == model->environment);
}

TEST_CASE("Mistakes in a script are reported with their line", "[interop][model]") {
    const TempFolder folder("nova_model_test_bad");
    WriteText(folder.path / "bad.rhai", "model(4, 4, 4);\nbox(stone, 0, 0, 0, 1, 1, 1);\n");
    const auto model = interop::LoadModel(folder.path / "bad.rhai");
    REQUIRE_FALSE(model.has_value());
    CHECK(model.error().message.find("stone") != std::string::npos);
    CHECK(model.error().message.find("line 2") != std::string::npos);
    CHECK_FALSE(interop::LoadModel(folder.path / "missing.rhai").has_value());
}

TEST_CASE("Model colors become materials that their names can recreate", "[voxel][model]") {
    MaterialRegistry materials = MaterialRegistry::CreateDefault();
    const size_t before = materials.Count();
    const ModelColor lamp{"lamp", "metal", {255, 200, 10}, 4.5f, 0.25f, 0.0f};
    ModelColor same = lamp;
    same.name = "another name";
    const auto a = RegisterModelColor(materials, lamp);
    const auto b = RegisterModelColor(materials, same);
    REQUIRE((a && b));
    CHECK(*a == *b);
    CHECK(materials.Count() == before + 1);
    CHECK(materials.Find(*a)->emissive == 4.5f);
    CHECK(materials.Find(*a)->density == materials.Find(*materials.FindByName("metal"))->density);

    const auto parsed = ParseModelMaterialName(ModelMaterialName(lamp));
    REQUIRE(parsed.has_value());
    CHECK(ModelMaterialName(*parsed) == ModelMaterialName(lamp));
    CHECK_FALSE(ParseModelMaterialName("stone").has_value());
    CHECK_FALSE(ParseModelMaterialName("#12345g stone e0 g0 n0").has_value());

    ModelColor unknown = lamp;
    unknown.base = "cheese";
    CHECK_FALSE(RegisterModelColor(materials, unknown).has_value());
}

TEST_CASE("Stamping a model over chunks writes every voxel once and keeps the rest", "[voxel][model]") {
    VoxelModel model;
    model.size = {40, 35, 33};
    model.voxels.assign(size_t{40} * 35 * 33, 0);
    for (size_t i = 0; i < model.voxels.size(); i += 3) {
        model.voxels[i] = 1;
    }
    const std::vector<MaterialId> ids{kAirMaterial, 5};
    const VoxelCoord origin{-10, 20, 7};
    u64 written = 0;
    for (i32 y = -1; y <= 2; ++y) {
        for (i32 z = -1; z <= 2; ++z) {
            for (i32 x = -2; x <= 2; ++x) {
                std::vector<MaterialId> chunk(static_cast<size_t>(kChunkVolume), MaterialId{3});
                StampModel(model, ids, origin, {x, y, z}, chunk);
                written += static_cast<u64>(std::count(chunk.begin(), chunk.end(), MaterialId{5}));
            }
        }
    }
    CHECK(written == model.SolidCount());
}
