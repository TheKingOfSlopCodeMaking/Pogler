#pragma once

#include <filesystem>
#include <future>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "Core/Error.h"
#include "Runtime/ObjectSpec.h"
#include "Voxel/Materials.h"
#include "Voxel/Model.h"

namespace nova {

// The models objects are made of, by name: every script and model file under a folder. Read when they are
// first wanted, in the background; their materials are registered on the main thread.
class ObjectLibrary {
public:
    struct Model {
        std::shared_ptr<const voxel::VoxelModel> model;
        std::vector<voxel::MaterialId> ids;
    };

    ObjectLibrary(std::filesystem::path folder, voxel::MaterialRegistry& materials);
    ~ObjectLibrary(); // waits for what is being read

    [[nodiscard]] const std::vector<std::string>& Names() const { return m_names; }
    [[nodiscard]] bool Has(std::string_view name) const;

    // Null while it is not read yet (reading starts now) and if it cannot be read (see Problem).
    [[nodiscard]] const Model* Get(const std::string& name);
    [[nodiscard]] std::string Problem(const std::string& name) const; // empty = none so far
    // Reads it at once; for loading a scene, where nobody waits for a picture.
    Result<const Model*> GetNow(const std::string& name);

    // Takes over what was read. Returns whether there are new materials.
    bool Update();

    // What the shape of an object needs. Null while models are missing.
    [[nodiscard]] bool IsReady(const ObjectSpec& spec);
    [[nodiscard]] std::string ProblemOf(const ObjectSpec& spec) const;

private:
    struct Slot {
        std::future<Result<voxel::VoxelModel>> reading;
        Model model;
        std::string problem;
    };
    Result<void> Take(Slot& slot, Result<voxel::VoxelModel>&& read);
    [[nodiscard]] std::filesystem::path FileOf(const std::string& name) const;

    std::filesystem::path m_folder;
    voxel::MaterialRegistry& m_materials;
    std::vector<std::string> m_names;
    std::map<std::string, Slot> m_slots;
};

// The models the parts of a road come from.
inline constexpr const char* kRoadDeck = "highway/deck";
inline constexpr const char* kRoadPier = "highway/pier";
inline constexpr const char* kRoadLamp = "highway/lamp";

} // namespace nova
