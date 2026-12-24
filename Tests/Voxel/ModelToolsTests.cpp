#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <filesystem>
#include <fstream>
#include <thread>

#include "Jobs/JobSystem.h"
#include "Runtime/ModelStudio.h"
#include "Voxel/ModelTools.h"
#include "Voxel/VoxelWorld.h"

using namespace nova;
using namespace nova::voxel;

namespace {

// An empty 40^3 model on a floor, seen from above and in front; clicks are given as targets.
struct Bench {
    VoxelModel model;
    ModelEditor editor{model};
    ModelTools tools;
    VoxelWorld world;

    Bench() {
        model.size = {40, 40, 40};
        model.voxels.assign(size_t{40} * 40 * 40, 0);
        world.EditBox({-20, -2, -20}, {60, 0, 60}, true, [](VoxelCoord, voxel::Voxel) { return voxel::Voxel{9}; });
    }
    void Show() {
        const ModelBox b = editor.TakeChanged();
        world.EditBox({b.min[0], b.min[1], b.min[2]}, {b.max[0], b.max[1], b.max[2]}, true, [&](VoxelCoord v, voxel::Voxel) {
            return voxel::Voxel{model.voxels[model.Index(static_cast<u32>(v.x), static_cast<u32>(v.y), static_cast<u32>(v.z))]};
        });
    }
    std::optional<ModelBox> Point(VoxelSpacePoint target, bool pressed, bool down, i32 wheel = 0, bool erase = false, bool pick = false) {
        ModelPointer p;
        p.origin = {20.0, 90.0, -40.0};
        p.direction = {target[0] - p.origin[0], target[1] - p.origin[1], target[2] - p.origin[2]};
        p.pressed = pressed;
        p.down = down;
        p.released = !down;
        p.wheel = wheel;
        p.erase = erase;
        p.pick = pick;
        // Distances are in units of the direction's length.
        const f64 length = std::sqrt(p.direction[0] * p.direction[0] + p.direction[1] * p.direction[1] + p.direction[2] * p.direction[2]);
        for (f64& d : p.direction) d /= length;
        const auto outline = tools.Update(editor, model, world, p);
        Show();
        return outline;
    }
    void Drag(VoxelSpacePoint a, VoxelSpacePoint b, i32 wheel = 0, bool erase = false) {
        Point(a, true, true, 0, erase);
        Point(b, false, true, wheel, erase);
        Point(b, false, false, 0, erase);
    }
    u8 At(u32 x, u32 y, u32 z) const { return model.voxels[model.Index(x, y, z)]; }
};

} // namespace

TEST_CASE("Model tools: a pencil drag stays on the layer it started on", "[voxel][model]") {
    Bench b;
    b.tools.settings.color = 3;
    b.Point({5.5, 0.0, 10.5}, true, true);
    for (int i = 0; i < 5; ++i) {
        b.Point({5.5, 0.0, 10.5}, false, true); // holding still must not pile up
    }
    b.Point({15.5, 0.0, 10.5}, false, true); // fast motion leaves no gaps
    b.Point({15.5, 0.0, 10.5}, false, false);
    CHECK(b.model.SolidCount() == 11);
    CHECK(b.At(5, 0, 10) == 3);
    CHECK(b.At(10, 0, 10) == 3);
    CHECK_FALSE(b.tools.Dragging());
    b.editor.Undo(); // one drag, one step
    CHECK(b.model.SolidCount() == 0);
}

TEST_CASE("Model tools: boxes grow from the surface and cut into it", "[voxel][model]") {
    Bench b;
    b.tools.settings.tool = ModelTool::Box;
    b.tools.settings.height = 3;
    b.Drag({10.5, 0.0, 10.5}, {19.5, 0.0, 14.5}, 2); // the wheel adds two layers
    CHECK(b.model.SolidCount() == 10u * 5 * 5);
    b.tools.settings.height = 2;
    b.Drag({12.5, 5.0, 12.5}, {13.5, 5.0, 12.5}, 0, true); // from the top, two deep
    CHECK(b.model.SolidCount() == 250u - 4);
    CHECK(b.At(12, 4, 12) == 0);
    CHECK(b.At(12, 3, 12) == 0);
    CHECK(b.At(12, 2, 12) == 1);
}

TEST_CASE("Model tools: paint, fill, pick and symmetry", "[voxel][model]") {
    Bench b;
    b.tools.settings.tool = ModelTool::Box;
    b.Drag({10.5, 0.0, 10.5}, {29.5, 0.0, 29.5});
    b.tools.settings.tool = ModelTool::Paint;
    b.tools.settings.color = 2;
    b.tools.settings.brush = 3;
    b.editor.mirrorX = true;
    b.Drag({12.5, 1.0, 20.5}, {12.5, 1.0, 20.5});
    CHECK(b.model.SolidCount() == 400); // nothing was placed
    CHECK(b.At(12, 0, 20) == 2);
    CHECK(b.At(27, 0, 20) == 2);
    b.editor.mirrorX = false;
    b.Point({12.5, 1.0, 20.5}, true, true, 0, false, true); // pick
    b.Point({12.5, 1.0, 20.5}, false, false);
    CHECK(b.tools.settings.color == 2);
    b.tools.settings.tool = ModelTool::Fill;
    b.tools.settings.color = 4;
    b.Point({20.5, 1.0, 20.5}, true, true);
    CHECK(b.At(10, 0, 10) == 4);
    CHECK(b.At(12, 0, 20) == 2); // another color stops it
}

TEST_CASE("Model studio: an empty model can be edited, saved and opened again", "[runtime][model]") {
    const auto folder = std::filesystem::temp_directory_path() / "nova_studio_test";
    std::filesystem::remove_all(folder);
    std::filesystem::create_directories(folder);
    MaterialRegistry materials = MaterialRegistry::CreateDefault();
    VoxelWorld world;
    {
        auto studio = ModelStudio::Open(folder / "new.nvm", materials);
        REQUIRE(studio);
        REQUIRE((*studio)->Resize({64, 48, 80}, world));
        (*studio)->Editor().Box({60, 0, 70}, {63, 5, 79}, 7);
        (*studio)->PushEdits(world);
        CHECK(world.GetVoxel({63, 5, 79}).material != kAirMaterial);
        ModelColor c = (*studio)->Model().palette[6];
        c.rgb = {1, 2, 3};
        const auto before = world.GetVoxel({63, 5, 79}).material;
        REQUIRE((*studio)->SetColor(6, c, materials, world));
        CHECK(world.GetVoxel({63, 5, 79}).material != before);
        (*studio)->Views().push_back({"mine", {1, 2, 3}, {4, 5, 6}});
        REQUIRE((*studio)->Save());
    }
    auto again = ModelStudio::Open(folder / "new.nvm", materials);
    REQUIRE(again);
    CHECK((*again)->Model().size == std::array<u32, 3>{64, 48, 80});
    CHECK((*again)->Model().SolidCount() == 4u * 6 * 10);
    CHECK((*again)->Model().palette[6].rgb == std::array<u8, 3>{1, 2, 3});
    CHECK((*again)->FindView("mine")->target[2] == 6.0f);
    std::filesystem::remove_all(folder);
}

TEST_CASE("Model studio: a saved script is rebuilt, mistakes and unsaved edits are kept safe", "[runtime][model]") {
    const auto folder = std::filesystem::temp_directory_path() / "nova_studio_script_test";
    std::filesystem::remove_all(folder);
    std::filesystem::create_directories(folder);
    const auto script = folder / "a.rhai";
    int stamp = 0;
    const auto write = [&](const char* text) {
        std::ofstream(script) << text;
        std::filesystem::last_write_time(script, std::filesystem::file_time_type::clock::now() + std::chrono::seconds(++stamp));
    };
    write("model(20, 20, 20); material(\"m\", \"#808080\"); box(m, 0, 0, 0, 4, 4, 4);");
    MaterialRegistry materials = MaterialRegistry::CreateDefault();
    VoxelWorld world;
    jobs::JobSystem jobs(2);
    auto opened = ModelStudio::Open(script, materials);
    REQUIRE(opened);
    ModelStudio& studio = **opened;
    const auto update = [&] {
        for (int i = 0; i < 400; ++i) {
            if (studio.Update(1.0, jobs, materials, world)) return true;
            if (i > 20 && !studio.LastError().empty()) return false;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return false;
    };
    write("model(30, 20, 20); material(\"m\", \"#808080\"); box(m, 0, 0, 0, 30, 1, 1);");
    REQUIRE(update());
    CHECK(studio.Model().SolidCount() == 30);
    CHECK(world.GetVoxel({29, 0, 0}).material != kAirMaterial);

    write("model(30, 20, 20); nonsense(1);");
    CHECK_FALSE(update());
    CHECK(studio.LastError().find("nonsense") != std::string::npos);
    CHECK(studio.Model().SolidCount() == 30); // the last good one stays

    studio.Editor().Box({0, 5, 0}, {0, 5, 0}, 1);
    studio.Editor().EndStroke();
    write("model(30, 20, 20); material(\"m\", \"#808080\"); box(m, 0, 0, 0, 7, 1, 1);");
    CHECK_FALSE(update());
    CHECK(studio.Model().SolidCount() == 31); // the click survived
    studio.DiscardEdits();
    REQUIRE(update());
    CHECK(studio.Model().SolidCount() == 7);
    CHECK(studio.LastError().empty());
    std::filesystem::remove_all(folder);
}
