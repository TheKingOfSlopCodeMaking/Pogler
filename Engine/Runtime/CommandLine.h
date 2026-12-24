#pragma once

#include <array>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "Core/Types.h"

namespace nova {

struct CommandLineOptions {
    bool useWarp = false;
    bool vsync = true;
    bool debugLayer = NOVA_DEBUG != 0; // on by default in Debug builds only
    bool gpuValidation = false;
    u32 width = 1600;
    u32 height = 900;
    u64 maxFrames = 0; // 0 = run until closed; >0 = exit after N frames (smoke tests, CI)
    bool exitAfterLoad = false; // exit once the world has been generated, meshed and uploaded
    u32 workerThreads = 0;      // 0 = automatic
    u64 seed = 1337;
    i32 viewRadiusChunks = 16;
    f32 hour = 12.0f; // --time: time of day in the game world, [0, 24)
    std::string screenshotPath;
    std::string worldPath;
    std::string modelPath; // --model: open the model workshop with this script or model file
    std::string scenePath; // --scene: a scene file instead of the terrain world
    std::string playScript; // --play: the scene's character plays this by itself (see PlayScript)
    bool menu = false; // --menu: the main menu first
    std::string modelView; // --view: start at this view of the model
    struct PlacedModel {
        std::string path;
        f32 x = 0.0f; // meters
        f32 z = 0.0f;
        bool operator==(const PlacedModel&) const = default;
    };
    std::vector<PlacedModel> placedModels; // --place FILE X Z (repeatable)
    bool saveOnExit = false;
    bool noWater = false;
    u8 debugView = 0; // --debug-view ssao|bloom|notaa
    bool noRayTracing = false; // --no-rt
    bool showEditor = false;   // --editor
    std::vector<std::array<f32, 4>> blasts; // x y z radius (meters); the option may be repeated
    std::vector<std::array<f32, 4>> pours;  // --pour X Y Z R: like the water tool held there for 3 s
    u32 stressBlasts = 0; // --stress N: N explosions across the scene, 4 per second
    f32 stressRadius = 0.6f; // --stress-radius M: the largest of them, meters (the smallest are 40 % of that)
    u32 debrisShots = 0;  // --shoot-debris N: N explosions aimed at the debris of the scripted blasts
    std::optional<std::array<f32, 5>> camera; // x y z (meters) yaw pitch (degrees)
    bool showHelp = false;
    std::vector<std::string> errors;
};

// Parses arguments (excluding argv[0]). Unknown or malformed arguments are collected in
// `errors` rather than aborting, so the caller can report all of them at once.
CommandLineOptions ParseCommandLine(std::span<const std::string_view> args);

std::string_view CommandLineUsage();

} // namespace nova
