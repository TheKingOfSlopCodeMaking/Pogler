#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cmath>
#include <thread>

#include "Editor/Editor.h"
#include "Jobs/JobSystem.h"
#include "Runtime/WorldEditor.h"
#include "Voxel/VoxelWorld.h"

using namespace nova;
using namespace nova::voxel;

namespace {

struct Workshop {
    MaterialRegistry materials = MaterialRegistry::CreateDefault();
    ObjectLibrary library{std::filesystem::path(NOVA_PROJECT_DIR) / "Models", materials};
    jobs::JobSystem jobs{4};
    VoxelWorld world;
    WorldObjects objects{library, [](ChunkCoord c, std::vector<MaterialId>& b) { if (c.y < 0) { std::ranges::fill(b, materials::Stone); } },
                         [](f64, f64) { return 0; }, -64};
    u32 changes = 0;
    WorldEditor editor{objects, library, world, nullptr, [](f64, f64) { return 0.0; },
                       [this](ObjectId id, const std::optional<ObjectSpec>& spec) { ++changes; objects.Change(id, spec); }};
    Workshop() {
        objects.Start({.voxels = world, .jobs = jobs, .isLoaded = [](ChunkCoord c) { return std::abs(c.x) < 60 && std::abs(c.z) < 60; },
                       .wasGenerated = [](ChunkCoord) { return false; }});
        editor.SetOpen(true);
    }
    // Looks from 10 m above and behind at a place on the ground (meters).
    static WorldPointer At(f64 x, f64 y, f64 z) {
        WorldPointer p;
        p.origin = {x * 40.0, y * 40.0 + 400.0, z * 40.0 - 300.0};
        p.direction = {0.0, -0.8, 0.6};
        return p;
    }
    void Frame(const WorldPointer& pointer, const WorldEditorKeys& keys = {}) {
        library.Update();
        editor.Update(0.05, pointer, keys);
        objects.Update(0.01);
        for (const auto& f : objects.TakeFinished()) {
            editor.Finished(f);
        }
    }
    void Settle(const WorldPointer& pointer) {
        Frame(pointer);
        for (int i = 0; i < 6000 && objects.IsBusy(); ++i) {
            Frame(pointer);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
    void Click(WorldPointer pointer) {
        pointer.pressed = pointer.down = true;
        Frame(pointer);
        pointer.pressed = pointer.down = false;
        pointer.released = true;
        Frame(pointer);
        pointer.released = false;
        Settle(pointer);
    }
};

ObjectSpec Hill() {
    ObjectSpec spec;
    spec.kind = ObjectSpec::Kind::Relief;
    spec.relief = {.width = 4.0f, .depth = 4.0f, .base = 0.5f, .hills = 0.5f, .scale = 3.0f, .seed = 3};
    return spec;
}

} // namespace

TEST_CASE("What is held is put down where the pointer shows, turned by the wheel", "[objects][editor]") {
    Workshop w;
    w.editor.Hold(Hill());
    WorldPointer p = Workshop::At(3, 0, 5);
    p.wheel = 2.0f;
    w.Frame(p);
    p.wheel = 0.0f;
    w.Click(p);
    REQUIRE(w.objects.All().size() == 1);
    const ObjectSpec& spec = w.objects.All()[0].spec;
    CHECK(spec.position[0] == Catch::Approx(3.0).margin(0.05));
    CHECK(spec.position[1] == Catch::Approx(0.0).margin(0.05));
    CHECK(spec.position[2] == Catch::Approx(5.0).margin(0.05));
    CHECK(spec.degrees[0] == 30.0f);
    CHECK(w.editor.Holding()); // the next one
    CHECK(w.editor.Cancel());
    CHECK_FALSE(w.editor.Holding());
}

TEST_CASE("Objects are selected by a click, moved, copied, deleted, and all of it undone", "[objects][editor]") {
    Workshop w;
    const ObjectId id = w.editor.Add(Hill());
    const WorldPointer on = Workshop::At(0, 0.5, 0), away = Workshop::At(10, 0, 0);
    w.Settle(away);
    w.Click(on);
    REQUIRE(w.editor.Selected() == id);
    w.Frame(on, {.move = true});
    CHECK(w.editor.Holding());
    w.Click(away);
    CHECK(w.objects.Find(id)->spec.position[0] == Catch::Approx(10.0).margin(0.05));
    CHECK(w.world.GetVoxel({0, 10, 0}).material == kAirMaterial);
    w.Frame(away, {.remove = true});
    w.Settle(away);
    CHECK(w.objects.All().empty());
    w.Frame(away, {.undo = true});
    w.Settle(away);
    REQUIRE(w.objects.Find(id));
    w.Frame(away, {.undo = true});
    w.Settle(away);
    CHECK(w.objects.Find(id)->spec.position[0] == 0.0f);
    w.Frame(away, {.undo = true});
    w.Settle(away);
    CHECK(w.objects.All().empty());
    w.Frame(away, {.redo = true});
    w.Settle(away);
    CHECK(w.objects.All().size() == 1);
}

TEST_CASE("Sliders of the panel change the object, as one step to undo", "[objects][editor]") {
    Workshop w;
    const ObjectId id = w.editor.Add(Hill());
    const WorldPointer away = Workshop::At(10, 0, 0);
    w.Settle(away);
    w.editor.Select(id);
    for (int i = 1; i <= 20; ++i) {
        BuildPanel panel;
        EditorFrame frame;
        w.editor.Describe(panel, frame);
        REQUIRE(panel.degrees);
        CHECK_FALSE(frame.lines.empty());
        (*panel.degrees)[0] = static_cast<f32>(i);
        panel.editing = i < 20;
        w.editor.Apply(panel);
        w.Settle(away);
    }
    w.Settle(away);
    CHECK(w.objects.Find(id)->spec.degrees[0] == 20.0f);
    CHECK(w.changes > 3); // it followed on the way
    w.Frame(away, {.undo = true});
    w.Settle(away);
    CHECK(w.objects.Find(id)->spec.degrees[0] == 0.0f);
}

TEST_CASE("A road is drawn point by point and bent by dragging a point", "[objects][editor][road]") {
    Workshop w;
    w.editor.DrawRoad();
    w.Click(Workshop::At(0, 0, -10));
    w.Click(Workshop::At(0, 0, 0));
    w.Click(Workshop::At(0, 0, 10));
    w.Frame(Workshop::At(20, 0, 0), {.finish = true});
    w.Settle(Workshop::At(20, 0, 0));
    REQUIRE(w.objects.All().size() == 1);
    const ObjectId id = w.objects.All()[0].id;
    REQUIRE(w.objects.Find(id)->spec.points.size() == 3);
    const f32 height = w.objects.Find(id)->spec.points[1][1];
    CHECK(height == Catch::Approx(0.9).margin(0.05));
    CHECK(w.world.GetVoxel({0, 35, 40}).material != kAirMaterial);

    w.editor.Select(id);
    WorldPointer p = Workshop::At(0, static_cast<f64>(height), 0);
    p.pressed = p.down = true;
    w.Frame(p);
    p = Workshop::At(6, static_cast<f64>(height), 0);
    p.down = true;
    w.Frame(p);
    CHECK(w.objects.Find(id)->spec.points[1][0] == Catch::Approx(0.0).margin(0.05)); // built when it is let go
    p.down = false;
    p.released = true;
    w.Frame(p);
    p.released = false;
    w.Settle(p);
    CHECK(w.objects.Find(id)->spec.points[1][0] == Catch::Approx(6.0).margin(0.05));
    CHECK(w.world.GetVoxel({240, 35, 40}).material != kAirMaterial);
    CHECK(w.world.GetVoxel({0, 35, 40}).material == kAirMaterial);
}

TEST_CASE("Things are leaned against walls and stand on the ground however they are turned", "[objects][editor]") {
    Workshop w;
    ObjectSpec box = Hill(); // 4 x 1 x 4 m
    WorldPointer wall;
    w.editor.Add(box);
    w.Settle(Workshop::At(10, 0, 0));
    wall.origin = {-800.0, 10.0, 0.0}; // at the side of it, x = -2 m
    wall.direction = {1.0, 0.0, 0.0};
    const auto beside = w.editor.PlaceAt(wall, box);
    REQUIRE(beside);
    CHECK((*beside)[0] == Catch::Approx(-4.0).margin(0.05));
    box.degrees = {0.0f, 0.0f, 90.0f};
    const auto tilted = w.editor.PlaceAt(Workshop::At(10, 0, 0), box);
    REQUIRE(tilted);
    CHECK((*tilted)[1] == Catch::Approx(2.0).margin(0.05));
}
