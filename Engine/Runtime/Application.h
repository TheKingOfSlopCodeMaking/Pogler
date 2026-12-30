#pragma once

#include <array>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

#include "Core/Error.h"
#include "Core/FrameProfiler.h"
#include "Core/Time.h"
#include "Core/Types.h"
#include "Graphics/Camera.h"
#include "Graphics/FlyCameraController.h"
#include "Destruction/DestructionSystem.h"
#include "Jobs/JobSystem.h"
#include "Platform/Input.h"
#include "Voxel/ChunkStore.h"
#include "Voxel/Materials.h"
#include "Voxel/ModelTools.h"
#include "Voxel/VoxelWorld.h"
#include "Runtime/Chat.h"
#include "Runtime/MainMenu.h"
#include "Runtime/PauseMenu.h"
#include "Runtime/PlayScript.h"
#include "Runtime/Player.h"
#include "Runtime/Settings.h"
#include "Runtime/WorldEditor.h"
#include "Runtime/WorldObjects.h"
#include "Runtime/WorldSystem.h"

namespace nova {

class Multiplayer;
class RemotePlayers;
struct Blow;
class Music;
class VideoPlayer;
class PlatformContext;
class Renderer;
class Window;
class DebrisSystem;
class Editor;
struct EditorFrame;
struct EditorSettings;
class RubbleSystem;
class WaterSystem;
class ModelStudio;
class PlacedModels;
struct Scene;

namespace physics {
class PhysicsWorld;
}

namespace interop {
class TerrainGenerator;
}
namespace voxel {
class DemoStructures;
}

struct ApplicationDesc {
    std::string title = "NOVA Voxel Engine";
    u32 width = 1600;
    u32 height = 900;
    bool vsync = true;
    bool debugLayer = false;
    bool gpuValidation = false;
    bool useWarp = false;
    u64 maxFrames = 0;       // 0 = unlimited
    bool exitAfterLoad = false; // quit once the world is built and uploaded (benchmarks)
    u32 workerThreads = 0;   // 0 = hardware threads - 1
    u64 worldSeed = 1337;
    i32 viewRadiusChunks = 16;
    f32 hour = 12.0f; // time of day the game world starts at
    std::string screenshotPath; // if set: capture the last frame before exiting (--frames / --exit-after-load)
    bool saveOnExit = false;         // save the world file when the main loop ends
    // Scripted explosion (x, y, z, radius in meters, full power) applied once the world has
    // loaded; for automated checks of destruction, re-meshing and persistence.
    std::vector<std::array<f32, 4>> scriptedBlasts;
    // Stress test: this many explosions (4 per second) at pseudo-random points on the demo
    // structures once the world has loaded; the frame profile then covers the destruction.
    std::vector<std::array<f32, 4>> scriptedPours; // x y z radius (meters), for 3 s after loading
    u32 stressBlasts = 0;
    f32 stressRadius = 0.6f; // meters, the largest
    u32 debrisShots = 0; // after the scripted blasts settled: explosions aimed at the debris, 2 per second
    // Starting camera: x, y, z (meters), yaw, pitch (degrees).
    std::optional<std::array<f32, 5>> cameraOverride;
    std::filesystem::path worldPath; // world file to load (if it exists) and save to with F5; empty = <exe>/saves/world.nova
    // Model workshop: show this script or model file instead of the game world.
    std::filesystem::path modelPath;
    std::string modelView; // named view to start at ("" = the first one)
    // Models standing in the game world: file and middle of the base in meters.
    struct PlacedModel {
        std::string path;
        f32 x = 0.0f;
        f32 z = 0.0f;
    };
    std::vector<PlacedModel> placedModels;
    std::filesystem::path scenePath; // --scene: this scene instead of the terrain world (see Scene)
    std::string playScript; // --play: the character plays this by itself, then the program exits (see PlayScript)
    bool menu = false; // --menu: start in the main menu; the world loads behind it
    // Main-thread time per frame for gathering mesh inputs and applying job results.
    f64 worldBudgetMs = 4.0;
    bool noWater = false; // --no-water: leave the demo tank empty
    u8 debugView = 0;     // --debug-view (see FrameView::debugView)
    bool noRayTracing = false; // --no-rt: never use DXR
    bool showEditor = false;   // --editor: start with the editor visible
};

// Owns the engine subsystems and runs the main loop on the calling (main) thread.
//
// Loop per frame: pump OS events -> update (camera) -> world (generate/mesh under a time
// budget) -> render -> present.
// Controls: hold right mouse button to look, WASD to move, Q/E down/up, Shift to boost,
// mouse wheel to change speed, V to toggle vsync, Esc for the menu.
class Application {
public:
    explicit Application(ApplicationDesc desc);
    ~Application();

    Application(const Application&) = delete;
    Application& operator=(const Application&) = delete;

    // Returns the process exit code.
    int Run();

private:
    Result<void> Initialize();
    void Shutdown();
    void PumpEvents();
    void Update(f64 deltaSeconds);
    void Render();
    void UpdateTitle();
    void SaveWorld();
    // --frames / --exit-after-load: no dialogs, no input handling (reproducible runs).
    [[nodiscard]] bool Unattended() const { return m_desc.exitAfterLoad || m_desc.maxFrames != 0 || !m_desc.playScript.empty(); }
    // The character is under control and the camera behind it (Tab: free camera with the tools).
    [[nodiscard]] bool PlayingHero() const { return m_player != nullptr && m_followHero && !Building(); }

    // ---- Chat, in-game editor (ApplicationBuild.cpp)
    void SetUpChat();
    // The library and the objects of a world; `base` = the world without them.
    void CreateObjects(const std::filesystem::path& models, WorldObjects::Base base, WorldObjects::Ground ground, i32 bottomVoxel);
    Result<void> StartObjects(); // once the world system runs: what a saved world has, and the editor
    [[nodiscard]] std::filesystem::path ObjectListPath() const { return m_worldPath.string() + ".objects"; }
    void SaveObjects();
    [[nodiscard]] bool Building() const { return m_worldEditor && m_worldEditor->IsOpen(); }
    void ToggleWorldEditor();
    void UpdateObjects(f64 deltaSeconds);
    // Every change of an object goes through here, wherever it comes from.
    void ChangeObject(ObjectId id, const std::optional<ObjectSpec>& spec);
    void UpdateWorldEditor(f64 deltaSeconds); // pointer and keys
    void ShowEditor(EditorFrame& frame);      // draws the editor with the game's own panels, and does what was pressed in them
    void OpenChat();

    // ---- Playing together (ApplicationNet.cpp)
    void SetUpMultiplayer(); // and its chat commands
    void UpdateMultiplayer(f64 deltaSeconds);
    void ShowPlayers(f64 deltaSeconds); // the others, and everybody's fire and smoke
    void NamePlayers(EditorFrame& frame) const;
    void ApplyBlow(const Blow& blow);
    void TellOthers(const destruction::DestructionEvent& event);
    void EndMultiplayer();
    // The ray through the pointer (voxels), or through the middle of the picture while the mouse looks.
    [[nodiscard]] WorldPointer CurrentPointer() const;
    [[nodiscard]] bool KeyTyped(char letter) const; // by what is printed on the key: Z and Y are swapped on QWERTZ
    void StartActors(); // the scene's boat and character, once the world stands
    [[nodiscard]] PlayerInput ReadPlayerInput() const;
    void UpdateTools(f64 dt);
    void UpdateModelTools();
    void UpdateModelPanel(EditorFrame& frame); // shows the panel and does what was pressed in it
    void ShowModelView(const voxel::ModelView& view);
    void MaterialsChanged();
    // Clicks edit the model (instead of using the game's tools).
    [[nodiscard]] bool EditingModel() const { return m_studio != nullptr && !m_breakModel; }
    void ApplyScriptedBlast();
    void LogDestructionEvents(); // logs, then hands the events to the debris system
    void StepPhysics(f64 deltaSeconds);
    void ApplyStressBlast();
    void ApplyDebrisShot();
    // What a ray from `origin` (voxel space) meets first: the world or a piece of debris.
    struct Target {
        voxel::RayHit hit;
        bool debris = false;
    };
    [[nodiscard]] std::optional<Target> FindTarget(const voxel::VoxelSpacePoint& origin,
                                                   const voxel::VoxelSpacePoint& direction) const;
    void UpdateSystems(f64 deltaSeconds); // physics, water, world, editor (profiled)
    PlayScript::Frame RunPlayScript(f64 deltaSeconds); // the next frame of --play; empty without one, or while the world loads

    // ---- The game's menu and the player's settings (ApplicationMenu.cpp)
    void LoadSettings();  // the file, unless the command line asks for something else
    void SaveSettings();
    void ApplySettings(); // everything but the window
    void ApplyWindow();
    void ToggleFullscreen(); // F11, Alt+Enter
    [[nodiscard]] bool AltHeld() const { return m_input.IsKeyDown(Key::LeftAlt) || m_input.IsKeyDown(Key::RightAlt); }
    void OpenPauseMenu();
    void UpdatePauseMenu(f64 deltaSeconds);
    [[nodiscard]] PauseMenu::Choices MenuChoices() const;
    [[nodiscard]] bool Online() const;
    // The game stands still: the menu is open and nobody else plays along.
    [[nodiscard]] bool Paused() const { return m_pauseMenu.IsOpen() && !Online(); }
    void LimitFrameRate(); // waits until the next frame may begin
    [[nodiscard]] f32 MouseTurn() const { return 0.0025f * static_cast<f32>(m_settings.mouseSensitivity) / 100.0f; } // radians per pixel
    void LogFrameProfile() const;
    void DropRaftWhenTankIsFull();
    void UpdateEditor(f64 deltaSeconds);
    void ApplyEditorSettings();
    Result<ChunkGenerator> CreateGameWorld(); // world file, terrain, demo structures
    Result<ChunkGenerator> CreateScene();     // --scene
    Result<void> BuildSceneModels();          // the slow part of it; does not touch the window or the renderer
    // The main menu (see MainMenu). Closed it costs nothing.
    [[nodiscard]] bool InMenu() const { return m_menu != nullptr; }
    void OpenMenu();                      // logs and stays closed if its pictures are missing
    void UpdateMenu(f64 deltaSeconds);    // the pointer and the button
    void CloseMenuWhenReady();            // PLAY was chosen and the world stands
    void RenderMenu();
    [[nodiscard]] MenuLayout CurrentMenuLayout() const;
    Result<void> LoadChunkStore();            // the world file, if there is one
    void ApplyModelEnvironment();             // the lighting the studio's model asks for
    void UpdateDayTime(f64 deltaSeconds);     // the game world's clock and the light that goes with it

    ApplicationDesc m_desc;

    // Declaration order matters: destroyed in reverse (renderer before window before SDL).
    std::unique_ptr<PlatformContext> m_platform;
    std::unique_ptr<Window> m_window;
    std::unique_ptr<Renderer> m_renderer;
    std::unique_ptr<jobs::JobSystem> m_jobs; // outlives m_worldSystem (declared before it)
    voxel::MaterialRegistry m_materials;
    voxel::VoxelWorld m_world;
    std::shared_ptr<interop::TerrainGenerator> m_terrain;   // shared with generation jobs
    std::shared_ptr<voxel::DemoStructures> m_structures;   // shared with generation jobs
    std::shared_ptr<PlacedModels> m_placedModels;          // shared with generation jobs
    std::shared_ptr<const Scene> m_scene;                  // only with --scene; shared with generation jobs
    // Saved and streamed-out edited chunks; generation uses them instead of the terrain.
    std::shared_ptr<voxel::ChunkStore> m_chunkStore;
    std::unique_ptr<destruction::DestructionSystem> m_destruction;
    std::unique_ptr<physics::PhysicsWorld> m_physics;
    std::unique_ptr<DebrisSystem> m_debris; // references the world, physics, renderer, world system
    std::unique_ptr<WaterSystem> m_water;   // references the world, world system, renderer
    std::unique_ptr<RubbleSystem> m_rubble; // references the world, world system, renderer, debris
    std::unique_ptr<HeroRig> m_heroRig;     // until the player takes it over
    std::unique_ptr<RocketLauncher> m_launcher; // the same
    std::optional<voxel::DetachedCluster> m_boatGrid; // until the boat is put into the water
    std::shared_ptr<const CarKit> m_carKit;
    Chat m_chat;
    std::unique_ptr<ObjectLibrary> m_library;     // null in the model workshop
    std::unique_ptr<WorldObjects> m_objects;      // references the library, the world and the jobs
    std::unique_ptr<WorldEditor> m_worldEditor;   // references both, and the renderer
    std::vector<std::string> m_chatCommands;      // for completion
    std::unique_ptr<Multiplayer> m_net;           // only in scenes with a character
    std::unique_ptr<RemotePlayers> m_others;      // the same
    std::unordered_set<u64> m_othersEvents;       // what others broke: not to be sent back
    std::optional<std::vector<std::pair<ObjectId, ObjectSpec>>> m_hostsObjects; // until our own ones are done
    std::vector<std::pair<ObjectId, std::optional<ObjectSpec>>> m_laterObjects;
    bool m_chunksTaken = false;
    bool m_hostsWorld = false; // joined someone: must not be saved over our own
    f64 m_sinceState = 0.0, m_sinceHour = 0.0;
    f32 m_hourTold = -1.0f;
    f64 m_objectsSettledAt = 0.0;
    std::unique_ptr<MainMenu> m_menu; // null = in the game
    // The menu's; fades out in the game's first seconds. Kept until the end: closing the sound system can block.
    std::unique_ptr<Music> m_music;
    std::unique_ptr<VideoPlayer> m_menuVideo; // the menu's background; null = a still picture. Ends with the menu
    Stopwatch m_menuClock;                    // real time since the menu opened
    f64 m_menuVideoSeconds = 0.0;
    f64 m_menuFrameAt = 0.0;                  // when the menu was last drawn, and the longest gap
    f64 m_menuLongestGap = 0.0;
    u32 m_menuPicture = 0, m_playPicture = 0; // Renderer::CreateImage
    f32 m_menuAspect = 1.0f, m_playAspect = 1.0f;
    f64 m_menuSeconds = 0.0; // since it opened
    std::unique_ptr<Player> m_player;       // references the world, water, debris, destruction, renderer
    PlayerInput m_playerInput;
    PlayScript m_script;
    u32 m_scriptShots = 0;
    bool m_followHero = true;
    bool m_actorsStarted = false;
    f64 m_physicsAccumulator = 0.0;
    // While pieces move: time that passed and time that was simulated, and the slowest second.
    f64 m_movingSeconds = 0.0, m_simulatedSeconds = 0.0;
    f64 m_windowSeconds = 0.0, m_windowSimulated = 0.0, m_slowestSecond = 1.0;
    f64 m_scriptedBlastTime = 0.0;

    enum class Tool : u8 { Explosion = 0, Laser = 1, Builder = 2, Water = 3 };
    Tool m_tool = Tool::Explosion;
    std::array<f32, 4> m_toolRadiusMeters{0.5f, 0.05f, 0.15f, 0.25f};
    u64 m_laserVoxels = 0;
    bool m_scriptedBlastDone = false;
    std::filesystem::path m_worldPath;
    u64 m_seed = 0;
    std::unique_ptr<WorldSystem> m_worldSystem; // references m_world and m_renderer
    std::unique_ptr<ModelStudio> m_studio;      // only with --model
    voxel::ModelTools m_modelTools;
    std::optional<voxel::ModelBox> m_modelOutline;
    bool m_breakModel = false;

    Settings m_settings;
    Settings m_savedSettings; // as they are in the file
    PauseMenu m_pauseMenu;
    Stopwatch m_limitClock;
    f64 m_nextFrameAt = 0.0; // see LimitFrameRate
    Extent2D m_windowSize;   // before full screen, to come back to

    Input m_input;
    Camera m_camera;
    FlyCameraController m_cameraController;
    Stopwatch m_clock;
    FrameStats m_frameStats;
    // CPU time per frame by system, and GPU time per render pass (see LogFrameProfile).
    FrameProfiler m_cpuProfile;
    FrameProfiler m_gpuProfile;
    f64 m_scriptMs = 0.0; // of the last frame, after it was shown
    f64 m_voxelBytesAt = 0.0;
    u64 m_voxelBytes = 0;
    u64 m_mostTriangles = 0;
    u32 m_mostChunksDrawn = 0;
    struct ProfileSections {
        u32 tools = 0, physics = 0, rubble = 0, water = 0, world = 0, editor = 0, renderWait = 0, renderRecord = 0, renderUpload = 0, renderScene = 0, renderDraw = 0, offCpu = 0;
    } m_sections;
    u32 m_stressBlastsDone = 0;
    f64 m_nextStressBlast = 0.0;
    f64 m_scriptedPourStart = -1.0;
    u32 m_debrisShotsDone = 0;
    f64 m_nextDebrisShot = 0.0;
    u64 m_stressRandom = 0x9E3779B97F4A7C15ull;
    f64 m_timeSeconds = 0.0;
    f32 m_lightHour = -1.0f;             // the hour the light was last set for
    std::optional<f32> m_targetHour;     // N was pressed: the time runs to this hour
    bool m_running = false;
    bool m_minimized = false;
    bool m_screenshotTaken = false;
    bool m_rayTracedShadows = true; // T toggles (when DXR is available)
    std::unique_ptr<EditorSettings> m_editorSettings;
    std::unique_ptr<Editor> m_editor; // destroyed before the renderer (see ~Application / Shutdown)
};

} // namespace nova
