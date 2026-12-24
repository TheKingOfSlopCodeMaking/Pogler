#pragma once

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "Core/Error.h"
#include "Core/Types.h"
#include "Jobs/JobSystem.h"
#include "Runtime/WorldSystem.h"
#include "Voxel/Model.h"
#include "Voxel/ModelEdit.h"

namespace nova {

// The model workshop (--model FILE): one model standing on an empty floor, its lowest corner at
// the world origin, in the lighting it asks for.
//
// Scripts (*.rhai) are rebuilt in the background whenever a script in their folder is saved.
// Clicked edits go through Editor(); PushEdits() shows them in the world.
class ModelStudio {
public:
    // Opens a script or model file; a *.nvm that does not exist yet starts as an empty model.
    static Result<std::unique_ptr<ModelStudio>> Open(const std::filesystem::path& path,
                                                     voxel::MaterialRegistry& materials);
    ~ModelStudio(); // waits for a rebuild in progress

    ModelStudio(const ModelStudio&) = delete;
    ModelStudio& operator=(const ModelStudio&) = delete;

    [[nodiscard]] const voxel::VoxelModel& Model() const { return m_model; }
    [[nodiscard]] voxel::ModelEditor& Editor() { return m_editor; }
    [[nodiscard]] const std::filesystem::path& Path() const { return m_path; }
    // Message of the last failed rebuild ("" = fine).
    [[nodiscard]] const std::string& LastError() const { return m_lastError; }

    // Floor plus model, for WorldSystem; and streaming settings that keep all of it loaded.
    [[nodiscard]] ChunkGenerator Generator() const;
    [[nodiscard]] StreamingSettings Streaming() const;

    // Looks for saved scripts now and then and swaps in the rebuilt model. True = the model (and
    // the material table) changed.
    bool Update(f64 deltaSeconds, jobs::JobSystem& jobs, voxel::MaterialRegistry& materials, voxel::VoxelWorld& world);

    // Copies what the editor changed into the world.
    void PushEdits(voxel::VoxelWorld& world);
    // Adds or changes a palette color (index = palette size to add).
    Result<void> SetColor(size_t index, const voxel::ModelColor& color, voxel::MaterialRegistry& materials,
                          voxel::VoxelWorld& world);
    // Changes the size; voxels keep their distance from the lowest corner, what no longer fits is lost.
    Result<void> Resize(const std::array<u32, 3>& size, voxel::VoxelWorld& world);
    // Shows the whole model again (after it was damaged in the world).
    void Restore(voxel::VoxelWorld& world) const;
    [[nodiscard]] std::vector<voxel::ModelView>& Views() { return m_model.views; }
    // Drops clicked edits and rebuilds the script (or reloads the file).
    void DiscardEdits();
    // Saves as *.nvm. Edits of a script's model go to a .nvm next to it, which is then the open file.
    Result<void> Save();
    void SetEnvironment(const voxel::ModelEnvironment& environment) { m_model.environment = environment; }

    // Finds a view by name, or the first one.
    [[nodiscard]] const voxel::ModelView* FindView(std::string_view name) const;

private:
    struct Rebuild {
        jobs::JobHandle handle;
        std::optional<Result<voxel::VoxelModel>> result;
    };

    explicit ModelStudio(voxel::VoxelModel model) : m_model(std::move(model)), m_editor(m_model) {}
    [[nodiscard]] std::filesystem::file_time_type NewestSource() const;
    void ShowBox(voxel::VoxelWorld& world, const voxel::ModelBox& box) const;

    std::filesystem::path m_path;
    voxel::VoxelModel m_model;
    voxel::ModelEditor m_editor;
    std::vector<voxel::MaterialId> m_ids;
    voxel::MaterialId m_floor = 0;
    std::filesystem::file_time_type m_sourceTime{};
    f64 m_untilCheck = 0.0;
    std::unique_ptr<Rebuild> m_rebuild;
    jobs::JobSystem* m_jobs = nullptr; // of the rebuild in progress
    bool m_reload = false;
    std::string m_lastError;
};

} // namespace nova
