#pragma once

#include <array>
#include <vector>

#include "Core/Types.h"
#include "Voxel/Model.h"

namespace nova::voxel {

// Box of model voxels, [min, max) per axis.
struct ModelBox {
    std::array<i32, 3> min{};
    std::array<i32, 3> max{};
    [[nodiscard]] bool IsEmpty() const { return min[0] >= max[0] || min[1] >= max[1] || min[2] >= max[2]; }
    void Include(const ModelBox& other);
};

// Editing operations on a voxel model with unlimited-step undo (bounded by memory).
//
// Changes between BeginStroke() and EndStroke() are undone together. Every operation honors the
// symmetry planes (through the middle of the model) and the mode. The caller shows the result by
// refreshing TakeChanged().
class ModelEditor {
public:
    enum class Mode : u8 {
        Set,   // place voxels (value 0 erases)
        Paint, // recolor existing voxels only
    };
    static constexpr size_t kMaxUndoChanges = 64 * 1024 * 1024 / 8; // about 64 MiB of history

    explicit ModelEditor(VoxelModel& model) : m_model(&model) {}

    bool mirrorX = false;
    bool mirrorZ = false;
    Mode mode = Mode::Set;

    void BeginStroke();
    void EndStroke();

    // Coordinates may lie outside the model; what is outside is ignored.
    void Voxel(std::array<i32, 3> at, u8 value);
    void Box(std::array<i32, 3> a, std::array<i32, 3> b, u8 value); // both corners inclusive
    void Sphere(std::array<i32, 3> center, f32 radius, u8 value);
    void Line(std::array<i32, 3> a, std::array<i32, 3> b, f32 radius, u8 value);
    // Recolors the connected area of equal voxels around `at` (6-neighbours, at most maxVoxels).
    void Fill(std::array<i32, 3> at, u8 value, size_t maxVoxels = 4'000'000);

    [[nodiscard]] bool CanUndo() const { return !m_undo.empty(); }
    [[nodiscard]] bool CanRedo() const { return !m_redo.empty(); }
    void Undo();
    void Redo();
    void ClearHistory();

    // The box of voxels changed since the last call.
    [[nodiscard]] ModelBox TakeChanged();
    [[nodiscard]] bool Modified() const { return m_modified; }
    void MarkSaved() { m_modified = false; }
    void MarkModified() { m_modified = true; } // something besides voxels changed (colors, views)

private:
    struct Change {
        u32 index;
        u8 before;
        u8 after;
    };
    using Stroke = std::vector<Change>;

    void Put(i32 x, i32 y, i32 z, u8 value);       // with symmetry
    void PutOne(i32 x, i32 y, i32 z, u8 value);
    void Touch(i32 x, i32 y, i32 z);
    void Apply(const Stroke& stroke, bool forward);

    VoxelModel* m_model;
    std::vector<Stroke> m_undo;
    std::vector<Stroke> m_redo;
    Stroke m_stroke;
    size_t m_undoChanges = 0;
    ModelBox m_changed;
    bool m_modified = false;
};

} // namespace nova::voxel
