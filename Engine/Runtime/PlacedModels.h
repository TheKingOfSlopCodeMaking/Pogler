#pragma once

#include <filesystem>
#include <functional>
#include <memory>
#include <span>
#include <vector>

#include "Core/Error.h"
#include "Core/Types.h"
#include "Voxel/Model.h"

namespace nova {

// Models standing in the game world. They are part of what the world generates: a saved world
// only stores what was changed, plus (in a text file next to it) which models stand where and the
// materials they brought along, in order, so that material numbers in saved chunks stay valid.
//
// Fill it on the main thread, then share it read-only with generation jobs.
class PlacedModels {
public:
    using GroundHeight = std::function<i32(i32 x, i32 z)>; // voxels

    // Puts the middle of the model's base at (x, z) voxels, on the highest ground under it.
    Result<void> Add(const std::filesystem::path& path, i32 x, i32 z, const GroundHeight& ground,
                     voxel::MaterialRegistry& materials);

    // Puts the middle of the model's base exactly there (voxels), without a foundation.
    Result<void> AddAt(const std::filesystem::path& path, voxel::VoxelCoord base, voxel::MaterialRegistry& materials);

    // The list next to a world file. Loading a list that does not exist does nothing. Models whose
    // file is gone are left out with a warning.
    // `onlyMaterials`: take the materials (edited chunks refer to them), not the models.
    Result<void> Load(const std::filesystem::path& list, voxel::MaterialRegistry& materials, bool onlyMaterials = false);
    Result<void> Save(const std::filesystem::path& list, const voxel::MaterialRegistry& materials) const;

    [[nodiscard]] bool Empty() const { return m_models.empty(); }
    [[nodiscard]] size_t Count() const { return m_models.size(); }
    [[nodiscard]] voxel::VoxelCoord Origin(size_t i) const { return m_models[i].origin; }
    [[nodiscard]] std::array<u32, 3> Size(size_t i) const { return m_models[i].model->size; }
    [[nodiscard]] i32 TopVoxel() const; // the highest one, exclusive
    // Writes the models' voxels in chunk `coord` over `buffer`, with a stone foundation down to the
    // ground. Returns whether anything was written.
    bool Stamp(voxel::ChunkCoord coord, std::span<voxel::MaterialId> buffer) const;

private:
    struct Placed {
        std::filesystem::path path;
        std::shared_ptr<const voxel::VoxelModel> model;
        std::vector<voxel::MaterialId> ids;
        voxel::VoxelCoord origin; // lowest corner
        i32 lowestGround = 0;
    };
    Result<Placed> Open(const std::filesystem::path& path, voxel::MaterialRegistry& materials) const;

    std::vector<Placed> m_models;
};

} // namespace nova
