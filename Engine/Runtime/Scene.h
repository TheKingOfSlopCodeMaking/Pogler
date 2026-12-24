#pragma once

#include <array>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "Core/Error.h"
#include "Core/Types.h"
#include "Runtime/ObjectSpec.h"
#include "Runtime/WorldSystem.h"
#include "Voxel/Chunk.h"
#include "Voxel/Hills.h"
#include "Voxel/Materials.h"
#include "Water/WaterView.h"

namespace nova {

class PlacedModels;

// A place made of models instead of terrain: what stands where, the river, the time of day, the
// boat and the character. Read from a text file (Docs/Modeling.md, "Scenes"); all lengths in it are
// meters. The whole scene stays loaded.
struct Scene {
    struct Ground { // solid from far below up to `top`
        f32 minX = 0, minZ = 0, maxX = 0, maxZ = 0, top = 0;
        voxel::MaterialId material = voxel::materials::Stone;
    };
    struct River {
        f32 minX = 0, minZ = 0, maxX = 0, maxZ = 0;
        f32 level = 0; // of the surface
        f32 bed = -2;
    };
    struct Model {
        std::filesystem::path path;
        f32 x = 0, y = 0, z = 0; // middle of the base
    };
    struct Actor {
        std::filesystem::path path;
        f32 x = 0, z = 0;
        f32 heading = 0; // degrees, 0 = +z, 90 = +x
    };

    f32 hour = 12.0f;
    f32 clouds = 0.0f;
    f32 fog = 0.004f;
    f32 bottom = -4.0f; // nothing is loaded below
    std::vector<Ground> grounds;
    std::shared_ptr<const voxel::Hills> hills; // a landscape as the ground
    std::optional<River> river;
    std::vector<Model> models;
    std::vector<ObjectSpec> objects; // what the in-game editor can take hold of; models from Models/
    struct Area {
        f32 minX = 0, minZ = 0, maxX = 0, maxZ = 0, top = 0;
    };
    std::optional<Area> area; // room to build in, beyond what stands there
    std::optional<Actor> boat;
    std::optional<Actor> car;  // stands on the highest ground there
    std::optional<Actor> hero;
    std::optional<Actor> launcher; // lies on the ground there
    std::optional<std::array<f32, 5>> camera; // x y z yaw pitch

    // `folder` = where relative model paths start.
    [[nodiscard]] static Result<Scene> Parse(std::string_view text, const std::filesystem::path& folder);
    [[nodiscard]] static Result<Scene> Load(const std::filesystem::path& file);

    // The river in voxels (empty box = none).
    [[nodiscard]] water::RiverBox RiverVoxels() const;
    // Fills one chunk with ground and river bed; returns the number of solid voxels.
    u32 FillGround(voxel::ChunkCoord coord, std::vector<voxel::MaterialId>& buffer) const;
    // Height of the ground alone (hills included), or of the river's bed (voxels).
    [[nodiscard]] i32 GroundAt(f64 x, f64 z) const;
    [[nodiscard]] i32 BottomVoxel() const;
    // Loads everything at once: the ground, the models, and the chunks that objects and a saved world's changes are in.
    [[nodiscard]] StreamingSettings Streaming(const PlacedModels& models, std::span<const voxel::ChunkCoord> others = {}) const;
};

} // namespace nova
