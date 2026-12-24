#include "Voxel/ModelTools.h"

#include <algorithm>
#include <cmath>

#include "Voxel/VoxelWorld.h"

namespace nova::voxel {
namespace {

constexpr f64 kReach = 6000.0; // voxels

size_t AxisOf(const std::array<i32, 3>& normal) {
    return normal[0] != 0 ? 0 : normal[2] != 0 ? 2 : 1;
}

} // namespace

ModelBox ModelTools::BrushBox(const Cell& cell, size_t axis, i32 direction) const {
    const i32 size = std::clamp(settings.brush, 1, kMaxBrush);
    ModelBox box;
    for (size_t i = 0; i < 3; ++i) {
        // Centered on the cell across the surface, growing from it along the normal.
        const i32 low = i != axis ? cell[i] - (size - 1) / 2 : direction > 0 ? cell[i] : cell[i] - size + 1;
        box.min[i] = low;
        box.max[i] = low + size;
    }
    return box;
}

void ModelTools::Stamp(ModelEditor& editor, const Cell& from, const Cell& to, size_t axis, i32 direction, u8 value) const {
    i32 steps = 1;
    for (size_t i = 0; i < 3; ++i) {
        steps = std::max(steps, std::abs(to[i] - from[i]));
    }
    for (i32 s = 0; s <= steps; ++s) {
        Cell at{};
        for (size_t i = 0; i < 3; ++i) {
            at[i] = from[i] + static_cast<i32>(std::lround(static_cast<f64>(to[i] - from[i]) * s / steps));
        }
        const ModelBox box = BrushBox(at, axis, direction);
        if (settings.round && settings.brush > 2) {
            const i32 half = (box.max[0] - box.min[0]) / 2;
            editor.Sphere({box.min[0] + half, box.min[1] + half, box.min[2] + half}, static_cast<f32>(half) + 0.2f, value);
        } else {
            editor.Box(box.min, {box.max[0] - 1, box.max[1] - 1, box.max[2] - 1}, value);
        }
    }
}

std::optional<ModelTools::Cell> ModelTools::OnPlane(const Drag& drag, const ModelPointer& pointer) {
    const f64 slope = pointer.direction[drag.axis];
    if (std::abs(slope) < 1e-9) {
        return std::nullopt;
    }
    const f64 t = (drag.plane - pointer.origin[drag.axis]) / slope;
    if (t <= 0.0 || t > kReach) {
        return std::nullopt;
    }
    Cell cell{};
    for (size_t i = 0; i < 3; ++i) {
        cell[i] = i == drag.axis ? drag.start[i] : static_cast<i32>(std::floor(pointer.origin[i] + pointer.direction[i] * t));
    }
    return cell;
}

ModelBox ModelTools::DragBox(const Drag& drag) const {
    ModelBox box;
    for (size_t i = 0; i < 3; ++i) {
        box.min[i] = std::min(drag.start[i], drag.last[i]);
        box.max[i] = std::max(drag.start[i], drag.last[i]) + 1;
    }
    if (settings.tool == ModelTool::Sphere) {
        f64 squared = 0.0;
        for (size_t i = 0; i < 3; ++i) {
            const f64 d = drag.last[i] - drag.start[i];
            squared += d * d;
        }
        const i32 r = static_cast<i32>(std::lround(std::sqrt(squared)));
        for (size_t i = 0; i < 3; ++i) {
            box.min[i] = drag.start[i] - r;
            box.max[i] = drag.start[i] + r + 1;
        }
    } else if (settings.tool == ModelTool::Box) {
        const i32 more = std::max(settings.height, 1) - 1;
        // Placing grows away from the surface, removing cuts into it.
        ((drag.outward > 0) != drag.erase ? box.max[drag.axis] : box.min[drag.axis]) +=
            (drag.outward > 0) != drag.erase ? more : -more;
    } else {
        const i32 r = (std::clamp(settings.brush, 1, kMaxBrush) - 1) / 2;
        for (size_t i = 0; i < 3; ++i) {
            box.min[i] -= r;
            box.max[i] += r;
        }
    }
    return box;
}

void ModelTools::Cancel(ModelEditor& editor) {
    m_drag.reset();
    editor.EndStroke();
}

std::optional<ModelBox> ModelTools::Update(ModelEditor& editor, const VoxelModel& model, const VoxelWorld& world,
                                           const ModelPointer& pointer) {
    const auto hit = RaycastVoxels(world, pointer.origin, pointer.direction, kReach);
    const auto modelValue = [&](const VoxelCoord& v) -> u8 {
        const bool inside = v.x >= 0 && v.y >= 0 && v.z >= 0 && v.x < static_cast<i32>(model.size[0]) &&
                            v.y < static_cast<i32>(model.size[1]) && v.z < static_cast<i32>(model.size[2]);
        return inside ? model.voxels[model.Index(static_cast<u32>(v.x), static_cast<u32>(v.y), static_cast<u32>(v.z))] : u8{0};
    };
    const ModelTool tool = settings.tool;

    if (!m_drag) {
        if (!hit) {
            return std::nullopt;
        }
        const Cell solid{hit->voxel.x, hit->voxel.y, hit->voxel.z};
        const Cell free{solid[0] + hit->normal[0], solid[1] + hit->normal[1], solid[2] + hit->normal[2]};
        const size_t axis = AxisOf(hit->normal);
        const i32 outward = hit->normal[axis] < 0 ? -1 : 1;
        const ModelBox single{solid, {solid[0] + 1, solid[1] + 1, solid[2] + 1}};
        if (pointer.pick || tool == ModelTool::Pick) {
            if (const u8 value = modelValue(hit->voxel); pointer.pressed && value != 0) {
                settings.color = value;
            }
            return single;
        }
        if (tool == ModelTool::Fill) {
            if (pointer.pressed) {
                editor.BeginStroke();
                editor.Fill(solid, settings.color);
                editor.EndStroke();
            }
            return single;
        }
        const bool erase = tool == ModelTool::Erase || (pointer.erase && tool != ModelTool::Paint);
        const bool onSolid = erase || tool == ModelTool::Paint;
        const Cell start = onSolid ? solid : free;
        if (!pointer.pressed) {
            return tool == ModelTool::Box || tool == ModelTool::Sphere ? ModelBox{start, {start[0] + 1, start[1] + 1, start[2] + 1}}
                                                                       : BrushBox(start, axis, onSolid ? -outward : outward);
        }
        m_drag = Drag{axis, outward, hit->point[axis], start, start, erase};
        editor.BeginStroke();
    }

    Drag& drag = *m_drag;
    const u8 value = drag.erase ? u8{0} : settings.color;
    const i32 inOut = drag.erase || tool == ModelTool::Paint ? -drag.outward : drag.outward;
    std::optional<ModelBox> outline;
    if (tool == ModelTool::Paint) {
        // Painting follows the surface; nothing is placed, so it cannot climb.
        if (hit) {
            const Cell at{hit->voxel.x, hit->voxel.y, hit->voxel.z};
            const size_t axis = AxisOf(hit->normal);
            const i32 inward = hit->normal[axis] < 0 ? 1 : -1;
            editor.mode = ModelEditor::Mode::Paint;
            Stamp(editor, drag.last, at, axis, inward, value);
            editor.mode = ModelEditor::Mode::Set;
            drag.last = at;
            outline = BrushBox(at, axis, inward);
        }
    } else {
        const Cell before = drag.last;
        if (const auto cell = OnPlane(drag, pointer)) {
            drag.last = *cell;
        }
        if (tool == ModelTool::Pencil || tool == ModelTool::Erase) {
            Stamp(editor, before, drag.last, drag.axis, inOut, value);
            outline = BrushBox(drag.last, drag.axis, inOut);
        } else {
            if (tool == ModelTool::Box) {
                settings.height = std::clamp(settings.height + pointer.wheel, 1, 1024);
            }
            if (tool == ModelTool::Line && hit && !drag.erase && modelValue(hit->voxel) != 0) {
                // Lines may end on another surface of the model.
                drag.last = {hit->voxel.x + hit->normal[0], hit->voxel.y + hit->normal[1], hit->voxel.z + hit->normal[2]};
            }
            outline = DragBox(drag);
        }
    }

    if (pointer.released || !pointer.down) {
        const ModelBox box = DragBox(drag);
        if (tool == ModelTool::Box) {
            editor.Box(box.min, {box.max[0] - 1, box.max[1] - 1, box.max[2] - 1}, value);
        } else if (tool == ModelTool::Sphere) {
            const f32 radius = static_cast<f32>(box.max[0] - box.min[0] - 1) * 0.5f;
            editor.Sphere(drag.start, radius + 0.2f, value);
        } else if (tool == ModelTool::Line) {
            editor.Line(drag.start, drag.last, static_cast<f32>(std::clamp(settings.brush, 1, kMaxBrush) - 1) * 0.5f + 0.2f, value);
        }
        m_drag.reset();
        editor.EndStroke();
    }
    return outline;
}

} // namespace nova::voxel
