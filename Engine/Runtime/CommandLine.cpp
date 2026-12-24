#include "Runtime/CommandLine.h"

#include <charconv>
#include <format>

namespace nova {
namespace {

template <class T>
bool ParseNumber(std::string_view text, T& out) {
    const char* first = text.data();
    const char* last = text.data() + text.size();
    const auto [ptr, ec] = std::from_chars(first, last, out);
    return ec == std::errc{} && ptr == last;
}

} // namespace

CommandLineOptions ParseCommandLine(std::span<const std::string_view> args) {
    CommandLineOptions options;

    for (size_t i = 0; i < args.size(); ++i) {
        const std::string_view arg = args[i];
        auto nextValue = [&](std::string_view name) -> std::string_view {
            if (i + 1 >= args.size()) {
                options.errors.push_back(std::format("{} expects a value", name));
                return {};
            }
            return args[++i];
        };

        if (arg == "--help" || arg == "-h") {
            options.showHelp = true;
        } else if (arg == "--warp") {
            options.useWarp = true;
        } else if (arg == "--vsync") {
            options.vsync = true;
        } else if (arg == "--no-vsync") {
            options.vsync = false;
        } else if (arg == "--debug-layer") {
            options.debugLayer = true;
        } else if (arg == "--no-debug-layer") {
            options.debugLayer = false;
        } else if (arg == "--gpu-validation") {
            options.gpuValidation = true;
            options.debugLayer = true; // GPU validation is part of the debug layer
        } else if (arg == "--frames") {
            const std::string_view value = nextValue(arg);
            if (!value.empty() && !ParseNumber(value, options.maxFrames)) {
                options.errors.push_back(std::format("--frames: '{}' is not a non-negative integer", value));
            }
        } else if (arg == "--seed") {
            const std::string_view value = nextValue(arg);
            if (!value.empty() && !ParseNumber(value, options.seed)) {
                options.errors.push_back(std::format("--seed: '{}' is not a non-negative integer", value));
            }
        } else if (arg == "--view-radius") {
            const std::string_view value = nextValue(arg);
            if (!value.empty() &&
                (!ParseNumber(value, options.viewRadiusChunks) || options.viewRadiusChunks < 2 || options.viewRadiusChunks > 64)) {
                options.errors.push_back(std::format("--view-radius: '{}' must be an integer in [2, 64] (chunks)", value));
            }
        } else if (arg == "--time") {
            const std::string_view value = nextValue(arg);
            f32 hour = 0.0f;
            if (!value.empty()) {
                if (ParseNumber(value, hour) && hour >= 0.0f && hour < 24.0f) {
                    options.hour = hour;
                } else {
                    options.errors.push_back(std::format("--time: '{}' must be an hour in [0, 24), e.g. 21.5", value));
                }
            }
        } else if (arg == "--blast" || arg == "--pour") {
            const bool blast = arg == "--blast";
            std::array<f32, 4> values{};
            bool ok = true;
            for (f32& v : values) {
                const std::string_view value = nextValue(arg);
                ok = ok && !value.empty() && ParseNumber(value, v);
            }
            if (ok && values[3] > 0.0f) {
                (blast ? options.blasts : options.pours).push_back(values);
            } else {
                options.errors.push_back(std::format("{} expects X Y Z RADIUS in meters (radius > 0)", blast ? "--blast" : "--pour"));
            }
        } else if (arg == "--shoot-debris") {
            u32 count = 0;
            const std::string_view value = nextValue(arg);
            if (!value.empty() && ParseNumber(value, count) && count >= 1 && count <= 1000) {
                options.debrisShots = count;
            } else {
                options.errors.push_back("--shoot-debris expects a number of explosions (1-1000)");
            }
        } else if (arg == "--stress") {
            u32 count = 0;
            const std::string_view value = nextValue(arg);
            if (!value.empty() && ParseNumber(value, count) && count >= 1 && count <= 1000) {
                options.stressBlasts = count;
            } else {
                options.errors.push_back("--stress expects a number of explosions (1-1000)");
            }
        } else if (arg == "--stress-radius") {
            f32 radius = 0.0f;
            const std::string_view value = nextValue(arg);
            if (!value.empty() && ParseNumber(value, radius) && radius >= 0.1f && radius <= 3.0f) {
                options.stressRadius = radius;
            } else {
                options.errors.push_back("--stress-radius expects meters (0.1-3)");
            }
        } else if (arg == "--camera") {
            std::array<f32, 5> values{};
            bool ok = true;
            for (f32& v : values) {
                const std::string_view value = nextValue(arg);
                ok = ok && !value.empty() && ParseNumber(value, v);
            }
            if (ok) {
                options.camera = values;
            } else {
                options.errors.push_back("--camera expects X Y Z YAW PITCH (meters, degrees)");
            }
        } else if (arg == "--no-water") {
            options.noWater = true;
        } else if (arg == "--no-rt") {
            options.noRayTracing = true;
        } else if (arg == "--editor") {
            options.showEditor = true;
        } else if (arg == "--debug-view") {
            const std::string_view value = nextValue(arg);
            if (value == "ssao") {
                options.debugView = 1;
            } else if (value == "bloom") {
                options.debugView = 2;
            } else if (value == "notaa") {
                options.debugView = 3;
            } else {
                options.errors.push_back(std::format("--debug-view: '{}' must be ssao, bloom or notaa", value));
            }
        } else if (arg == "--save-on-exit") {
            options.saveOnExit = true;
        } else if (arg == "--world") {
            options.worldPath = std::string(nextValue(arg));
        } else if (arg == "--model") {
            options.modelPath = std::string(nextValue(arg));
        } else if (arg == "--place") {
            CommandLineOptions::PlacedModel placed;
            placed.path = std::string(nextValue(arg));
            const std::string_view x = nextValue(arg), z = nextValue(arg);
            if (!placed.path.empty() && ParseNumber(x, placed.x) && ParseNumber(z, placed.z)) {
                options.placedModels.push_back(std::move(placed));
            } else {
                options.errors.push_back("--place expects FILE X Z (meters)");
            }
        } else if (arg == "--scene") {
            options.scenePath = std::string(nextValue(arg));
        } else if (arg == "--menu") {
            options.menu = true;
        } else if (arg == "--terrain") {
            options.scenePath.clear();
        } else if (arg == "--play") {
            options.playScript = std::string(nextValue(arg));
        } else if (arg == "--view") {
            options.modelView = std::string(nextValue(arg));
        } else if (arg == "--screenshot") {
            options.screenshotPath = std::string(nextValue(arg));
        } else if (arg == "--exit-after-load") {
            options.exitAfterLoad = true;
        } else if (arg == "--workers") {
            const std::string_view value = nextValue(arg);
            if (!value.empty() && (!ParseNumber(value, options.workerThreads) || options.workerThreads > 256)) {
                options.errors.push_back(std::format("--workers: '{}' must be an integer in [0, 256]", value));
            }
        } else if (arg == "--width" || arg == "--height") {
            const std::string_view value = nextValue(arg);
            u32 parsed = 0;
            if (!value.empty()) {
                if (!ParseNumber(value, parsed) || parsed < 64 || parsed > 16384) {
                    options.errors.push_back(std::format("{}: '{}' must be an integer in [64, 16384]", arg, value));
                } else if (arg == "--width") {
                    options.width = parsed;
                } else {
                    options.height = parsed;
                }
            }
        } else {
            options.errors.push_back(std::format("unknown argument '{}'", arg));
        }
    }
    return options;
}

std::string_view CommandLineUsage() {
    return "Usage: NovaSandbox [options]\n"
           "  --warp              Use the WARP software rasterizer instead of the GPU\n"
           "  --vsync | --no-vsync  Enable (default) or disable vertical sync\n"
           "  --debug-layer       Enable D3D12 validation (default in Debug builds)\n"
           "  --no-debug-layer    Disable D3D12 validation\n"
           "  --gpu-validation    Enable GPU-based validation (slow; implies --debug-layer)\n"
           "  --width N           Initial window width in logical pixels (default 1600)\n"
           "  --height N          Initial window height in logical pixels (default 900)\n"
           "  --frames N          Exit after N frames (for smoke tests)\n"
           "  --exit-after-load   Exit once the world is generated, meshed and uploaded (benchmarks)\n"
           "  --workers N         Worker threads for the job system (0 = hardware threads - 1)\n"
           "  --seed N            World seed (default 1337; a loaded world file keeps its own seed)\n"
           "  --world FILE        World file to load if present and to save to with F5\n"
           "                      (default: saves\\world.nova next to the executable)\n"
           "  --save-on-exit      Save the world file when the program exits\n"
           "  --model FILE        Model workshop: show a modelling script (.rhai, rebuilt whenever it is\n"
           "                      saved) or a model file (.nvm; created if it does not exist)\n"
           "  --view NAME         With --model: start at this named view of the model\n"
           "  --place FILE X Z    Put a model into the game world, the middle of its base at (X, Z) meters;\n"
           "                      may be given several times. A saved world remembers its models\n"
           "  --scene FILE        Play in a scene (models, a river, a boat, a character) instead of the terrain world\n"
           "  --menu              Show the main menu first (UI\\Menu.png); the world loads behind it\n"
           "  --terrain           The generated terrain world with the demo structures (NovaSandbox without any\n"
           "                      option shows the menu and plays Scenes\\hills.scene if it lies next to it)\n"
           "  --play STEPS        The scene's character plays this by itself, then exit: \"W 2, look 90 0, LMB 0.5, E, shot\"\n"
           "  --no-water          Leave the demo water tank empty\n"
           "  --debug-view V      Show ssao, bloom, or notaa (TAA off) instead of the normal image\n"
           "  --no-rt             Do not use DXR ray tracing (shadow-map shadows)\n"
           "  --editor            Start with the editor visible (F1 toggles it)\n"
           "  --blast X Y Z R     Explode at (X, Y, Z) with radius R (meters) once the world has loaded;\n"
           "                      may be given several times\n"
           "  --pour X Y Z R      Pour water at (X, Y, Z) for 3 s, as the water tool does with radius R (meters)\n"
           "  --stress N          N explosions (4 per second) across the demo structures, then a frame profile\n"
           "  --shoot-debris N    3 s after the --blast/--stress explosions, N more aimed at the debris in view (every third: laser)\n"
           "  --camera X Y Z YAW PITCH  Start the camera there (meters; degrees)\n"
           "  --screenshot FILE   Save the last frame as a .bmp when exiting via --frames/--exit-after-load\n"
           "  --view-radius N     Streaming radius in chunks of 0.8 m (default 16, range 2-64)\n"
           "  --time H            Time of day in the game world, 0 to 24 (default 12; 0 = midnight; N changes it)\n"
           "  --help              Show this message\n";
}

} // namespace nova
