#pragma once

#include <array>
#include <optional>

#include "Core/Types.h"
#include "Voxel/ModelEdit.h"
#include "Voxel/VoxelRaycast.h"

namespace nova::voxel {

enum class ModelTool : u8 { Pencil, Erase, Box, Line, Sphere, Paint, Fill, Pick, Count };

struct ModelToolSettings {
    ModelTool tool = ModelTool::Pencil;
    u8 color = 1;      // voxel value: palette index + 1
    i32 brush = 1;     // width of the pencil, eraser, line and paint brush in voxels
    bool round = false; // brush shape: ball instead of cube
    i32 height = 1;    // layers of the box tool, away from the surface it was started on
};

// What the mouse does this frame. The ray is in voxel space, in the world the model stands in
// (its lowest corner at the origin).
struct ModelPointer {
    VoxelSpacePoint origin{};
    VoxelSpacePoint direction{0.0, 0.0, 1.0};
    bool pressed = false;
    bool down = false;
    bool released = false;
    bool erase = false; // remove instead of place (box, line, sphere, pencil)
    bool pick = false;  // take the color under the pointer instead of using the tool
    i32 wheel = 0;      // while dragging a box: more or fewer layers
};

// Turns mouse input into model edits. A drag stays on the surface it was started on, so that
// strokes do not climb onto what they just placed. One drag is one undo step.
class ModelTools {
public:
    static constexpr i32 kMaxBrush = 64;

    ModelToolSettings settings;

    // Returns the voxels the tool would touch (for an outline), if it points at anything.
    // `world` shows the model; the caller updates it with ModelEditor::TakeChanged().
    std::optional<ModelBox> Update(ModelEditor& editor, const VoxelModel& model, const VoxelWorld& world,
                                   const ModelPointer& pointer);
    // Forgets a drag in progress (nothing more is placed).
    void Cancel(ModelEditor& editor);
    [[nodiscard]] bool Dragging() const { return m_drag.has_value(); }

private:
    using Cell = std::array<i32, 3>;
    struct Drag {
        size_t axis = 1;   // normal of the surface the drag started on
        i32 outward = 1;   // its direction
        f64 plane = 0.0;   // where it lies on that axis
        Cell start{};
        Cell last{};
        bool erase = false;
    };

    [[nodiscard]] ModelBox BrushBox(const Cell& cell, size_t axis, i32 direction) const;
    void Stamp(ModelEditor& editor, const Cell& from, const Cell& to, size_t axis, i32 direction, u8 value) const;
    [[nodiscard]] static std::optional<Cell> OnPlane(const Drag& drag, const ModelPointer& pointer);
    [[nodiscard]] ModelBox DragBox(const Drag& drag) const;

    std::optional<Drag> m_drag;
};

} // namespace nova::voxel
