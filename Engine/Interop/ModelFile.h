#pragma once

#include <filesystem>

#include "Core/Error.h"
#include "Voxel/Model.h"

namespace nova::interop {

// Runs a modelling script (*.rhai) or reads a model file (*.nvm). Mistakes in a script come back
// as a readable message with the line number. Safe to call from any thread.
[[nodiscard]] Result<voxel::VoxelModel> LoadModel(const std::filesystem::path& path);

// Writes a model file (*.nvm); the previous version stays intact if anything goes wrong.
[[nodiscard]] Result<void> SaveModel(const std::filesystem::path& path, const voxel::VoxelModel& model);

} // namespace nova::interop
