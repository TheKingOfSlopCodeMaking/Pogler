#pragma once

#include <array>
#include <span>
#include <vector>

#include "Core/Types.h"
#include "Voxel/Voxel.h"

namespace nova::voxel {

// An axis-aligned box of voxels, [min, max) in grid coordinates.
struct VoxelBox {
    std::array<i32, 3> min{};
    std::array<i32, 3> max{};
    MaterialId material = kAirMaterial; // the box's material (first voxel's when not split by material)

    [[nodiscard]] i64 Volume() const {
        return i64{max[0] - min[0]} * (max[1] - min[1]) * (max[2] - min[2]);
    }
};

// Covers every solid voxel of a dense grid (XZY order: x + sx * (z + sz * y)) with
// non-overlapping boxes, greedily: grow along X, then Z, then Y. Used for collision shapes,
// where a few hundred boxes are far cheaper than one shape per voxel.
// splitByMaterial: boxes only merge voxels of one material (needed when the material decides
// the box's density, i.e. for dynamic debris); static collision ignores materials.
[[nodiscard]] std::vector<VoxelBox> DecomposeIntoBoxes(std::span<const MaterialId> grid, std::array<i32, 3> dims,
                                                       bool splitByMaterial);

// Covers every solid voxel with at most `maxBoxes` non-overlapping boxes that enclose as little air as
// they can: starts from one box around everything and keeps splitting the one with the most air in it,
// shrinking both halves to what is in them. Stops early once at most `tolerance` of the covered volume
// is air. For collision shapes: a jagged piece takes hundreds of exact boxes, and the work of the
// physics grows with the number of boxes that are near one another. Materials are ignored; the
// `material` of the boxes is not set.
[[nodiscard]] std::vector<VoxelBox> CoverWithBoxes(std::span<const MaterialId> grid, std::array<i32, 3> dims,
                                                   size_t maxBoxes, f32 tolerance);

} // namespace nova::voxel
