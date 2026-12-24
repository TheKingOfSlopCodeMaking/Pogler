#include <catch2/catch_test_macros.hpp>

#include "Voxel/ModelEdit.h"

using namespace nova;
using namespace nova::voxel;

namespace {
VoxelModel Empty(u32 x, u32 y, u32 z) {
    VoxelModel m;
    m.size = {x, y, z};
    m.voxels.assign(size_t{x} * y * z, 0);
    return m;
}
} // namespace

TEST_CASE("Model edits undo and redo stroke by stroke", "[voxel][model]") {
    VoxelModel model = Empty(20, 20, 20);
    ModelEditor edit(model);
    edit.BeginStroke();
    edit.Box({2, 0, 2}, {5, 3, 6}, 1);
    edit.Box({2, 0, 2}, {2, 0, 2}, 2); // changed twice within the stroke
    edit.EndStroke();
    CHECK(model.SolidCount() == 4u * 4 * 5);
    const ModelBox changed = edit.TakeChanged();
    CHECK(changed.min == std::array<i32, 3>{2, 0, 2});
    CHECK(changed.max == std::array<i32, 3>{6, 4, 7});
    CHECK(edit.TakeChanged().IsEmpty());

    edit.BeginStroke();
    edit.Sphere({10, 10, 10}, 3.0f, 3);
    edit.EndStroke();
    const VoxelModel both = model;
    edit.Undo();
    CHECK(model.SolidCount() == 80);
    edit.Undo();
    CHECK(model.SolidCount() == 0);
    CHECK_FALSE(edit.CanUndo());
    edit.Redo();
    edit.Redo();
    CHECK(model.voxels == both.voxels);

    // A new edit after an undo forgets the undone one.
    edit.Undo();
    edit.Voxel({0, 19, 0}, 1);
    edit.EndStroke();
    CHECK_FALSE(edit.CanRedo());
}

TEST_CASE("Model edits honor symmetry, painting and the borders", "[voxel][model]") {
    VoxelModel model = Empty(10, 4, 11);
    ModelEditor edit(model);
    edit.mirrorX = edit.mirrorZ = true;
    edit.Voxel({1, 0, 2}, 1);
    CHECK(model.SolidCount() == 4);
    CHECK(model.voxels[model.Index(8, 0, 8)] == 1);
    edit.mirrorX = edit.mirrorZ = false;

    edit.mode = ModelEditor::Mode::Paint;
    edit.Box({-100, -100, -100}, {100, 100, 100}, 2); // recolors, adds nothing
    CHECK(model.SolidCount() == 4);
    CHECK(model.voxels[model.Index(1, 0, 2)] == 2);

    edit.mode = ModelEditor::Mode::Set;
    edit.Line({0, 1, 0}, {9, 1, 0}, 0.0f, 3);
    CHECK(model.SolidCount() == 14);
    edit.Fill({0, 1, 0}, 4);
    CHECK(model.voxels[model.Index(9, 1, 0)] == 4);
    CHECK(model.voxels[model.Index(1, 0, 2)] == 2); // not connected
    edit.Voxel({-1, 0, 0}, 1);
    edit.Voxel({0, 4, 0}, 1);
    CHECK(model.SolidCount() == 14);
}
