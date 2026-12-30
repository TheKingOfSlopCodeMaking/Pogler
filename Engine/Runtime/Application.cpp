#include "Runtime/Application.h"

#include <algorithm>
#include <format>
#include <future>

#include <SDL3/SDL.h>

#include "Core/Log.h"
#include "Core/Paths.h"
#include "Jobs/ParallelFor.h"
#include "Interop/ModelFile.h"
#include "Interop/RustBridge.h"
#include "Interop/TerrainGenerator.h"
#include "Interop/WorldArchive.h"
#include "Platform/Image.h"
#include "Platform/Music.h"
#include "Platform/Platform.h"
#include "Platform/VideoPlayer.h"
#include "Platform/Window.h"
#include "Renderer/Renderer.h"
#include "Physics/PhysicsWorld.h"
#include "Editor/Editor.h"
#include "Graphics/DayCycle.h"
#include "Runtime/DebrisSystem.h"
#include "Runtime/ModelStudio.h"
#include "Runtime/Multiplayer.h"
#include "Runtime/RemotePlayers.h"
#include "Runtime/PlacedModels.h"
#include "Runtime/RubbleSystem.h"
#include "Runtime/Scene.h"
#include "Runtime/WaterSystem.h"
#include "Runtime/WorldSystem.h"
#include "Voxel/DemoScene.h"
#include "Voxel/VoxelRaycast.h"
#include "Voxel/VoxelConstants.h"

using namespace DirectX;

namespace nova {
namespace {

constexpr f32 kMenuMusicVolume = 1.0f; // as recorded
constexpr f32 kMenuMusicFadeSeconds = 2.5f; // once the game starts
constexpr f64 kMaxFrameDelta = 0.25;      // clamp after breakpoints / window drags
constexpr f64 kToolReachMeters = 30.0;

constexpr const char* kToolNames[] = {"explosion", "laser", "builder", "water"};
constexpr f32 kToolMinRadius[] = {0.05f, 0.025f, 0.05f, 0.05f};
constexpr f32 kToolMaxRadius[] = {3.0f, 0.5f, 1.5f, 1.0f};

f32 Axis(const Input& input, Key positive, Key negative) {
    return (input.IsKeyDown(positive) ? 1.0f : 0.0f) - (input.IsKeyDown(negative) ? 1.0f : 0.0f);
}

} // namespace

Application::Application(ApplicationDesc desc) : m_desc(std::move(desc)) {}

Application::~Application() {
    Shutdown();
}

int Application::Run() {
    m_running = true; // the menu can be closed while the world is still being built
    if (auto initialized = Initialize(); !initialized) {
        const std::string message = initialized.error().message;
        NOVA_LOG_CRITICAL("Initialization failed: {}", message);
        // Scripted runs (--frames / --exit-after-load) must never block on a modal dialog.
        if (!Unattended()) {
            SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "NOVA Voxel Engine - startup failed", message.c_str(),
                                     m_window ? m_window->SdlHandle() : nullptr);
        }
        Shutdown();
        return 1;
    }

    m_clock.Reset();
    while (m_running) {
        LimitFrameRate();
        const Stopwatch frameClock; // the profile compares this with what the same frame did
        const f64 threadStart = ThreadCpuSeconds();
        m_input.BeginFrame();
        PumpEvents();

        const f64 dt = std::min(m_clock.Lap(), kMaxFrameDelta);
        m_timeSeconds += Paused() ? 0.0 : dt;
        Update(dt);

        if (m_minimized) {
            SDL_Delay(16); // nothing to present; avoid spinning a core
            continue;
        }

        Render();
        {
            const RenderStats& r = m_renderer->LastFrameStats();
            m_cpuProfile.Record(m_sections.renderWait, r.cpuWaitMs);
            m_cpuProfile.Record(m_sections.renderRecord, r.cpuRecordMs);
            m_cpuProfile.Record(m_sections.renderUpload, r.cpuUploadMs);
            m_cpuProfile.Record(m_sections.renderScene, r.cpuSceneMs);
            m_cpuProfile.Record(m_sections.renderDraw, r.cpuDrawMs);
            const f64 frameMs = frameClock.Elapsed() * 1000.0 + m_scriptMs;
            m_cpuProfile.Record(m_sections.tools, m_scriptMs);
            m_cpuProfile.Record(m_sections.offCpu, std::max(frameMs - (ThreadCpuSeconds() - threadStart) * 1000.0, 0.0));
            m_cpuProfile.EndFrame(frameMs);
            m_mostTriangles = std::max(m_mostTriangles, r.trianglesDrawn);
            m_mostChunksDrawn = std::max(m_mostChunksDrawn, r.chunksDrawn);
            for (u32 pass = 0; pass < r.gpuPassMs.size(); ++pass) {
                m_gpuProfile.Record(pass, r.gpuPassMs[pass]);
            }
            m_gpuProfile.EndFrame(r.gpuFrameMs);
            NOVA_PROFILE_FRAME();
        }
        if (m_frameStats.AddFrame(dt)) {
            UpdateTitle();
        }
        const Stopwatch scriptClock; // scripted explosions: part of the next frame's time
        bool exitNow = false;
        const bool worldReady = m_worldSystem->IsIdle() && m_renderer->LastFrameStats().pendingUploads == 0;
        const bool stressPending = m_stressBlastsDone < m_desc.stressBlasts;
        if (!m_desc.scriptedPours.empty() && (worldReady || m_scriptedPourStart >= 0.0)) {
            m_scriptedPourStart = m_scriptedPourStart < 0.0 ? m_timeSeconds : m_scriptedPourStart;
            if (m_timeSeconds - m_scriptedPourStart < 3.0) {
                const f64 size = static_cast<f64>(voxel::kDefaultVoxelSize);
                for (const auto& w : m_desc.scriptedPours) {
                    m_water->Pour({w[0] / size, w[1] / size, w[2] / size}, w[3] / size, dt);
                }
            }
        }
        if (stressPending && (worldReady || m_stressBlastsDone > 0) && m_timeSeconds >= m_nextStressBlast) {
            ApplyStressBlast();
        } else if (worldReady && !m_desc.scriptedBlasts.empty() && !m_scriptedBlastDone) {
            ApplyScriptedBlast(); // the world is busy re-meshing again from the next frame
        } else if (m_debrisShotsDone < m_desc.debrisShots && (m_scriptedBlastDone || m_stressBlastsDone > 0) && !stressPending &&
                   m_timeSeconds >= std::max(m_nextDebrisShot, m_scriptedBlastTime + 3.0)) {
            ApplyDebrisShot();
        } else if (m_desc.exitAfterLoad && worldReady && !stressPending && m_debrisShotsDone >= m_desc.debrisShots &&
                   ((m_debris->Stats().activePieces == 0 && !m_debris->IsAnalyzing() && m_rubble->IsSettled() && m_water->IsSettled()) ||
                    m_timeSeconds - m_scriptedBlastTime > 20.0)) {
            NOVA_LOG_INFO("--exit-after-load: world built and uploaded after {:.2f} s, {} frames; {} debris pieces "
                          "({} still moving, {} fractures); water {:.0f} litres in {} chunks, {} cells still moving",
                          m_timeSeconds, m_renderer->FramesRendered(), m_debris->Stats().pieces,
                          m_debris->Stats().activePieces, m_debris->Stats().fractures,
                          water::LitresFromUnits(m_water->Stats().totalWater),
                          m_water->Stats().waterChunks, m_water->Stats().activeCells);
            m_debris->LogMovingPieces();
            exitNow = true;
        }
        if (!m_desc.playScript.empty() && m_script.Done() && !m_renderer->ScreenshotPending()) {
            exitNow = true;
        }
        if (m_desc.maxFrames != 0 && m_renderer->FramesRendered() >= m_desc.maxFrames) {
            NOVA_LOG_INFO("Reached --frames {}, exiting", m_desc.maxFrames);
            exitNow = true;
        }
        if (exitNow) {
            if (!m_desc.screenshotPath.empty() && !m_screenshotTaken) {
                m_renderer->RequestScreenshot(m_desc.screenshotPath); // captured by the next frame
                m_screenshotTaken = true;
            } else if (!m_renderer->ScreenshotPending()) {
                m_running = false;
            }
        }
        m_scriptMs = scriptClock.Elapsed() * 1000.0;
    }

    NOVA_LOG_INFO("Rendered {} frames in {:.2f} s; recent average {:.3f} ms per frame ({:.0f} FPS)", m_renderer->FramesRendered(),
                  m_timeSeconds, m_frameStats.AverageFrameMs(), m_frameStats.AverageFps());
    m_water->LogProfile();
    m_rubble->LogProfile();
    m_debris->LogProfile();
    if (m_movingSeconds > 0.0) {
        NOVA_LOG_INFO("Physics speed while pieces moved ({:.1f} s): {:.0f} % of real time, slowest second {:.0f} %", m_movingSeconds,
                      100.0 * m_simulatedSeconds / m_movingSeconds, 100.0 * m_slowestSecond);
    }
    LogFrameProfile();
    if (const RenderStats& r = m_renderer->LastFrameStats(); r.rtBlasCount > 0) {
        constexpr f64 kMiB = 1024.0 * 1024.0;
        NOVA_LOG_INFO("Ray tracing: {} BLAS ({:.1f} MiB used, {:.0f} MiB reserved, peak {:.0f}), {} instances traced last frame, {} builds pending",
                      r.rtBlasCount, static_cast<f64>(r.rtBlasBytes) / kMiB, static_cast<f64>(r.rtBlasReserved) / kMiB,
                      static_cast<f64>(r.rtBlasReservedPeak) / kMiB,
                      r.rtInstances, r.rtPendingBuilds);
        NOVA_LOG_INFO("Ray tracing: {} BLAS compactions saved {:.1f} MiB in total", r.rtCompactions,
                      static_cast<f64>(r.rtBytesSavedByCompaction) / kMiB);
    }
    SaveSettings();
    if (m_desc.saveOnExit) {
        SaveWorld();
    } else if (m_studio && !Unattended() && m_studio->Editor().Modified()) {
        // Closed with unsaved edits: keep them in a file of their own.
        std::filesystem::path rescue = m_studio->Path();
        rescue.replace_extension(".unsaved.nvm");
        const auto saved = interop::SaveModel(rescue, m_studio->Model());
        NOVA_LOG_WARN("The model had unsaved edits: {}", saved ? "kept in " + rescue.string() : saved.error().message);
    }
    Shutdown();
    return 0;
}

Result<void> Application::Initialize() {
    NOVA_LOG_INFO("NOVA Voxel Engine {} ({} build)", NOVA_VERSION_STRING, NOVA_DEBUG ? "Debug" : "Release");
    m_sections = {.tools = m_cpuProfile.AddSection("tools + destruction"),
                  .physics = m_cpuProfile.AddSection("physics + debris"),
                  .rubble = m_cpuProfile.AddSection("rubble"),
                  .water = m_cpuProfile.AddSection("water"),
                  .world = m_cpuProfile.AddSection("world streaming"),
                  .editor = m_cpuProfile.AddSection("editor"),
                  .renderWait = m_cpuProfile.AddSection("render: wait for GPU/vsync"),
                  .renderRecord = m_cpuProfile.AddSection("render: record + submit"),
                  .renderUpload = m_cpuProfile.AddSection("  uploads"),
                  .renderScene = m_cpuProfile.AddSection("  ray tracing scene"),
                  .renderDraw = m_cpuProfile.AddSection("  passes"),
                  .offCpu = m_cpuProfile.AddSection("main thread not running (waits, other threads)")};
    for (u32 pass = 0; pass < std::tuple_size_v<decltype(RenderStats::gpuPassMs)>; ++pass) {
        m_gpuProfile.AddSection(Renderer::GpuPassName(pass));
    }
    NOVA_LOG_INFO("Voxel size: {} m ({} voxels per meter)", voxel::kDefaultVoxelSize, voxel::kVoxelsPerMeter);

    auto rust = interop::QueryRustModule();
    if (!rust) {
        return std::unexpected(rust.error());
    }
    NOVA_LOG_INFO("Rust module: {} (ABI v{})", rust->buildInfo, rust->abiVersion);

    auto platform = PlatformContext::Create();
    if (!platform) {
        return std::unexpected(platform.error());
    }
    m_platform = std::move(*platform);

    LoadSettings();
    auto window = Window::Create({.title = m_desc.title, .width = m_settings.width, .height = m_settings.height});
    if (!window) {
        return std::unexpected(window.error());
    }
    m_window = std::move(*window);
    if (m_settings.fullscreen) {
        ApplyWindow();
    }

    const Extent2D size = m_window->PixelSize();
    auto renderer = Renderer::Create({.nativeWindowHandle = m_window->NativeHandle(),
                                      .width = size.width,
                                      .height = size.height,
                                      .vsync = m_settings.vsync,
                                      .enableDebugLayer = m_desc.debugLayer,
                                      .enableGpuValidation = m_desc.gpuValidation,
                                      .useWarpAdapter = m_desc.useWarp,
                                      .shaderDirectory = ExecutableDirectory() / "shaders",
                                      .enableRayTracing = !m_desc.noRayTracing,
                                      .libraryDirectory = ExecutableDirectory()});
    if (!renderer) {
        return std::unexpected(renderer.error());
    }
    m_renderer = std::move(*renderer);
    m_renderer->SetDisplayOptions(m_settings.Display());
    if (m_desc.menu && m_desc.modelPath.empty()) {
        OpenMenu();
    }

    m_materials = voxel::MaterialRegistry::CreateDefault();
    ChunkGenerator generator;
    StreamingSettings streaming{.radiusChunks = m_desc.viewRadiusChunks};
    if (!m_desc.modelPath.empty()) {
        auto studio = ModelStudio::Open(m_desc.modelPath, m_materials);
        if (!studio) {
            return std::unexpected(studio.error());
        }
        m_studio = std::move(*studio);
        generator = m_studio->Generator();
        streaming = m_studio->Streaming();
    } else if (!m_desc.scenePath.empty()) {
        auto scene = CreateScene();
        if (!scene) {
            return std::unexpected(scene.error());
        }
        generator = std::move(*scene);
        std::vector<voxel::ChunkCoord> stored;
        m_chunkStore->ForEach([&](voxel::ChunkCoord c, const voxel::Chunk&) { stored.push_back(c); });
        for (const WorldObjects::Object& o : m_objects->All()) {
            stored.insert(stored.end(), o.shape->Chunks().begin(), o.shape->Chunks().end());
        }
        streaming = m_scene->Streaming(*m_placedModels, stored);
    } else {
        auto game = CreateGameWorld();
        if (!game) {
            return std::unexpected(game.error());
        }
        generator = std::move(*game);
        if (!m_placedModels->Empty()) {
            streaming.maxChunkY = std::max(streaming.maxChunkY, voxel::ChunkOf({0, m_placedModels->TopVoxel(), 0}).y + 2);
        }
    }
    m_renderer->SetMaterials(m_materials);
    NOVA_LOG_INFO("Materials: {} registered", m_materials.Count());

    m_jobs = std::make_unique<jobs::JobSystem>(m_desc.workerThreads);
    m_world.SetParallel([this](u32 count, const std::function<void(u32)>& fn) { jobs::ParallelFor(*m_jobs, count, fn); });
    m_worldSystem = std::make_unique<WorldSystem>(m_world, *m_renderer, *m_jobs);
    m_worldSystem->SetMaterials(m_materials);
    m_worldSystem->Start(std::move(generator), streaming, m_chunkStore.get());
    m_destruction = std::make_unique<destruction::DestructionSystem>(m_world, m_materials);
    m_destruction->DeferCopies(); // the rubble makes them, in the background

    auto physicsWorld = physics::PhysicsWorld::Create({.maxBodies = 16384, .threadCount = 5});
    if (!physicsWorld) {
        return std::unexpected(physicsWorld.error());
    }
    m_physics = std::move(*physicsWorld);
    std::array<std::unique_ptr<interop::StructureAnalyzer>, 2> structureAnalyzers;
    for (auto& analyzer : structureAnalyzers) {
        auto created = interop::StructureAnalyzer::Create();
        if (!created) {
            return std::unexpected(created.error());
        }
        analyzer = std::move(*created);
    }
    m_debris = std::make_unique<DebrisSystem>(m_world, *m_physics, *m_renderer, m_materials, *m_worldSystem, *m_jobs,
                                              std::move(structureAnalyzers));
    m_water = std::make_unique<WaterSystem>(m_world, *m_worldSystem, *m_renderer, *m_jobs);
    m_debris->SetWater(&m_water->View());
    m_rubble = std::make_unique<RubbleSystem>(m_world, *m_worldSystem, *m_renderer, *m_debris, *m_jobs);
    if (auto started = StartObjects(); !started) {
        return std::unexpected(started.error());
    }
    SetUpMultiplayer();
    SetUpChat();
    if (m_scene) {
        const water::RiverBox river = m_scene->RiverVoxels();
        m_water->SetRiver(river);
        m_rubble->SetPool({river.minX, river.minZ, river.maxX, river.maxZ, static_cast<f32>(river.level)});
    }
    if (!m_desc.noWater && m_structures) {
        const auto tank = m_structures->WaterTankInterior();
        m_water->SetInitialFill({tank.min, tank.max});
    }

    if (m_studio) {
        const auto& s = m_studio->Model().size;
        const f32 w = static_cast<f32>(s[0]), h = static_cast<f32>(s[1]), d = static_cast<f32>(s[2]);
        const voxel::ModelView* view = m_studio->FindView(m_desc.modelView);
        ShowModelView(view ? *view : voxel::ModelView{"", {w * 0.5f, h * 0.6f, -d}, {w * 0.5f, h * 0.4f, d * 0.5f}});
    } else if (m_scene) {
        const auto c = m_scene->camera.value_or(std::array<f32, 5>{0, 3, -10, 0, 0});
        m_camera.SetPosition({c[0], c[1], c[2]});
        m_camera.SetYawPitch(XMConvertToRadians(c[3]), XMConvertToRadians(c[4]));
    } else {
        // Start south of the house, at eye height above the terrain, looking at it.
        const i32 spawnX = static_cast<i32>(1.0f * voxel::kVoxelsPerMeter);
        const i32 spawnZ = static_cast<i32>(-6.5f * voxel::kVoxelsPerMeter);
        const f32 groundMeters = static_cast<f32>(m_terrain->SurfaceHeight(spawnX, spawnZ)) * voxel::kDefaultVoxelSize;
        m_camera.SetPosition({1.0f, groundMeters + 1.7f, -6.5f});
        m_camera.SetYawPitch(XMConvertToRadians(10.0f), XMConvertToRadians(-12.0f));
    }
    if (m_desc.cameraOverride) {
        const auto& c = *m_desc.cameraOverride;
        m_camera.SetPosition({c[0], c[1], c[2]});
        m_camera.SetYawPitch(XMConvertToRadians(c[3]), XMConvertToRadians(c[4]));
    }
    if (!size.IsEmpty()) {
        m_camera.SetAspectRatio(static_cast<f32>(size.width) / static_cast<f32>(size.height));
    }

    // Editor (Dear ImGui). Settings start from the renderer's defaults.
    m_editorSettings = std::make_unique<EditorSettings>();
    {
        const FrameView defaults;
        EditorSettings& s = *m_editorSettings;
        s.exposure = defaults.exposure;
        s.sunIntensity = defaults.sunIntensity;
        s.fogDensity = defaults.fogDensity;
        s.horizonColor = {defaults.skyColor.x, defaults.skyColor.y, defaults.skyColor.z};
        s.zenithColor = {defaults.zenithColor.x, defaults.zenithColor.y, defaults.zenithColor.z};
        s.ssaoRadius = defaults.ssaoRadius;
        s.ssaoStrength = defaults.ssaoStrength;
        s.bloomThreshold = defaults.bloomThreshold;
        s.bloomIntensity = defaults.bloomIntensity;
        s.debugView = m_desc.debugView;
        const XMVECTOR toSun = XMVector3Normalize(XMVectorNegate(XMLoadFloat3(&defaults.sunDirection)));
        s.sunElevationDegrees = XMConvertToDegrees(std::asin(XMVectorGetY(toSun)));
        s.sunAzimuthDegrees = XMConvertToDegrees(std::atan2(XMVectorGetX(toSun), XMVectorGetZ(toSun)));
        ApplyModelEnvironment();
        s.hour = WrapHour(m_desc.hour);
        if (m_scene) {
            s.hour = WrapHour(m_desc.hour == ApplicationDesc{}.hour ? m_scene->hour : m_desc.hour); // --time wins
            s.clouds = m_scene->clouds;
            s.fogDensity = m_scene->fog;
        }
        UpdateDayTime(0.0);
    }
    auto editor = Editor::Create(*m_window, *m_renderer, ExecutableDirectory() / "imgui.ini");
    if (!editor) {
        return std::unexpected(editor.error());
    }
    m_editor = std::move(*editor);
    m_editor->SetVisible(m_desc.showEditor || (m_studio && !Unattended()));
    ApplySettings();

    NOVA_LOG_INFO("Controls: hold RMB to look | WASD move | Q/E down/up | Shift boost | wheel speed | V vsync | "
                  "T chat (-help: commands, -editor: build) | F2 ray-traced / shadow-map shadows | N day / night | F1 editor | F5 save world | F11 full screen | Esc menu");
    NOVA_LOG_INFO("Tools (aim with the crosshair): LMB use | 1 explosion | 2 laser (hold) | 3 builder | 4 water "
                  "(hold) | R/F radius");
    return {};
}

void Application::UpdateDayTime(f64 deltaSeconds) {
    if (m_studio) {
        return; // a model brings its own light
    }
    constexpr f32 kHoursPerSecond = 2.5f; // while the time runs from day to night or back
    EditorSettings& s = *m_editorSettings;
    if (s.hour != m_lightHour && m_lightHour >= 0.0f) {
        m_targetHour.reset(); // the slider was moved
    }
    if (m_targetHour) {
        s.hour = AdvanceHour(s.hour, *m_targetHour, static_cast<f32>(deltaSeconds) * kHoursPerSecond);
        if (s.hour == *m_targetHour) {
            m_targetHour.reset();
            NOVA_LOG_INFO("Time of day: {:.0f}:00", s.hour);
        }
    } else if (s.dayMinutes > 0.0f) {
        s.hour = WrapHour(s.hour + static_cast<f32>(deltaSeconds) * 24.0f / (s.dayMinutes * 60.0f));
    }
    if (s.hour == m_lightHour) {
        return; // keeps what was set by hand in the editor
    }
    m_lightHour = s.hour;
    const DayLight light = DayLightAt(s.hour);
    s.sunElevationDegrees = light.elevationDegrees;
    s.sunAzimuthDegrees = light.azimuthDegrees;
    s.sunIntensity = light.intensity;
    s.sunColor = light.color;
    s.horizonColor = light.horizon;
    s.zenithColor = light.zenith;
    s.cloudDark = light.cloudDark;
    s.cloudGlow = light.cloudGlow;
    s.stars = light.stars;
    s.exposure = light.exposure;
    s.bloomIntensity = light.bloom;
}

void Application::ShowModelView(const voxel::ModelView& view) {
    const auto meters = [](f32 v) { return v * voxel::kDefaultVoxelSize; };
    const f32 dx = view.target[0] - view.position[0], dy = view.target[1] - view.position[1], dz = view.target[2] - view.position[2];
    m_camera.SetPosition({meters(view.position[0]), meters(view.position[1]), meters(view.position[2])});
    m_camera.SetYawPitch(std::atan2(dx, dz), std::atan2(dy, std::hypot(dx, dz)));
}

void Application::MaterialsChanged() {
    m_renderer->SetMaterials(m_materials);
    m_worldSystem->SetMaterials(m_materials);
    m_destruction->RefreshMaterials(m_materials);
    m_debris->RefreshMaterials();
}

void Application::ApplyModelEnvironment() {
    if (!m_studio) {
        return;
    }
    const voxel::ModelEnvironment& e = m_studio->Model().environment;
    EditorSettings& s = *m_editorSettings;
    const auto sky = [&](const std::array<u8, 3>& srgb) {
        const voxel::LinearColor c = voxel::ToLinear(srgb);
        return std::array<f32, 3>{c.r * e.skyIntensity, c.g * e.skyIntensity, c.b * e.skyIntensity};
    };
    s.sunElevationDegrees = e.sunElevationDegrees;
    s.sunAzimuthDegrees = e.sunAzimuthDegrees;
    s.sunIntensity = e.sunIntensity;
    s.horizonColor = sky(e.horizon);
    s.zenithColor = sky(e.zenith);
    s.fogDensity = e.fog;
    s.exposure = e.exposure;
    s.bloomIntensity = e.bloom;
}

Result<void> Application::LoadChunkStore() {
    m_seed = m_desc.worldSeed;
    auto chunkStore = std::make_shared<voxel::ChunkStore>();
    if (std::filesystem::exists(m_worldPath)) {
        Stopwatch loadClock;
        auto loaded = interop::LoadWorld(m_worldPath);
        if (!loaded) {
            return std::unexpected(loaded.error());
        }
        if (loaded->seed != m_seed) {
            NOVA_LOG_INFO("World file seed {} replaces --seed {}", loaded->seed, m_seed);
        }
        m_seed = loaded->seed;
        for (const auto& [coord, chunk] : loaded->chunks) {
            chunkStore->Put(coord, *chunk);
        }
        NOVA_LOG_INFO("Loaded {} saved chunks from {} in {:.0f} ms", chunkStore->Size(), m_worldPath.string(),
                      loadClock.Elapsed() * 1000.0);
    } else {
        NOVA_LOG_INFO("No world file at {}; press F5 to save one", m_worldPath.string());
    }
    m_chunkStore = chunkStore;
    return {};
}

Result<ChunkGenerator> Application::CreateScene() {
    auto scene = Scene::Load(m_desc.scenePath);
    if (!scene) {
        return std::unexpected(scene.error());
    }
    m_scene = std::make_shared<const Scene>(std::move(*scene));
    auto script = PlayScript::Parse(m_desc.playScript);
    if (!script) {
        return std::unexpected(script.error());
    }
    m_script = std::move(*script);
    if (!m_desc.playScript.empty() && !m_scene->hero) {
        return MakeError("--play needs a scene with a hero");
    }
    m_worldPath = m_desc.worldPath.empty() ? ExecutableDirectory() / "saves" / (m_desc.scenePath.stem().string() + ".nova")
                                           : m_desc.worldPath;
    if (auto loaded = LoadChunkStore(); !loaded) {
        return std::unexpected(loaded.error());
    }
    Stopwatch clock;
    if (InMenu()) {
        // Building the models takes seconds: the menu stays alive meanwhile.
        auto built = std::async(std::launch::async, [this] { return BuildSceneModels(); });
        Stopwatch frameClock;
        while (built.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
            m_input.BeginFrame();
            PumpEvents();
            if (!m_running || m_minimized) {
                SDL_Delay(16);
                continue;
            }
            UpdateMenu(std::min(frameClock.Lap(), kMaxFrameDelta));
            RenderMenu();
        }
        if (auto result = built.get(); !result) {
            return std::unexpected(result.error());
        }
    } else if (auto built = BuildSceneModels(); !built) {
        return std::unexpected(built.error());
    }
    // These two hand meshes to the renderer.
    if (m_scene->hero) {
        constexpr RenderObjectId kHeroObjects = RenderObjectId{1} << 40; // far from the ids of the debris
        auto rig = HeroRig::Create(m_scene->hero->path, m_materials, *m_renderer, kHeroObjects);
        if (!rig) {
            return std::unexpected(rig.error());
        }
        m_heroRig = std::move(*rig);
    }
    if (m_scene->launcher) {
        constexpr RenderObjectId kLauncherObjects = RenderObjectId{1} << 41;
        auto launcher = RocketLauncher::Create(m_scene->launcher->path, m_materials, *m_renderer, kLauncherObjects);
        if (!launcher) {
            return std::unexpected(launcher.error());
        }
        m_launcher = std::move(*launcher);
    }
    NOVA_LOG_INFO("Scene {}: {} models and {} objects built in {:.1f} s", m_desc.scenePath.string(), m_placedModels->Count(),
                  m_objects->All().size(), clock.Elapsed());
    return ChunkGenerator([scene = m_scene, models = m_placedModels, store = m_chunkStore, objects = m_objects->StandingStamper()](
                              voxel::ChunkCoord coord) -> std::unique_ptr<voxel::Chunk> {
        if (auto stored = store->Copy(coord)) {
            return stored->IsEmpty() ? nullptr : std::move(stored);
        }
        thread_local std::vector<voxel::MaterialId> buffer;
        const bool stone = scene->hills && scene->hills->IsStone(coord); // most of a large landscape
        buffer.assign(static_cast<size_t>(voxel::kChunkVolume), stone ? voxel::materials::Stone : voxel::kAirMaterial);
        const u32 ground = stone ? static_cast<u32>(voxel::kChunkVolume) : scene->FillGround(coord, buffer);
        const bool hasModels = models->Stamp(coord, buffer);
        const bool hasObjects = objects(coord, buffer);
        if (stone && !hasModels && !hasObjects) {
            return std::make_unique<voxel::Chunk>(voxel::Voxel{voxel::materials::Stone});
        }
        if (ground == 0 && !hasModels && !hasObjects) {
            return nullptr;
        }
        auto chunk = std::make_unique<voxel::Chunk>(voxel::Chunk::FromMaterials(buffer));
        return chunk->IsEmpty() ? nullptr : std::move(chunk);
    });
}

Result<void> Application::BuildSceneModels() {
    // The materials first, in the order the saved chunks know them.
    m_placedModels = std::make_shared<PlacedModels>();
    if (auto loaded = m_placedModels->Load(m_worldPath.string() + ".models", m_materials, true); !loaded) {
        return std::unexpected(loaded.error());
    }
    const auto voxels = [](f32 meters) { return static_cast<i32>(std::lround(meters / voxel::kDefaultVoxelSize)); };
    for (const Scene::Model& m : m_scene->models) {
        if (const auto added = m_placedModels->AddAt(m.path, {voxels(m.x), voxels(m.y), voxels(m.z)}, m_materials); !added) {
            return std::unexpected(added.error());
        }
    }
    CreateObjects(m_desc.scenePath.parent_path() / ".." / "Models",
                  [scene = m_scene, models = m_placedModels](voxel::ChunkCoord coord, std::vector<voxel::MaterialId>& buffer) {
                      (void)scene->FillGround(coord, buffer);
                      models->Stamp(coord, buffer);
                  },
                  [scene = m_scene](f64 x, f64 z) { return scene->GroundAt(x, z); }, m_scene->BottomVoxel());
    for (size_t i = 0; i < m_scene->objects.size(); ++i) {
        if (const auto added = m_objects->AddStanding(i + 1, m_scene->objects[i]); !added) {
            return std::unexpected(added.error());
        }
    }
    if (m_scene->boat) {
        const auto model = interop::LoadModel(m_scene->boat->path);
        if (!model) {
            return std::unexpected(model.error());
        }
        const auto ids = voxel::RegisterModelPalette(m_materials, *model);
        if (!ids) {
            return std::unexpected(ids.error());
        }
        m_boatGrid = voxel::CutFromModel(*model, *ids, {0, 0, 0},
                                         {static_cast<i32>(model->size[0]), static_cast<i32>(model->size[1]), static_cast<i32>(model->size[2])});
    }
    if (m_scene->car) {
        const auto model = interop::LoadModel(m_scene->car->path);
        if (!model) {
            return std::unexpected(model.error());
        }
        const auto ids = voxel::RegisterModelPalette(m_materials, *model);
        if (!ids) {
            return std::unexpected(ids.error());
        }
        m_carKit = MakeCarKit(voxel::CutFromModel(*model, *ids, {0, 0, 0},
                                                  {static_cast<i32>(model->size[0]), static_cast<i32>(model->size[1]), static_cast<i32>(model->size[2])}),
                              m_materials);
    }
    return {};
}

Result<ChunkGenerator> Application::CreateGameWorld() {
    // World file: load saved chunks if it exists. Its seed wins over --seed, so unsaved parts of
    // the world regenerate exactly as they were.
    m_worldPath = m_desc.worldPath.empty() ? ExecutableDirectory() / "saves" / "world.nova" : m_desc.worldPath;
    if (auto loaded = LoadChunkStore(); !loaded) {
        return std::unexpected(loaded.error());
    }


    auto terrain = interop::TerrainGenerator::Create(m_seed, {.stone = voxel::materials::Stone,
                                                                         .dirt = voxel::materials::Dirt,
                                                                         .grass = voxel::materials::Grass,
                                                                         .sand = voxel::materials::Sand,
                                                                         .snow = voxel::materials::Snow});
    if (!terrain) {
        return std::unexpected(terrain.error());
    }
    m_terrain = std::move(*terrain);
    m_structures = std::make_shared<voxel::DemoStructures>(
        [terrain = m_terrain](i32 x, i32 z) { return terrain->SurfaceHeight(x, z); });
    NOVA_LOG_INFO("World seed {} (Rust terrain), demo structures at the origin (house floor at y = {:.3f} m, tower "
                  "base at y = {:.3f} m)",
                  m_seed, static_cast<f32>(m_structures->HouseFloorY()) * voxel::kDefaultVoxelSize,
                  static_cast<f32>(m_structures->TowerBaseY()) * voxel::kDefaultVoxelSize);

    m_placedModels = std::make_shared<PlacedModels>();
    if (auto loaded = m_placedModels->Load(m_worldPath.string() + ".models", m_materials); !loaded) {
        return std::unexpected(loaded.error());
    }
    for (const ApplicationDesc::PlacedModel& p : m_desc.placedModels) {
        const auto voxels = [](f32 meters) { return static_cast<i32>(std::floor(meters / voxel::kDefaultVoxelSize)); };
        const auto added = m_placedModels->Add(p.path, voxels(p.x), voxels(p.z),
                                               [&](i32 x, i32 z) { return m_terrain->SurfaceHeight(x, z); }, m_materials);
        if (!added) {
            return std::unexpected(added.error());
        }
    }

    CreateObjects(ExecutableDirectory() / "Models",
                  [terrain = m_terrain, structures = m_structures, models = m_placedModels](voxel::ChunkCoord coord, std::vector<voxel::MaterialId>& buffer) {
                      if (!terrain->GenerateChunk(coord, buffer)) {
                          return;
                      }
                      structures->Stamp(coord, buffer);
                      models->Stamp(coord, buffer);
                  },
                  [terrain = m_terrain](f64 x, f64 z) { return terrain->SurfaceHeight(static_cast<i32>(std::floor(x)), static_cast<i32>(std::floor(z))); },
                  -64);

    // Runs on worker threads: Rust terrain, then the structures stamped on top, then palette
    // compression. The captured objects are immutable (the store locks), so this is thread-safe.
    ChunkGenerator generator = [terrain = m_terrain, structures = m_structures, models = m_placedModels, store = m_chunkStore](
                                   voxel::ChunkCoord coord) -> std::unique_ptr<voxel::Chunk> {
        if (auto stored = store->Copy(coord)) {
            // Saved or edited content wins over the generator (an all-air entry stays empty).
            return stored->IsEmpty() ? nullptr : std::move(stored);
        }
        thread_local std::vector<voxel::MaterialId> buffer(static_cast<size_t>(voxel::kChunkVolume));
        const auto solid = terrain->GenerateChunk(coord, buffer);
        if (!solid) {
            NOVA_LOG_ERROR("{}", solid.error().message);
            return nullptr;
        }
        const bool hasStructures = structures->Intersects(coord);
        if (hasStructures) {
            structures->Stamp(coord, buffer);
        }
        const bool hasModels = models->Stamp(coord, buffer);
        if (*solid == 0 && !hasStructures && !hasModels) {
            return nullptr; // sky
        }
        auto chunk = std::make_unique<voxel::Chunk>(voxel::Chunk::FromMaterials(buffer));
        return chunk->IsEmpty() ? nullptr : std::move(chunk);
    };

    return generator;
}

void Application::Shutdown() {
    if (!m_platform) {
        return; // already done (the destructor calls this too)
    }
    // Named before each step: the log is flushed every second, so a hang shows where it happened.
    const auto step = [](const char* name) { NOVA_LOG_INFO("Shutdown: {}", name); };
    if (m_window && m_window->RelativeMouseMode()) {
        m_window->SetRelativeMouseMode(false);
    }
    m_music.reset();
    m_menuVideo.reset();
    EndMultiplayer();
    m_worldEditor.reset();
    m_objects.reset(); // waits for its jobs
    m_library.reset();
    m_editor.reset(); // before the renderer it draws with
    m_player.reset();
    m_heroRig.reset();
    m_launcher.reset();
    step("debris");
    m_rubble.reset();
    m_debris.reset(); // removes its bodies and render objects (and stops reading the water)
    step("water");
    m_water.reset();
    step("physics");
    m_physics.reset();
    m_destruction.reset();
    step("world");
    m_worldSystem.reset(); // waits for its in-flight jobs
    m_studio.reset();
    step("jobs");
    m_jobs.reset();
    m_structures.reset();
    m_terrain.reset();
    m_chunkStore.reset();
    step("renderer");
    m_renderer.reset(); // waits for the GPU
    step("window");
    m_window.reset();
    m_platform.reset();
    step("done");
}

void Application::PumpEvents() {
    SDL_Event event;
    while (SDL_PollEvent(&event)) {
        m_input.ProcessEvent(event);
        if (m_editor) {
            m_editor->ProcessEvent(event);
        }

        switch (event.type) {
        case SDL_EVENT_QUIT:
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
            m_running = false;
            break;
        case SDL_EVENT_WINDOW_MINIMIZED:
            m_minimized = true;
            NOVA_LOG_INFO("Window minimized: nothing is drawn");
            break;
        case SDL_EVENT_WINDOW_RESTORED:
        case SDL_EVENT_WINDOW_MAXIMIZED:
            m_minimized = false;
            NOVA_LOG_INFO("Window restored");
            break;
        case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED: {
            const auto width = static_cast<u32>(std::max(event.window.data1, 0));
            const auto height = static_cast<u32>(std::max(event.window.data2, 0));
            if (width > 0 && height > 0) {
                m_renderer->Resize(width, height);
                m_camera.SetAspectRatio(static_cast<f32>(width) / static_cast<f32>(height));
            }
            break;
        }
        case SDL_EVENT_WINDOW_HDR_STATE_CHANGED: // switched in Windows, or another screen
        case SDL_EVENT_WINDOW_DISPLAY_CHANGED:
            if (m_renderer) {
                m_renderer->RefreshDisplaySupport();
                if (m_pauseMenu.IsOpen()) {
                    m_pauseMenu.Refresh(m_settings, MenuChoices());
                }
            }
            break;
        default:
            break;
        }
    }
}

void Application::StartActors() {
    m_actorsStarted = true;
    if (m_boatGrid) {
        const Scene::Actor& a = *m_scene->boat;
        // Models/motorboat.rhai: the hull starts behind the engine, its lowest edge is 34 voxels high.
        water::BoatHull hull = water::MakeBoatHull(*m_boatGrid, 22, 34);
        const f32 heading = XMConvertToRadians(a.heading);
        const f32 x = static_cast<f32>(m_boatGrid->size[0]) * 0.5f * voxel::kDefaultVoxelSize;
        const f32 z = static_cast<f32>(m_boatGrid->size[2]) * 0.5f * voxel::kDefaultVoxelSize;
        const XMFLOAT3 corner{a.x - (std::cos(heading) * x + std::sin(heading) * z), m_scene->river->level - 0.2f,
                              a.z - (std::cos(heading) * z - std::sin(heading) * x)};
        if (!m_debris->SpawnBoat(std::move(*m_boatGrid), corner, heading, std::move(hull))) {
            NOVA_LOG_WARN("The boat could not be put into the water");
        }
        m_boatGrid.reset();
    }
    if (m_heroRig) {
        const Scene::Actor& a = *m_scene->hero;
        m_player = std::make_unique<Player>(m_world, m_water->View(), *m_debris, *m_destruction, std::move(m_heroRig));
        m_player->Place(a.x, a.z, XMConvertToRadians(a.heading));
        if (m_launcher) {
            const Scene::Actor& l = *m_scene->launcher;
            m_player->GiveLauncher(std::move(m_launcher), l.x, l.z, XMConvertToRadians(l.heading));
        }
        if (m_carKit) {
            const Scene::Actor& c = *m_scene->car;
            m_player->GiveCar(m_carKit, c.x, c.z, XMConvertToRadians(c.heading));
        }
        m_followHero = !m_desc.cameraOverride;
        NOVA_LOG_INFO("Character: WASD run | Shift sprint | mouse look | Space jump, climb | LMB hammer | E boat, car | R new car | wheel zoom | "
                      "Tab free camera with the tools");
    }
}

PlayerInput Application::ReadPlayerInput() const {
    PlayerInput in;
    if (!m_editor->WantsKeyboard()) {
        in.forward = Axis(m_input, Key::W, Key::S);
        in.right = Axis(m_input, Key::D, Key::A);
        in.sprint = m_input.IsKeyDown(Key::LeftShift) || m_input.IsKeyDown(Key::RightShift);
        in.jump = m_input.IsKeyDown(Key::Space);
        in.use = m_input.WasKeyPressed(Key::E);
        in.newCar = m_input.WasKeyPressed(Key::R);
        in.weapon = m_input.WasKeyPressed(Key::Num1) ? u8{1} : m_input.WasKeyPressed(Key::Num2) ? u8{2} : u8{0};
    }
    if (m_window->RelativeMouseMode()) {
        in.yaw = m_input.MouseDeltaX() * MouseTurn();
        in.pitch = m_input.MouseDeltaY() * MouseTurn() * (m_settings.invertMouse ? 1.0f : -1.0f);
    }
    if (!m_editor->WantsMouse() || m_window->RelativeMouseMode()) {
        in.strike = m_input.IsMouseDown(MouseButton::Left);
        in.zoom = m_input.WheelDelta();
    }
    return in;
}

void Application::OpenMenu() {
    const std::filesystem::path folder = ExecutableDirectory() / "UI";
    const auto show = [&](const char* name, u32& picture, f32& aspect) -> Result<void> {
        const auto image = LoadPng(folder / name);
        if (!image) {
            return std::unexpected(image.error());
        }
        const auto shown = m_renderer->CreateImage(image->width, image->height, image->rgba);
        if (!shown) {
            return std::unexpected(shown.error());
        }
        picture = *shown;
        aspect = image->Aspect();
        return {};
    };
    if (const auto button = show("Play_button.png", m_playPicture, m_playAspect); !button) {
        NOVA_LOG_WARN("No main menu: {}", button.error().message);
        return;
    }
    // The background: the video, or the picture if it cannot be played.
    auto video = VideoPlayer::Start(folder / "video_backround.mp4");
    auto target = video ? m_renderer->CreateVideo((*video)->Format().width, (*video)->Format().height, (*video)->Format().bt709,
                                                  (*video)->Format().fullRange)
                        : Result<u32>(std::unexpected(video.error()));
    if (target) {
        m_menuPicture = *target;
        m_menuAspect = (*video)->Format().Aspect();
        m_menuVideo = std::move(*video);
        NOVA_LOG_INFO("Main menu: video of {} x {} pixels", m_menuVideo->Format().width, m_menuVideo->Format().height);
    } else {
        NOVA_LOG_WARN("Main menu without its video: {}", target.error().message);
        if (const auto picture = show("Menu.png", m_menuPicture, m_menuAspect); !picture) {
            NOVA_LOG_WARN("No main menu: {}", picture.error().message);
            return;
        }
    }
    m_menu = std::make_unique<MainMenu>();
    m_menuClock.Reset();
    NOVA_LOG_INFO("Main menu: PLAY or Enter starts, Esc quits");
    RenderMenu(); // at once: loading goes on behind it

    // Scripted runs are silent, unless the sound goes to a file (SDL_AUDIO_DRIVER=disk).
    const char* driver = SDL_getenv("SDL_AUDIO_DRIVER");
    const bool audible = !Unattended() || (driver != nullptr && std::string_view(driver) == "disk");
    m_music = Music::Start(folder / "backround_song.mp3", audible ? kMenuMusicVolume * static_cast<f32>(m_settings.musicVolume) / 100.0f : 0.0f);
}

MenuLayout Application::CurrentMenuLayout() const {
    const Extent2D size = m_window->PixelSize();
    return LayOutMenu(static_cast<f32>(std::max(size.width, 1u)), static_cast<f32>(std::max(size.height, 1u)), m_menuAspect, m_playAspect);
}

void Application::UpdateMenu(f64 deltaSeconds) {
    const MenuLayout layout = CurrentMenuLayout();
    m_menuSeconds += deltaSeconds;
    MainMenu::Pointer pointer;
    bool enter = false;
    if (!Unattended()) {
        if (m_input.WasKeyPressed(Key::Escape)) {
            m_running = false;
        }
        int width = 0, height = 0;
        SDL_GetWindowSize(m_window->SdlHandle(), &width, &height); // the pointer is not in pixels on scaled displays
        const Extent2D pixels = m_window->PixelSize();
        if (width > 0 && height > 0) {
            pointer.x = m_input.MouseX() * static_cast<f32>(pixels.width) / static_cast<f32>(width);
            pointer.y = m_input.MouseY() * static_cast<f32>(pixels.height) / static_cast<f32>(height);
        }
        pointer.pressed = m_input.WasMousePressed(MouseButton::Left);
        pointer.released = m_input.WasMouseReleased(MouseButton::Left);
        enter = m_input.WasKeyPressed(Key::Enter);
    } else if (!m_desc.playScript.empty()) {
        // A scripted run clicks PLAY like a player: onto the button, down, up.
        const auto passed = [&](f64 moment) { return m_menuSeconds >= moment && m_menuSeconds - deltaSeconds < moment; };
        if (m_menuSeconds >= 0.3) {
            pointer.x = layout.play.x + layout.play.width * 0.5f;
            pointer.y = layout.play.y + layout.play.height * 0.5f;
        }
        if (passed(0.8) && !m_desc.screenshotPath.empty()) {
            std::filesystem::path file = m_desc.screenshotPath;
            file.replace_filename(file.stem().string() + "-menu.bmp");
            m_renderer->RequestScreenshot(file);
        }
        pointer.pressed = passed(1.0);
        pointer.released = passed(1.1);
    }
    const bool before = m_menu->PlayChosen();
    m_menu->Update(layout, pointer, enter, deltaSeconds);
    if (m_menu->PlayChosen() && !before) {
        NOVA_LOG_INFO("Main menu: PLAY after {:.1f} s", m_menuSeconds);
    }
}

void Application::CloseMenuWhenReady() {
    constexpr f64 kLongestWait = 6.0; // then the rest loads around the player, as without a menu
    const bool loaded = m_worldSystem->IsIdle() && m_renderer->LastFrameStats().pendingUploads == 0;
    const bool standing = !m_scene || m_actorsStarted;
    if (m_menu->PlayChosen() && standing && (loaded || m_menu->SecondsSincePlay() > kLongestWait)) {
        NOVA_LOG_INFO("Into the game, {:.2f} s after PLAY", m_menu->SecondsSincePlay());
        m_menu.reset();
        if (m_menuVideo) {
            const VideoPlayer::Counts c = m_menuVideo->Statistics();
            NOVA_LOG_INFO("Menu video: {} pictures shown, {} skipped, played again {} time(s); longest gap between two frames {:.0f} ms", c.shown,
                          c.skipped, c.repeats, m_menuLongestGap * 1000.0);
            m_menuVideo->Stop(); // it is taken apart at the end of the program: nothing to wait for now
        }
        if (m_music) {
            m_music->FadeOut(kMenuMusicFadeSeconds);
        }
    }
}

void Application::RenderMenu() {
    const f64 now = m_menuClock.Elapsed();
    m_menuLongestGap = std::max(m_menuLongestGap, now - m_menuFrameAt);
    m_menuVideoSeconds += std::min(now - m_menuFrameAt, 0.1); // waits with a minimized window or a busy moment
    m_menuFrameAt = now;
    if (m_menuVideo) {
        if (auto frame = m_menuVideo->Take(m_menuVideoSeconds)) {
            m_renderer->SetVideoFrame(m_menuPicture, std::move(frame->nv12));
        }
    }
    const MenuLayout layout = CurrentMenuLayout();
    const auto show = [](u32 picture, const MenuRect& r, f32 brightness) {
        return ScreenImage{.image = picture, .x = r.x, .y = r.y, .width = r.width, .height = r.height, .brightness = brightness};
    };
    FrameView view;
    view.images = {show(m_menuPicture, layout.background, 1.0f), show(m_playPicture, m_menu->PlayRect(layout), m_menu->PlayBrightness())};
    m_renderer->RenderFrame(view);
}

void Application::Update(f64 deltaSeconds) {
    if (!Unattended() && (m_input.WasKeyPressed(Key::F11) || (AltHeld() && m_input.WasKeyPressed(Key::Enter)))) {
        ToggleFullscreen();
    }
    if (InMenu()) {
        // The world goes on loading and settling behind the menu; nobody plays yet.
        UpdateMenu(deltaSeconds);
        m_playerInput = {};
        UpdateSystems(deltaSeconds);
        CloseMenuWhenReady();
        return;
    }
    if (m_pauseMenu.IsOpen()) {
        UpdatePauseMenu(deltaSeconds);
        return;
    }

    // Scripted runs (--frames / --exit-after-load) must be reproducible: stray keyboard or mouse
    // input (e.g. typing in another window while the test window has focus) is ignored.
    if (Unattended()) {
        UpdateSystems(deltaSeconds);
        return;
    }
    const bool typing = m_chat.IsOpen() || m_editor->WantsText();
    if (m_input.WasKeyPressed(Key::Escape)) {
        if (m_chat.IsOpen()) {
            m_chat.Close();
        } else if (typing) {
            // leaves the field
        } else if (Building()) {
            if (!m_worldEditor->Cancel()) {
                ToggleWorldEditor();
            }
        } else if (m_studio) {
            m_modelTools.Cancel(m_studio->Editor()); // a stray Esc must not close the workshop
        } else {
            OpenPauseMenu();
            UpdatePauseMenu(deltaSeconds);
            return;
        }
    }
    if (m_input.WasKeyPressed(Key::F1)) {
        m_editor->SetVisible(!m_editor->Visible());
    }
    ApplyEditorSettings();
    if (m_input.WasKeyPressed(Key::F5)) {
        SaveWorld();
    }
    if (m_input.WasKeyPressed(Key::T) && !typing) {
        OpenChat();
    }
    if (m_input.WasKeyPressed(Key::V) && !typing && !m_input.IsKeyDown(Key::LeftCtrl)) {
        m_renderer->SetVSync(!m_renderer->VSync());
        NOVA_LOG_INFO("VSync {}", m_renderer->VSync() ? "on" : "off");
    }
    if (m_input.WasKeyPressed(Key::F2) && m_renderer->RayTracingAvailable()) {
        m_rayTracedShadows = !m_rayTracedShadows;
        NOVA_LOG_INFO("Sun shadows: {}", m_rayTracedShadows ? "ray traced (DXR)" : "shadow map");
    }

    if (m_input.WasKeyPressed(Key::N) && !m_studio && !typing && !m_editor->WantsKeyboard()) {
        const bool toNight = IsDay(m_targetHour.value_or(m_editorSettings->hour));
        m_targetHour = toNight ? kMidnight : kNoon;
        NOVA_LOG_INFO("Time of day: on to {}", toNight ? "night" : "day");
    }

    if (m_player && m_input.WasKeyPressed(Key::Tab) && !typing && !Building() && !m_editor->WantsKeyboard()) {
        m_followHero = !m_followHero;
        NOVA_LOG_INFO("{}", m_followHero ? "Back to the character" : "Free camera with the tools (Tab: back to the character)");
    }

    // Mouse look only while the right button is held, so the cursor stays usable otherwise. Behind the
    // character the mouse always looks, unless the editor's panels need it.
    const bool looking = !m_chat.IsOpen() && (m_input.IsMouseDown(MouseButton::Right) || (PlayingHero() && !m_editor->Visible()));
    if (looking != m_window->RelativeMouseMode()) {
        m_window->SetRelativeMouseMode(looking);
    }

    if (PlayingHero()) {
        m_playerInput = m_chat.IsOpen() ? PlayerInput{} : ReadPlayerInput();
        UpdateSystems(deltaSeconds);
        return;
    }
    m_playerInput = {};

    CameraControlInput control;
    const bool ctrl = m_input.IsKeyDown(Key::LeftCtrl) || m_input.IsKeyDown(Key::RightCtrl);
    const bool keysFree = !typing && !m_editor->WantsKeyboard() && !((m_studio || Building()) && ctrl);
    control.moveForward = keysFree ? Axis(m_input, Key::W, Key::S) : 0.0f;
    control.moveRight = keysFree ? Axis(m_input, Key::D, Key::A) : 0.0f;
    control.moveUp = keysFree ? Axis(m_input, Key::E, Key::Q) : 0.0f;
    control.boost = m_input.IsKeyDown(Key::LeftShift) || m_input.IsKeyDown(Key::RightShift);
    control.speedSteps = m_editor->WantsMouse() || m_modelTools.Dragging() || (Building() && m_worldEditor->Holding()) ? 0.0f : m_input.WheelDelta();
    if (looking) {
        control.yawDelta = m_input.MouseDeltaX() * MouseTurn();
        control.pitchDelta = m_input.MouseDeltaY() * MouseTurn() * (m_settings.invertMouse ? 1.0f : -1.0f);
    }
    m_cameraController.Update(m_camera, control, static_cast<f32>(deltaSeconds));

    {
        FrameProfiler::Scope scope(m_cpuProfile, m_sections.tools);
        NOVA_PROFILE_ZONE("Tools");
        // Edits first, so the affected chunks are re-meshed in this frame's dispatch.
        if (EditingModel()) {
            UpdateModelTools();
        } else if (Building()) {
            UpdateWorldEditor(deltaSeconds);
        } else {
            m_modelOutline.reset();
            if (!typing) {
                UpdateTools(deltaSeconds);
            }
        }
        LogDestructionEvents();
    }
    UpdateSystems(deltaSeconds);
}

PlayScript::Frame Application::RunPlayScript(f64 deltaSeconds) {
    const bool loaded = m_player && m_worldSystem->Stats().loadSeconds > 0.0 && m_renderer->LastFrameStats().pendingUploads == 0;
    PlayScript::Frame frame = loaded ? m_script.Next(deltaSeconds) : PlayScript::Frame{};
    if (frame.chat) {
        m_chat.IsOpen() ? m_chat.Close() : m_chat.Open();
    }
    if (!frame.say.empty()) {
        m_chat.Enter(frame.say);
    }
    if (frame.shot && !m_desc.screenshotPath.empty()) {
        std::filesystem::path file = m_desc.screenshotPath;
        file.replace_filename(std::format("{}-{}.bmp", file.stem().string(), ++m_scriptShots));
        m_renderer->RequestScreenshot(file);
        const auto& feet = m_player->Motion().Feet();
        const auto car = m_debris->CarNow();
        NOVA_LOG_INFO("--play: picture {} at {:.2f} {:.2f} {:.2f}, state {}, boat {:.1f} m/s, car {:.1f} m/s", m_scriptShots, feet[0] / 40.0,
                      feet[1] / 40.0, feet[2] / 40.0, static_cast<int>(m_player->Motion().CurrentState()), m_player->BoatSpeed(),
                      car ? std::hypot(car->velocity.x, car->velocity.y, car->velocity.z) : 0.0f);
    }
    return frame;
}

void Application::UpdateSystems(f64 deltaSeconds) {
    UpdateDayTime(deltaSeconds);
    if (m_scene && !m_actorsStarted) {
        // As soon as the ground under them is there; the rest keeps loading around them.
        const auto standing = [&](const std::optional<Scene::Actor>& a, f32 radius) {
            return !a || m_worldSystem->IsColumnLoaded(a->x, a->z, radius);
        };
        if (m_worldSystem->IsIdle() ||
            (standing(m_scene->hero, 6.0f) && standing(m_scene->boat, 5.0f) && standing(m_scene->launcher, 2.0f) &&
             standing(m_scene->car, 4.0f))) {
            StartActors();
        }
    }
    if (m_player) {
        FrameProfiler::Scope scope(m_cpuProfile, m_sections.tools);
        if (!m_desc.playScript.empty() && !InMenu() && !m_pauseMenu.IsOpen()) {
            const PlayScript::Frame frame = RunPlayScript(deltaSeconds);
            m_playerInput = frame.input;
            if (frame.menu.escape) {
                OpenPauseMenu();
            }
        }
        m_player->Update(deltaSeconds, m_playerInput);
        LogDestructionEvents();
    }
    UpdateMultiplayer(deltaSeconds);
    {
        FrameProfiler::Scope scope(m_cpuProfile, m_sections.physics);
        NOVA_PROFILE_ZONE("Physics + debris");
        StepPhysics(deltaSeconds);
    }
    {
        FrameProfiler::Scope scope(m_cpuProfile, m_sections.rubble);
        NOVA_PROFILE_ZONE("Rubble");
        m_rubble->Update(deltaSeconds, m_player ? std::optional(m_player->Motion().Feet()) : std::nullopt);
    }
    if (m_player) {
        m_player->Show(deltaSeconds, PlayingHero() ? &m_camera : nullptr);
        ShowPlayers(deltaSeconds);
    }
    {
        FrameProfiler::Scope scope(m_cpuProfile, m_sections.water);
        NOVA_PROFILE_ZONE("Water");
        m_water->Update(deltaSeconds);
        DropRaftWhenTankIsFull();
    }
    {
        FrameProfiler::Scope scope(m_cpuProfile, m_sections.world);
        NOVA_PROFILE_ZONE("World streaming");
        if (m_studio && m_worldSystem->IsIdle() && m_studio->Update(deltaSeconds, *m_jobs, m_materials, m_world)) {
            MaterialsChanged();
            ApplyModelEnvironment();
        }
        UpdateObjects(deltaSeconds);
        m_worldSystem->Update(m_camera.Position(), m_desc.worldBudgetMs / 1000.0);
    }
    {
        FrameProfiler::Scope scope(m_cpuProfile, m_sections.editor);
        NOVA_PROFILE_ZONE("Editor");
        UpdateEditor(deltaSeconds);
    }
}

void Application::ApplyEditorSettings() {
    EditorSettings& s = *m_editorSettings;
    m_tool = static_cast<Tool>(std::clamp(s.tool, 0, 3));
    for (size_t i = 0; i < m_toolRadiusMeters.size(); ++i) {
        m_toolRadiusMeters[i] = s.toolRadiusMeters[i];
    }
    m_rayTracedShadows = s.rayTracedShadows;
    if (s.vsync != m_renderer->VSync()) {
        m_renderer->SetVSync(s.vsync);
    }
    if (s.saveRequested) {
        s.saveRequested = false;
        SaveWorld();
    }
    if (s.materialsChanged) {
        s.materialsChanged = false;
        MaterialsChanged();
    }
}

void Application::UpdateEditor(f64 deltaSeconds) {
    EditorSettings& s = *m_editorSettings;
    // Keys may have changed the tool, radius, vsync or shadow mode: show that in the editor.
    s.tool = static_cast<i32>(m_tool);
    for (size_t i = 0; i < m_toolRadiusMeters.size(); ++i) {
        s.toolRadiusMeters[i] = m_toolRadiusMeters[i];
    }
    s.rayTracedShadows = m_rayTracedShadows;
    s.vsync = m_renderer->VSync();

    EditorFrame frame;
    frame.settings = &s;
    frame.camera = &m_camera;
    frame.cameraController = &m_cameraController;
    frame.materials = &m_materials;
    frame.rayTracingAvailable = m_renderer->RayTracingAvailable();
    frame.gpu = &m_renderer->GetGpuInfo();
    EditorStats& st = frame.stats;
    st.cpuProfile = &m_cpuProfile;
    st.gpuProfile = &m_gpuProfile;
    st.frameMs = static_cast<f32>(deltaSeconds * 1000.0);
    st.fps = static_cast<f32>(m_frameStats.AverageFps());
    if (m_modelOutline) {
        const f32 size = voxel::kDefaultVoxelSize;
        const voxel::ModelBox& b = *m_modelOutline;
        const auto corner = [&](const std::array<i32, 3>& v) {
            return XMFLOAT3{static_cast<f32>(v[0]) * size, static_cast<f32>(v[1]) * size, static_cast<f32>(v[2]) * size};
        };
        const bool erase = m_modelTools.settings.tool == voxel::ModelTool::Erase || m_input.IsKeyDown(Key::LeftCtrl);
        frame.boxes.push_back({corner(b.min), corner(b.max), erase ? EditorColor(255, 90, 70) : EditorColor(255, 255, 255)});
    }
    if (PlayingHero() && m_player->LauncherInReach()) {
        frame.hint = "[E]  Pick up the rocket launcher";
    } else if (PlayingHero() && !m_player->Driving() && m_player->SincePickUp() < 6.0) {
        frame.hint = "Left mouse: fire     [1]  Hammer     [2]  Rocket launcher";
    } else if (PlayingHero() && m_player->InCar()) {
        frame.hint = m_player->CarHint();
    } else if (PlayingHero() && !m_player->Driving() && m_player->CarInReach()) {
        frame.hint = "[E]  Drive the Lamborghini";
    } else if (PlayingHero() && !m_player->Driving() && m_player->BoatInReach()) {
        frame.hint = "[E]  Drive the boat";
    }
    MenuPanel menu;
    if (m_pauseMenu.IsOpen()) {
        menu = m_pauseMenu.Describe(m_settings, m_window->PixelSize());
        frame.menu = &menu;
        frame.hint.clear();
    }
    if (m_settings.showFps) {
        const u32 generated = m_renderer->LastFrameStats().generatedFrames;
        const f64 fps = m_frameStats.AverageFps();
        frame.fps = generated == 0 ? std::format("{:.0f} FPS", fps) : std::format("{:.0f} FPS ({:.0f} drawn)", fps * (generated + 1), fps);
    }
    if (!m_editor->Visible() || frame.menu) {
        ShowEditor(frame); // hidden: no panels, so skip gathering their data (Phase 9: 0.17 ms per frame)
        return;
    }
    st.render = m_renderer->LastFrameStats();
    const WorldSystemStats& w = m_worldSystem->Stats();
    st.chunksLoaded = w.chunksLoaded;
    st.pendingGeneration = w.pendingGeneration + w.generationInFlight;
    st.pendingMeshing = w.pendingMeshing + w.meshingInFlight;
    if (m_timeSeconds >= m_voxelBytesAt) { // goes through every chunk
        m_voxelBytesAt = m_timeSeconds + 5.0;
        m_voxelBytes = m_world.MemoryBytes();
    }
    st.voxelBytes = m_voxelBytes;
    st.seed = static_cast<i32>(m_seed);
    const DebrisStats& d = m_debris->Stats();
    st.debrisPieces = d.pieces;
    st.debrisActive = d.activePieces;
    st.colliders = d.colliders;
    st.fractures = d.fractures;
    st.structureWorkerMs = d.lastStructureCheckMs;
    st.structureMainMs = d.lastCaptureMs + d.lastApplyMs;
    st.physicsBodies = m_physics->BodyCount();
    st.physicsActive = d.activePieces; // PhysX itself must not be asked while it works on a step
    const WaterSystemStats& ws = m_water->Stats();
    st.waterActiveCells = ws.activeCells;
    st.waterChunks = ws.waterChunks;
    st.waterStepMs = ws.lastStepMs;
    st.waterMeshMs = ws.lastMeshMs;
    st.waterLitres = water::LitresFromUnits(ws.totalWater);
    st.voxelsDestroyed = m_destruction->TotalVoxelsRemoved();

    const std::vector<DebrisPieceInfo> pieces = m_debris->DescribePieces();
    frame.debris.reserve(pieces.size());
    for (const DebrisPieceInfo& p : pieces) {
        frame.debris.push_back({p.id, p.voxels, p.massKg, p.moving, p.generation, p.center});
        if (s.showDebrisBounds) {
            frame.boxes.push_back({{p.center.x - p.radius, p.center.y - p.radius, p.center.z - p.radius},
                                   {p.center.x + p.radius, p.center.y + p.radius, p.center.z + p.radius},
                                   p.moving ? EditorColor(255, 140, 0, 255) : EditorColor(120, 120, 120, 200)});
        }
    }
    if (s.showChunkBounds) {
        // Loaded, non-empty chunks within two chunks of the camera.
        const XMFLOAT3 eye = m_camera.Position();
        const f32 size = voxel::kChunkWorldSize;
        const voxel::ChunkCoord center{static_cast<i32>(std::floor(eye.x / size)), static_cast<i32>(std::floor(eye.y / size)),
                                       static_cast<i32>(std::floor(eye.z / size))};
        for (i32 y = -1; y <= 1; ++y) {
            for (i32 z = -2; z <= 2; ++z) {
                for (i32 x = -2; x <= 2; ++x) {
                    const voxel::ChunkCoord c = center + voxel::ChunkCoord{x, y, z};
                    if (m_world.FindChunk(c) != nullptr) {
                        frame.boxes.push_back({{c.x * size, c.y * size, c.z * size},
                                               {(c.x + 1) * size, (c.y + 1) * size, (c.z + 1) * size},
                                               EditorColor(80, 255, 160, 160)});
                    }
                }
            }
        }
    }
    if (m_studio) {
        UpdateModelPanel(frame);
    } else {
        ShowEditor(frame);
    }
}

void Application::UpdateModelPanel(EditorFrame& frame) {
    ModelStudio& studio = *m_studio;
    voxel::ModelEditor& edit = studio.Editor();
    ModelPanel panel;
    panel.model = &studio.Model();
    panel.tools = &m_modelTools.settings;
    panel.mirrorX = &edit.mirrorX;
    panel.mirrorZ = &edit.mirrorZ;
    panel.breakIt = &m_breakModel;
    panel.file = studio.Path().filename().string();
    panel.message = studio.LastError();
    panel.modified = edit.Modified();
    panel.canUndo = edit.CanUndo();
    panel.canRedo = edit.CanRedo();
    frame.model = &panel;
    const bool wasBreaking = m_breakModel;
    ShowEditor(frame);

    if (panel.undo) {
        edit.Undo();
    }
    if (panel.redo) {
        edit.Redo();
    }
    studio.PushEdits(m_world);
    if (panel.restore || (wasBreaking && !m_breakModel)) {
        m_debris->Clear();
        m_rubble->Clear();
        studio.Restore(m_world);
    }
    if (panel.setColor) {
        if (const auto done = studio.SetColor(panel.setColor->first, panel.setColor->second, m_materials, m_world); !done) {
            NOVA_LOG_ERROR("{}", done.error().message);
        }
        MaterialsChanged();
    }
    if (panel.resize) {
        if (const auto done = studio.Resize(*panel.resize, m_world); !done) {
            NOVA_LOG_ERROR("{}", done.error().message);
        }
    }
    std::vector<voxel::ModelView>& views = studio.Views();
    if (panel.showView && *panel.showView < views.size()) {
        ShowModelView(views[*panel.showView]);
    }
    if (panel.removeView && *panel.removeView < views.size()) {
        views.erase(views.begin() + static_cast<std::ptrdiff_t>(*panel.removeView));
        edit.MarkModified();
    }
    if (panel.addView) {
        const XMFLOAT3 p = m_camera.Position();
        const XMFLOAT3 f = m_camera.Forward();
        const f32 scale = 1.0f / voxel::kDefaultVoxelSize;
        const std::array<f32, 3> from{p.x * scale, p.y * scale, p.z * scale};
        views.push_back({*panel.addView, from, {from[0] + f.x * 100.0f, from[1] + f.y * 100.0f, from[2] + f.z * 100.0f}});
        edit.MarkModified();
    }
    if (panel.discard) {
        studio.DiscardEdits();
    }
    if (panel.save) {
        SaveWorld();
    }
}

void Application::UpdateModelTools() {
    voxel::ModelEditor& edit = m_studio->Editor();
    const bool ctrl = m_input.IsKeyDown(Key::LeftCtrl) || m_input.IsKeyDown(Key::RightCtrl);
    if (!m_editor->WantsKeyboard()) {
        constexpr Key kKeys[] = {Key::Num1, Key::Num2, Key::Num3, Key::Num4, Key::Num5, Key::Num6, Key::Num7, Key::Num8};
        for (size_t i = 0; i < std::size(kKeys); ++i) {
            if (m_input.WasKeyPressed(kKeys[i]) && !m_modelTools.Dragging()) {
                m_modelTools.settings.tool = static_cast<voxel::ModelTool>(i);
            }
        }
        i32& brush = m_modelTools.settings.brush;
        if (m_input.WasKeyPressed(Key::R) || m_input.WasKeyPressed(Key::F)) {
            brush = std::clamp(brush + (m_input.WasKeyPressed(Key::R) ? 1 : -1), 1, voxel::ModelTools::kMaxBrush);
        }

        if (ctrl && KeyTyped('z')) {
            edit.Undo();
        }
        if (ctrl && KeyTyped('y')) {
            edit.Redo();
        }
        if (ctrl && m_input.WasKeyPressed(Key::S)) {
            SaveWorld();
        }
    }
    m_modelOutline.reset();
    const bool looking = m_window->RelativeMouseMode();
    int width = 0, height = 0;
    SDL_GetWindowSize(m_window->SdlHandle(), &width, &height);
    if (width <= 0 || height <= 0 || (!m_modelTools.Dragging() && (looking || m_editor->WantsMouse()))) {
        m_studio->PushEdits(m_world);
        return;
    }
    const XMFLOAT3 p = m_camera.Position();
    const XMFLOAT3 d = m_camera.RayThrough(m_input.MouseX() / static_cast<f32>(width) * 2.0f - 1.0f,
                                           1.0f - m_input.MouseY() / static_cast<f32>(height) * 2.0f);
    const f64 voxelSize = static_cast<f64>(voxel::kDefaultVoxelSize);
    voxel::ModelPointer pointer;
    pointer.origin = {p.x / voxelSize, p.y / voxelSize, p.z / voxelSize};
    pointer.direction = {d.x, d.y, d.z};
    pointer.pressed = m_input.WasMousePressed(MouseButton::Left);
    pointer.down = m_input.IsMouseDown(MouseButton::Left);
    pointer.released = m_input.WasMouseReleased(MouseButton::Left);
    pointer.erase = ctrl;
    pointer.pick = m_input.IsKeyDown(Key::LeftAlt);
    pointer.wheel = static_cast<i32>(m_input.WheelDelta());
    m_modelOutline = m_modelTools.Update(edit, m_studio->Model(), m_world, pointer);
    m_studio->PushEdits(m_world);
}

void Application::DropRaftWhenTankIsFull() {
    if (!m_water->TakeInitialFillCompleted()) {
        return;
    }
    // A 60 x 15 x 40 cm wooden raft (700 kg/m^3) dropped onto the water: it floats.
    constexpr i32 sx = 24, sy = 6, sz = 16;
    voxel::DetachedCluster raft;
    raft.size = {sx, sy, sz};
    raft.materials.assign(static_cast<size_t>(sx) * sy * sz, voxel::materials::Wood);
    raft.voxelCount = raft.materials.size();
    const auto tank = m_structures->WaterTankInterior();
    const voxel::VoxelCoord at{(tank.min.x + tank.max.x) / 2 - sx / 2, tank.max.y + 4, (tank.min.z + tank.max.z) / 2 - sz / 2};
    m_debris->SpawnObject(std::move(raft), at);
}

void Application::ApplyStressBlast() {
    if (m_stressBlastsDone == 0) {
        m_cpuProfile.Reset(); // the profile covers the destruction, not the initial load
        m_gpuProfile.Reset();
        NOVA_LOG_INFO("--stress: {} explosions, 4 per second", m_desc.stressBlasts);
    }
    // Deterministic points on the demo structures (house, tower, tank in turn), so runs compare.
    auto next = [this] {
        m_stressRandom = m_stressRandom * 6364136223846793005ull + 1442695040888963407ull;
        return static_cast<f32>((m_stressRandom >> 40) & 0xFFFFFF) / static_cast<f32>(0x1000000);
    };
    struct Site {
        f32 minX, maxX, minZ, maxZ, minY, maxY;
    };
    static constexpr Site kSites[] = {
        {1.2f, 3.8f, -1.3f, 0.8f, 0.3f, 2.6f},   // house
        {-3.6f, -2.4f, -3.1f, -1.9f, 0.3f, 4.2f}, // tower
        {5.0f, 6.6f, -1.5f, 0.1f, 0.3f, 1.4f},    // tank
    };
    // The Parliament: along the front at eye level, higher up, and the square before it.
    static constexpr Site kParliamentSites[] = {
        {-16.0f, 16.0f, 7.0f, 9.0f, 2.8f, 4.5f},
        {-10.0f, 10.0f, 7.5f, 10.0f, 4.5f, 8.0f},
        {-12.0f, 12.0f, 1.0f, 5.0f, 2.2f, 2.8f},
    };
    // The hills: all around the character, a little under and over the ground.
    static constexpr Site kHills{-14.0f, 14.0f, -14.0f, 14.0f, -0.6f, 1.0f};
    const bool hills = m_scene && m_scene->hills;
    const Site& site = hills     ? kHills
                       : m_scene ? kParliamentSites[m_stressBlastsDone % std::size(kParliamentSites)]
                                 : kSites[m_stressBlastsDone % std::size(kSites)];
    const f32 x = site.minX + (site.maxX - site.minX) * next();
    f32 y = site.minY + (site.maxY - site.minY) * next();
    const f32 z = site.minZ + (site.maxZ - site.minZ) * next();
    if (hills) {
        y += static_cast<f32>(m_scene->GroundAt(static_cast<f64>(x) / static_cast<f64>(voxel::kDefaultVoxelSize), static_cast<f64>(z) / static_cast<f64>(voxel::kDefaultVoxelSize))) * voxel::kDefaultVoxelSize;
    }
    const f32 radius = m_desc.stressRadius * (0.42f + 0.58f * next());
    const f64 voxelSize = static_cast<f64>(voxel::kDefaultVoxelSize);
    m_destruction->Explode({x / voxelSize, y / voxelSize, z / voxelSize}, radius / voxel::kDefaultVoxelSize, 1.0f);
    LogDestructionEvents();
    ++m_stressBlastsDone;
    m_nextStressBlast = m_timeSeconds + 0.25;
    m_scriptedBlastTime = m_timeSeconds; // --exit-after-load waits for things to settle after the last one
}

void Application::LogFrameProfile() const {
    if (m_cpuProfile.FrameCount() == 0) {
        return;
    }
    auto line = [](const FrameProfiler::Summary& s) {
        return std::format("{}: avg {:.2f}, p50 {:.2f}, p99 {:.2f}, max {:.2f}", s.name, s.averageMs, s.p50Ms, s.p99Ms,
                           s.maxMs);
    };
    const auto cpu = m_cpuProfile.Summarize();
    NOVA_LOG_INFO("Frame profile over {} frames (ms) - {}", m_cpuProfile.FrameCount(), line(cpu.back()));
    for (size_t i = 0; i + 1 < cpu.size(); ++i) {
        NOVA_LOG_INFO("  CPU {}", line(cpu[i]));
    }
    for (const FrameProfiler::SlowFrame& slow : m_cpuProfile.Slowest(14)) {
        std::string parts;
        for (u32 i = 0; i < slow.sectionMs.size(); ++i) {
            if (slow.sectionMs[i] >= 1.0f) {
                parts += std::format(" | {} {:.1f}", m_cpuProfile.SectionName(i), slow.sectionMs[i]);
            }
        }
        NOVA_LOG_INFO("  slow frame {}: {:.1f} ms{}", slow.frame, slow.milliseconds, parts);
    }
    NOVA_LOG_INFO("  most drawn in a frame: {:.2f} M triangles, {} chunk meshes", static_cast<f64>(m_mostTriangles) / 1e6, m_mostChunksDrawn);
    const auto gpu = m_gpuProfile.Summarize();
    if (gpu.back().averageMs > 0.0) {
        NOVA_LOG_INFO("  GPU frame {}", line(gpu.back()));
        for (size_t i = 0; i + 1 < gpu.size(); ++i) {
            NOVA_LOG_INFO("  GPU {}", line(gpu[i]));
        }
    }
}

void Application::StepPhysics(f64 deltaSeconds) {
    // Fixed timestep, independent of the frame rate; at most 4 steps per frame, and not waiting
    // long for one that is still being computed, so a long hitch or a big collapse slows the
    // simulation down instead of the game.
    constexpr f64 kMaxWaitMs = 2.0;
    const f64 step = m_physics->FixedTimestep();
    m_physicsAccumulator += deltaSeconds;
    int steps = 0;
    while (m_physicsAccumulator >= step && steps < 4) {
        if (!m_debris->FixedStep(steps == 0 ? kMaxWaitMs : kMaxWaitMs / 2, steps == 0)) {
            m_physicsAccumulator = std::min(m_physicsAccumulator, step);
            break;
        }
        const auto impacts = m_debris->TakeWorldImpacts();
        for (const DebrisSystem::WorldImpact& impact : impacts) {
            if (!m_net || !m_net->Joined()) { // debris falls a little differently in every game; the host's counts
                m_destruction->Impact(impact.center, impact.energy);
            }
        }
        auto carDamage = m_debris->TakeCarDamage();
        for (Car::Damage& damage : carDamage) {
            constexpr f32 kPerMeter = 1.0f / voxel::kDefaultVoxelSize;
            m_destruction->Break(std::move(damage.voxels), {damage.velocity.x * kPerMeter, damage.velocity.y * kPerMeter, damage.velocity.z * kPerMeter});
        }
        if (!impacts.empty() || !carDamage.empty()) {
            LogDestructionEvents();
        }
        m_physicsAccumulator -= step;
        ++steps;
    }
    if (steps == 4) {
        m_physicsAccumulator = std::min(m_physicsAccumulator, step);
    }
    if (m_debris->Stats().activePieces > 0) {
        m_movingSeconds += deltaSeconds;
        m_simulatedSeconds += steps * step;
        m_windowSeconds += deltaSeconds;
        m_windowSimulated += steps * step;
        if (m_windowSeconds >= 1.0) {
            m_slowestSecond = std::min(m_slowestSecond, m_windowSimulated / m_windowSeconds);
            m_windowSeconds = m_windowSimulated = 0.0;
        }
    }
    m_debris->UpdateRender(static_cast<f32>(m_physicsAccumulator / step));
}

void Application::UpdateTools(f64 dt) {
    if (m_editor->WantsKeyboard()) {
        return; // typing into an editor field
    }
    const Key toolKeys[] = {Key::Num1, Key::Num2, Key::Num3, Key::Num4};
    for (u8 i = 0; i < 4; ++i) {
        if (m_input.WasKeyPressed(toolKeys[i])) {
            m_tool = static_cast<Tool>(i);
            NOVA_LOG_INFO("Tool: {} (radius {:.1f} cm)", kToolNames[i], m_toolRadiusMeters[i] * 100.0f);
        }
    }
    const size_t t = static_cast<size_t>(m_tool);
    if (m_input.WasKeyPressed(Key::R) || m_input.WasKeyPressed(Key::F)) {
        const f32 factor = m_input.WasKeyPressed(Key::R) ? 1.25f : 0.8f;
        m_toolRadiusMeters[t] = std::clamp(m_toolRadiusMeters[t] * factor, kToolMinRadius[t], kToolMaxRadius[t]);
        NOVA_LOG_INFO("{} radius: {:.1f} cm", kToolNames[t], m_toolRadiusMeters[t] * 100.0f);
    }

    if (m_editor->WantsMouse()) {
        return; // clicking an editor panel, not the world
    }
    const bool fire = m_tool == Tool::Laser || m_tool == Tool::Water ? m_input.IsMouseDown(MouseButton::Left)
                                            : m_input.WasMousePressed(MouseButton::Left);
    if (!fire) {
        return;
    }

    // Aim along the view direction (the crosshair), in voxel space.
    const f64 voxelSize = static_cast<f64>(voxel::kDefaultVoxelSize);
    const XMFLOAT3 p = m_camera.Position();
    const XMFLOAT3 f = m_camera.Forward();
    const voxel::VoxelSpacePoint origin{p.x / voxelSize, p.y / voxelSize, p.z / voxelSize};
    std::optional<voxel::RayHit> hit;
    if (m_tool == Tool::Builder) { // concrete belongs to the world, not on something that moves
        hit = voxel::RaycastVoxels(m_world, origin, {f.x, f.y, f.z}, kToolReachMeters / voxelSize);
    } else if (const auto target = FindTarget(origin, {f.x, f.y, f.z})) {
        hit = target->hit;
    }
    if (!hit) {
        return;
    }

    const f32 radius = m_toolRadiusMeters[t] / voxel::kDefaultVoxelSize;
    switch (m_tool) {
    case Tool::Explosion:
        m_destruction->Explode(hit->point, radius, 1.0f);
        break;
    case Tool::Laser:
        m_laserVoxels += m_destruction->Cut(hit->point, radius, 0.95f).voxelsChanged;
        break;
    case Tool::Builder: {
        // Place the sphere on the surface that was hit.
        const voxel::VoxelSpacePoint center{hit->point[0] + hit->normal[0] * radius,
                                            hit->point[1] + hit->normal[1] * radius,
                                            hit->point[2] + hit->normal[2] * radius};
        m_destruction->Build(center, radius, voxel::materials::Concrete);
        break;
    }
    case Tool::Water: {
        // Pour just in front of the surface that was hit.
        m_water->Pour({hit->point[0] + hit->normal[0] * (radius + 1.0), hit->point[1] + hit->normal[1] * (radius + 1.0),
                       hit->point[2] + hit->normal[2] * (radius + 1.0)},
                      radius, dt);
        break;
    }
    }
}

std::optional<Application::Target> Application::FindTarget(const voxel::VoxelSpacePoint& origin,
                                                           const voxel::VoxelSpacePoint& direction) const {
    const f64 reach = kToolReachMeters / static_cast<f64>(voxel::kDefaultVoxelSize);
    const auto world = voxel::RaycastVoxels(m_world, origin, direction, reach);
    if (const auto debris = m_debris->Raycast(origin, direction, world ? world->distance : reach)) {
        return Target{*debris, true};
    }
    return world ? std::optional(Target{*world, false}) : std::nullopt;
}

// Shoots the largest piece of debris in sight of the camera, the way the explosion tool does.
void Application::ApplyDebrisShot() {
    ++m_debrisShotsDone;
    m_nextDebrisShot = m_timeSeconds + 0.5;
    auto pieces = m_debris->DescribePieces();
    std::sort(pieces.begin(), pieces.end(), [](const DebrisPieceInfo& a, const DebrisPieceInfo& b) { return a.voxels > b.voxels; });
    const f64 voxelSize = static_cast<f64>(voxel::kDefaultVoxelSize);
    const XMFLOAT3 p = m_camera.Position();
    for (const DebrisPieceInfo& piece : pieces) {
        const auto target = FindTarget({p.x / voxelSize, p.y / voxelSize, p.z / voxelSize},
                                       {piece.center.x - p.x, piece.center.y - p.y, piece.center.z - p.z});
        if (target && target->debris) {
            const DebrisStats& stats = m_debris->Stats();
            NOVA_LOG_INFO("Debris shot {}: piece {} ({} voxels, {:.1f} kg); so far {} pieces, {} hit, {} voxels shot off",
                          m_debrisShotsDone, piece.id, piece.voxels, piece.massKg, stats.pieces, stats.piecesDamaged,
                          stats.voxelsShotOff);
            if (m_debrisShotsDone % 3 == 0) { // the laser every third time
                m_destruction->Cut(target->hit.point, 0.1f / voxel::kDefaultVoxelSize, 0.95f);
            } else {
                m_destruction->Explode(target->hit.point, 0.25f / voxel::kDefaultVoxelSize, 1.0f);
            }
            LogDestructionEvents();
            return;
        }
    }
    NOVA_LOG_INFO("Debris shot {}: no piece in sight ({} pieces)", m_debrisShotsDone, pieces.size());
}

void Application::ApplyScriptedBlast() {
    m_scriptedBlastDone = true;
    const f64 voxelSize = static_cast<f64>(voxel::kDefaultVoxelSize);
    for (const auto& b : m_desc.scriptedBlasts) {
        m_destruction->Explode({b[0] / voxelSize, b[1] / voxelSize, b[2] / voxelSize}, b[3] / voxel::kDefaultVoxelSize,
                               1.0f);
    }
    m_scriptedBlastTime = m_timeSeconds;
    LogDestructionEvents();
}

void Application::LogDestructionEvents() {
    const std::vector<destruction::DestructionEvent> events = m_destruction->TakeEvents();
    for (const destruction::DestructionEvent& e : events) {
        TellOthers(e); // before the voxels are copied elsewhere
    }
    m_debris->OnDestruction(events); // structural check: what lost its support falls
    m_rubble->OnDestruction(events); // and what was knocked out drops to the ground
    for (const destruction::DestructionEvent& e : events) {
        if (m_scene && e.voxelsChanged > 0) { // the river may get in; what falls off next to the hole counts too
            const i32 r = static_cast<i32>(e.radius) + 24;
            const auto at = [&](int axis, i32 offset) { return static_cast<i32>(std::floor(e.center[axis])) + offset; };
            m_water->NoteWorldChange({at(0, -r), at(1, -r), at(2, -r)}, {at(0, r), at(1, r), at(2, r)});
        }
        if (e.kind == destruction::DestructionKind::Cut || (e.kind == destruction::DestructionKind::Impact && e.voxelsChanged < 20)) {
            continue; // the laser fires every frame; summarized in the title instead
        }
        std::string materials;
        for (const auto& [material, count] : e.removedByMaterial) {
            const voxel::MaterialDesc* desc = m_materials.Find(material);
            materials += std::format(" {}={}", desc ? desc->name : "?", count);
        }
        NOVA_LOG_INFO("Destruction #{} {}: {} voxels {} ({} resisted), r = {:.0f} cm, {:.2f} ms{}{}", e.id,
                      destruction::ToString(e.kind), e.voxelsChanged,
                      e.kind == destruction::DestructionKind::Build ? "placed" : "removed", e.voxelsResisted,
                      e.radius * voxel::kDefaultVoxelSize * 100.0f, e.milliseconds, materials.empty() ? "" : " |",
                      materials);
    }
}

void Application::SaveWorld() {
    if (m_studio) {
        // The lighting as it is set now belongs to the model.
        const EditorSettings& s = *m_editorSettings;
        voxel::ModelEnvironment e = m_studio->Model().environment;
        f32 brightest = 0.0f;
        for (size_t i = 0; i < 3; ++i) {
            brightest = std::max({brightest, s.horizonColor[i], s.zenithColor[i]});
        }
        const f32 sky = brightest > 0.0f ? brightest : 1.0f;
        const auto packed = [&](const std::array<f32, 3>& c) { return voxel::ToSrgb({c[0] / sky, c[1] / sky, c[2] / sky}); };
        e.sunElevationDegrees = s.sunElevationDegrees;
        e.sunAzimuthDegrees = s.sunAzimuthDegrees;
        e.sunIntensity = s.sunIntensity;
        e.skyIntensity = sky;
        e.horizon = packed(s.horizonColor);
        e.zenith = packed(s.zenithColor);
        e.fog = s.fogDensity;
        e.exposure = s.exposure;
        e.bloom = s.bloomIntensity;
        m_studio->SetEnvironment(e);
        if (auto saved = m_studio->Save(); !saved) {
            NOVA_LOG_ERROR("{}", saved.error().message);
        }
        return;
    }
    if (m_hostsWorld) {
        m_chat.Say("Not saved: this is the host's world, yours stays as it was", Chat::Tone::Error);
        return;
    }
    // Only chunks that differ from what the seed generates: edited chunks that are loaded now
    // (an emptied chunk is saved as all-air), plus the store (earlier saves and edited chunks
    // that streamed out), unless a newer loaded version exists.
    Stopwatch clock;
    const voxel::Chunk airChunk;
    std::vector<interop::ChunkRef> chunks;
    for (const voxel::ChunkCoord& coord : m_world.ModifiedChunks()) {
        const voxel::Chunk* chunk = m_world.FindChunk(coord);
        chunks.emplace_back(coord, chunk ? chunk : &airChunk);
    }
    std::vector<std::pair<voxel::ChunkCoord, std::unique_ptr<voxel::Chunk>>> storeCopies;
    m_chunkStore->ForEach([&](voxel::ChunkCoord coord, const voxel::Chunk& chunk) {
        if (!m_world.IsModified(coord)) {
            storeCopies.emplace_back(coord, std::make_unique<voxel::Chunk>(chunk));
        }
    });
    for (const auto& [coord, chunk] : storeCopies) {
        chunks.emplace_back(coord, chunk.get());
    }
    const auto saved = interop::SaveWorld(m_worldPath, m_seed, chunks);
    if (!saved) {
        NOVA_LOG_ERROR("{}", saved.error().message);
        return;
    }
    const std::filesystem::path models = m_worldPath.string() + ".models";
    SaveObjects();
    if (m_objects || !m_placedModels->Empty() || std::filesystem::exists(models)) { // the materials of what was built are in it
        if (const auto listed = m_placedModels->Save(models, m_materials); !listed) {
            NOVA_LOG_ERROR("{}", listed.error().message);
        }
    }
    std::error_code ec;
    const auto bytes = std::filesystem::file_size(m_worldPath, ec);
    NOVA_LOG_INFO("Saved {} chunks to {} ({:.2f} MiB) in {:.0f} ms", *saved, m_worldPath.string(),
                  ec ? 0.0 : static_cast<f64>(bytes) / (1024.0 * 1024.0), clock.Elapsed() * 1000.0);
}

void Application::Render() {
    if (InMenu()) {
        RenderMenu();
        return;
    }
    FrameView view;
    XMStoreFloat4x4(&view.viewProjectionCameraRelative, m_camera.ViewProjectionCameraRelative());
    view.cameraPosition = m_camera.Position();
    XMStoreFloat4x4(&view.projection, m_camera.ProjectionMatrix());
    view.cameraRight = m_camera.Right();
    view.cameraForward = m_camera.Forward();
    view.cameraFovY = m_camera.FovY();
    view.cameraNear = m_camera.NearZ();
    view.inMenu = m_pauseMenu.IsOpen();
    view.timeSeconds = static_cast<f32>(m_timeSeconds);
    view.drawCrosshair = !m_pauseMenu.IsOpen() && !(m_studio && (Unattended() || EditingModel())) && // clean pictures; edits use the pointer
                         !(PlayingHero() && m_player->Driving()) && !Building();
    const EditorSettings& s = *m_editorSettings;
    view.debugView = static_cast<u8>(s.debugView);
    view.rayTracedShadows = m_rayTracedShadows;
    view.exposure = s.exposure;
    // The sun fades out over the last degrees above the horizon.
    view.sunIntensity = s.sunIntensity * std::clamp((s.sunElevationDegrees + 1.0f) / 4.0f, 0.0f, 1.0f);
    view.sunColor = {s.sunColor[0], s.sunColor[1], s.sunColor[2]};
    view.stars = s.stars;
    view.clouds = s.clouds;
    view.cloudDark = {s.cloudDark[0], s.cloudDark[1], s.cloudDark[2]};
    view.cloudGlow = {s.cloudGlow[0], s.cloudGlow[1], s.cloudGlow[2]};
    if (m_scene && m_scene->river) {
        const Scene::River& r = *m_scene->river;
        view.river = RiverLook{.minX = r.minX, .minZ = r.minZ, .maxX = r.maxX, .maxZ = r.maxZ, .level = r.level};
        if (m_player) {
            m_player->DressRiver(*view.river, view.cameraPosition);
        }
    }
    if (m_player) {
        m_player->GatherLights(view.flashes);
    }
    if (m_net && m_net->Connected()) {
        m_others->GatherLights(view.flashes);
    }
    view.indirectLight = s.indirectLight && m_settings.indirectLight;
    if (m_studio) {
        // Light the whole model if it fits, else as much of it as possible around the camera.
        const auto center = [&](u32 voxels, f32 camera, f32 window) {
            const f32 extent = static_cast<f32>(voxels) * voxel::kDefaultVoxelSize;
            return extent <= window ? extent * 0.5f : std::clamp(camera, window * 0.5f, extent - window * 0.5f);
        };
        const auto& modelSize = m_studio->Model().size;
        const XMFLOAT3 eye = m_camera.Position();
        view.lightCenter = XMFLOAT3{center(modelSize[0], eye.x, Renderer::kLightVolumeMeters.x),
                                    center(modelSize[1], eye.y, Renderer::kLightVolumeMeters.y),
                                    center(modelSize[2], eye.z, Renderer::kLightVolumeMeters.z)};
    }
    view.fogDensity = s.fogDensity;
    view.skyColor = {s.horizonColor[0], s.horizonColor[1], s.horizonColor[2]};
    view.zenithColor = {s.zenithColor[0], s.zenithColor[1], s.zenithColor[2]};
    view.ssaoRadius = s.ssaoRadius;
    view.ssaoStrength = m_settings.ambientOcclusion ? s.ssaoStrength : 0.0f;
    view.bloomThreshold = s.bloomThreshold;
    view.bloomIntensity = m_settings.bloom ? s.bloomIntensity : 0.0f;
    const f32 azimuth = XMConvertToRadians(s.sunAzimuthDegrees);
    const f32 elevation = XMConvertToRadians(s.sunElevationDegrees);
    view.sunDirection = {-std::cos(elevation) * std::sin(azimuth), -std::sin(elevation), -std::cos(elevation) * std::cos(azimuth)};
    m_renderer->RenderFrame(view);
}

void Application::UpdateTitle() {
    const XMFLOAT3& p = m_camera.Position();
    const RenderStats& r = m_renderer->LastFrameStats();
    const WorldSystemStats& w = m_worldSystem->Stats();
    std::string loading;
    if (!m_worldSystem->IsIdle() || r.pendingUploads > 0) {
        loading = std::format(" | streaming: {} gen, {} mesh, {} upload", w.pendingGeneration + w.generationInFlight,
                              w.pendingMeshing + w.meshingInFlight, r.pendingUploads);
    }
    const size_t t = static_cast<size_t>(m_tool);
    m_window->SetTitle(std::format("{} | {:.0f} FPS ({:.2f} ms) | tool: {} {:.0f} cm | destroyed {} | debris {} ({} moving) | chunks {}/{} | "
                                   "{:.2f} M tris | water {:.0f} L ({} moving) | mesh {:.1f} MiB | VSync {} | {:.1f} m/s | "
                                   "pos {:.2f} {:.2f} {:.2f}{}",
                                   m_desc.title, m_frameStats.AverageFps(), m_frameStats.AverageFrameMs(), kToolNames[t],
                                   m_toolRadiusMeters[t] * 100.0f, m_destruction->TotalVoxelsRemoved(), m_debris->Stats().pieces,
                                   m_debris->Stats().activePieces, r.chunksDrawn,
                                   r.chunksResident, static_cast<f64>(r.trianglesDrawn) / 1e6,
                                   water::LitresFromUnits(m_water->Stats().totalWater),
                                   m_water->Stats().activeCells,
                                   static_cast<f64>(r.chunkMeshBytes) / (1024.0 * 1024.0),
                                   m_renderer->VSync() ? "on" : "off", m_cameraController.MoveSpeed(), p.x, p.y, p.z,
                                   loading));
}

} // namespace nova
