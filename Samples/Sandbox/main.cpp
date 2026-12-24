// NovaSandbox - Phase 1 sample: window, Direct3D 12 device, swap chain, depth buffer,
// fly camera and a procedural voxel field.

#include <cstdio>
#include <filesystem>
#include <string_view>
#include <vector>

#include "Core/Log.h"
#include "Core/Paths.h"
#include "Runtime/Application.h"
#include "Runtime/CommandLine.h"

int main(int argc, char** argv) {
    nova::log::Initialize(nova::ExecutableDirectory() / "nova.log");

    std::vector<std::string_view> args;
    args.reserve(argc > 1 ? static_cast<size_t>(argc - 1) : 0);
    for (int i = 1; i < argc; ++i) {
        args.emplace_back(argv[i]);
    }

    nova::CommandLineOptions options = nova::ParseCommandLine(args);
    // Started without any options (a double click): the main menu and behind it the hills, if
    // it lies beside the program.
    if (const auto scene = nova::ExecutableDirectory() / "Scenes" / "hills.scene"; args.empty() && std::filesystem::exists(scene)) {
        options.scenePath = scene.string();
        options.menu = true;
    }
    if (!options.errors.empty()) {
        for (const auto& error : options.errors) {
            std::fprintf(stderr, "error: %s\n", error.c_str());
        }
        std::fprintf(stderr, "%.*s", static_cast<int>(nova::CommandLineUsage().size()), nova::CommandLineUsage().data());
        return 2;
    }
    if (options.showHelp) {
        std::printf("%.*s", static_cast<int>(nova::CommandLineUsage().size()), nova::CommandLineUsage().data());
        return 0;
    }

    std::vector<nova::ApplicationDesc::PlacedModel> placedModels;
    for (const auto& p : options.placedModels) {
        placedModels.push_back({p.path, p.x, p.z});
    }

    int exitCode = 0;
    {
        nova::Application app({
            .title = "NOVA Voxel Engine",
            .width = options.width,
            .height = options.height,
            .vsync = options.vsync,
            .debugLayer = options.debugLayer,
            .gpuValidation = options.gpuValidation,
            .useWarp = options.useWarp,
            .maxFrames = options.maxFrames,
            .exitAfterLoad = options.exitAfterLoad,
            .workerThreads = options.workerThreads,
            .worldSeed = options.seed,
            .viewRadiusChunks = options.viewRadiusChunks,
            .hour = options.hour,
            .screenshotPath = options.screenshotPath,
            .saveOnExit = options.saveOnExit,
            .scriptedBlasts = options.blasts,
            .scriptedPours = options.pours,
            .stressBlasts = options.stressBlasts,
            .stressRadius = options.stressRadius,
            .debrisShots = options.debrisShots,
            .cameraOverride = options.camera,
            .worldPath = options.worldPath,
            .modelPath = options.modelPath,
            .modelView = options.modelView,
            .placedModels = std::move(placedModels),
            .scenePath = options.scenePath,
            .playScript = options.playScript,
            .menu = options.menu,
            .noWater = options.noWater,
            .debugView = options.debugView,
            .noRayTracing = options.noRayTracing,
            .showEditor = options.showEditor,
        });
        exitCode = app.Run();
    }

    nova::log::Shutdown();
    return exitCode;
}
