#pragma once

#include <array>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "Core/Error.h"
#include "Core/Types.h"
#include "Voxel/Connectivity.h"
#include "Voxel/Coordinates.h"
#include "Voxel/Materials.h"
#include "Voxel/Voxel.h"

namespace nova::voxel {

// One palette color of a model.
struct ModelColor {
    std::string name;
    std::string base = "masonry"; // engine material it behaves like (weight, strength)
    std::array<u8, 3> rgb{200, 200, 200}; // sRGB
    f32 emissive = 0.0f;
    f32 gloss = 0.0f;
    f32 grain = 0.1f;
    bool operator==(const ModelColor&) const = default;
};

// A named camera, in model voxels.
struct ModelView {
    std::string name;
    std::array<f32, 3> position{};
    std::array<f32, 3> target{};
    bool operator==(const ModelView&) const = default;
};

// The lighting a model wants to be shown in.
struct ModelEnvironment {
    f32 sunElevationDegrees = 50.0f;
    f32 sunAzimuthDegrees = -40.0f;
    f32 sunIntensity = 2.6f;
    f32 skyIntensity = 1.0f;
    f32 fog = 0.005f;
    f32 exposure = 0.8f;
    f32 bloom = 0.06f;
    std::array<u8, 3> horizon{180, 206, 237}; // sRGB
    std::array<u8, 3> zenith{111, 155, 220};
    bool operator==(const ModelEnvironment&) const = default;
};

// A detailed voxel model: a dense box of palette indices (see interop::LoadModel for where they
// come from, Docs/Modeling.md for the script language).
struct VoxelModel {
    std::array<u32, 3> size{};
    std::vector<ModelColor> palette; // at most 255
    std::vector<u8> voxels;          // 0 = empty, else palette index + 1; x + size.x * (z + size.z * y)
    std::vector<ModelView> views;
    ModelEnvironment environment;

    [[nodiscard]] size_t Index(u32 x, u32 y, u32 z) const {
        return x + size_t{size[0]} * (z + size_t{size[2]} * y);
    }
    [[nodiscard]] u64 SolidCount() const;
};

// Linear color of an sRGB one, and back (rounded).
[[nodiscard]] LinearColor ToLinear(const std::array<u8, 3>& srgb);
[[nodiscard]] std::array<u8, 3> ToSrgb(const LinearColor& linear);

// The engine material for a model color. Colors with equal properties share one material, whose
// name spells out all of them ("#b9ab8e masonry e0 g0.4 n0.1"), so that the material can be
// recreated from its name alone (a saved world stores the names).
[[nodiscard]] Result<MaterialId> RegisterModelColor(MaterialRegistry& materials, const ModelColor& color);
[[nodiscard]] std::string ModelMaterialName(const ModelColor& color);
[[nodiscard]] Result<ModelColor> ParseModelMaterialName(std::string_view name);

// Material per voxel value: [0] = air, [i + 1] = palette[i].
[[nodiscard]] Result<std::vector<MaterialId>> RegisterModelPalette(MaterialRegistry& materials,
                                                                   const VoxelModel& model);

// Overwrites the voxels of chunk `coord` (kChunkVolume entries, XZY) that the model fills when its
// lowest corner is at `origin`; empty model voxels leave the chunk as it is. Returns whether
// anything was written.
bool StampModel(const VoxelModel& model, std::span<const MaterialId> ids, VoxelCoord origin, ChunkCoord coord,
                std::span<MaterialId> materials);

// The part of a model between two corners (max exclusive) as a loose voxel grid of its own.
[[nodiscard]] DetachedCluster CutFromModel(const VoxelModel& model, std::span<const MaterialId> ids, const std::array<i32, 3>& min,
                                           const std::array<i32, 3>& max);

} // namespace nova::voxel
