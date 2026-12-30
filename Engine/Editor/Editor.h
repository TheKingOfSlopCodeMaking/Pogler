#pragma once

#include <DirectXMath.h>

#include <array>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "Core/Error.h"
#include "Core/FrameProfiler.h"
#include "Core/Types.h"
#include "Editor/BuildPanel.h"
#include "Editor/ChatPanel.h"
#include "Editor/MenuPanel.h"
#include "Renderer/Renderer.h"
#include "Voxel/ModelTools.h"

union SDL_Event;
struct ImFont;

namespace nova {

class Camera;
class FlyCameraController;
class Window;

namespace voxel {
class MaterialRegistry;
}

// Numbers the editor shows; filled by the runtime every frame (the editor never reaches into the
// runtime systems, which keeps it a separate module).
struct EditorStats {
    f32 frameMs = 0.0f;
    f32 fps = 0.0f;
    RenderStats render;
    // World streaming.
    u32 chunksLoaded = 0;
    u32 pendingGeneration = 0;
    u32 pendingMeshing = 0;
    u64 voxelBytes = 0;
    i32 seed = 0;
    // Debris and structure checks.
    u32 debrisPieces = 0;
    u32 debrisActive = 0;
    u32 colliders = 0;
    u64 fractures = 0;
    f64 structureWorkerMs = 0.0;
    f64 structureMainMs = 0.0;
    u32 physicsBodies = 0;
    u32 physicsActive = 0;
    // Water.
    u32 waterActiveCells = 0;
    u32 waterChunks = 0;
    f64 waterStepMs = 0.0;
    f64 waterMeshMs = 0.0;
    f64 waterLitres = 0.0;
    u64 voxelsDestroyed = 0;
    // Frame breakdown (smoothed): CPU time by system, GPU time by render pass.
    const FrameProfiler* cpuProfile = nullptr;
    const FrameProfiler* gpuProfile = nullptr;
};

// Settings the editor edits; the runtime applies them every frame.
struct EditorSettings {
    f32 exposure = 0.8f;
    f32 sunIntensity = 2.6f;
    f32 sunAzimuthDegrees = 0.0f;   // derived from the default sun direction at startup
    f32 sunElevationDegrees = 0.0f;
    f32 fogDensity = 0.045f;
    bool indirectLight = true;
    std::array<f32, 3> horizonColor{}; // linear
    std::array<f32, 3> zenithColor{};
    std::array<f32, 3> sunColor{1.0f, 0.93f, 0.80f};
    f32 stars = 0.0f;
    f32 clouds = 0.0f; // 0 = none .. 1 = overcast
    std::array<f32, 3> cloudDark{0.55f, 0.60f, 0.68f};
    std::array<f32, 3> cloudGlow{1.35f, 1.35f, 1.35f};
    // Game world only. The time of day sets the values above whenever it changes.
    f32 hour = 12.0f;
    f32 dayMinutes = 0.0f; // real minutes per day; 0 = the time stands still
    f32 ssaoRadius = 0.5f;
    f32 ssaoStrength = 2.0f;
    f32 bloomThreshold = 1.5f;
    f32 bloomIntensity = 0.06f;
    i32 debugView = 0;
    bool rayTracedShadows = true;
    bool vsync = true;
    i32 tool = 0; // 0 explosion, 1 laser, 2 builder, 3 water
    std::array<f32, 4> toolRadiusMeters{0.5f, 0.05f, 0.15f, 0.25f};
    bool showChunkBounds = false;
    bool showDebrisBounds = true;
    bool materialsChanged = false; // set by the editor, cleared by the runtime
    bool saveRequested = false;    // "Save world" pressed
};

// Packs a color the way the editors debug drawing expects it (ImGuis ABGR).
constexpr u32 EditorColor(u32 r, u32 g, u32 b, u32 a = 255) {
    return (a << 24) | (b << 16) | (g << 8) | r;
}

// A box to outline in the viewport (world space, meters).
struct DebugBox {
    DirectX::XMFLOAT3 min{};
    DirectX::XMFLOAT3 max{};
    u32 color = 0xFFFFFFFF; // ABGR (ImGui)
};

struct DebrisRow {
    u32 id = 0;
    u64 voxels = 0;
    f32 massKg = 0.0f;
    bool moving = false;
    u32 generation = 0;
    DirectX::XMFLOAT3 center{};
};

// The model workshop's panel: what it shows, what it edits in place, and what was pressed (the
// runtime carries that out after Editor::Update).
struct ModelPanel {
    const voxel::VoxelModel* model = nullptr;
    voxel::ModelToolSettings* tools = nullptr;
    bool* mirrorX = nullptr;
    bool* mirrorZ = nullptr;
    bool* breakIt = nullptr; // the game's tools instead of the model tools, to try the physics
    std::string file;
    std::string message; // script error etc.
    bool modified = false;
    bool canUndo = false;
    bool canRedo = false;

    bool undo = false;
    bool redo = false;
    bool save = false;
    bool discard = false;
    bool restore = false;
    std::optional<std::pair<size_t, voxel::ModelColor>> setColor;
    std::optional<std::array<u32, 3>> resize;
    std::optional<size_t> showView;
    std::optional<size_t> removeView;
    std::optional<std::string> addView; // of the current camera
};

// Everything the editor reads or edits in one frame.
struct EditorFrame {
    EditorStats stats;
    EditorSettings* settings = nullptr;
    Camera* camera = nullptr;
    FlyCameraController* cameraController = nullptr;
    voxel::MaterialRegistry* materials = nullptr;
    bool rayTracingAvailable = false;
    const GpuInfo* gpu = nullptr;
    std::vector<DebugBox> boxes;   // chunk / debris outlines (when enabled)
    std::vector<DebrisRow> debris;
    ModelPanel* model = nullptr; // only in the model workshop
    std::string hint;            // shown at the bottom of the picture, also while the editor is hidden
    // Shown whether the editor is hidden or not.
    ChatPanel* chat = nullptr;
    BuildPanel* build = nullptr; // only while the in-game editor is open
    std::vector<WorldLine> lines;
    std::vector<WorldMark> marks;
    const MenuPanel* menu = nullptr; // the game's menu (Esc): over everything else
    std::string fps;                 // in the corner; empty = not shown
};

// The in-engine editor (Dear ImGui, docking): dockable panels over the running game. F1 shows or
// hides it. While it is visible and the mouse is over a panel, the game ignores mouse clicks.
//
// In the model workshop the Model panel (tools, palette, views, saving) takes the place of the
// game's panels, which can be switched on in it.
//
// Panels: Performance, GPU, Camera, Rendering, World & tools, Materials, Debris, Console, plus
// viewport outlines (chunk borders, debris bounds) drawn with ImGui's background draw list.
class Editor {
public:
    static Result<std::unique_ptr<Editor>> Create(Window& window, Renderer& renderer,
                                                  const std::filesystem::path& iniFile);
    ~Editor();

    Editor(const Editor&) = delete;
    Editor& operator=(const Editor&) = delete;

    void ProcessEvent(const SDL_Event& event);
    // Builds this frame's UI (call between input handling and rendering).
    void Update(EditorFrame& frame);

    void SetVisible(bool visible) { m_visible = visible; }
    [[nodiscard]] bool Visible() const { return m_visible; }
    // True when the UI uses the mouse / keyboard this frame (the game should not).
    [[nodiscard]] bool WantsMouse() const;
    [[nodiscard]] bool WantsKeyboard() const;
    [[nodiscard]] bool WantsText() const; // something is being typed

private:
    Editor() = default;
    void DrawPerformance(const EditorFrame& frame);
    void DrawGpu(const EditorFrame& frame);
    void DrawCamera(EditorFrame& frame);
    void DrawRendering(EditorFrame& frame);
    void DrawWorld(EditorFrame& frame);
    void DrawMaterials(EditorFrame& frame);
    void DrawDebris(EditorFrame& frame);
    void DrawConsole();
    void DrawModel(ModelPanel& panel);
    void DrawModelColors(ModelPanel& panel);
    void DrawOutlines(const EditorFrame& frame);
    void DrawWorldMarks(const EditorFrame& frame);
    void DrawChat(ChatPanel& chat);
    void DrawBuild(BuildPanel& panel);
    void DrawMenu(const MenuPanel& menu); // MenuPainter.cpp
    void DrawFps(std::string_view text) const;

    Renderer* m_renderer = nullptr;
    std::string m_iniPath;
    bool m_visible = false;
    bool m_gamePanels = false; // the chat or the in-game editor takes the pointer
    bool m_frameStarted = false;
    ImFont* m_font = nullptr; // for people, with all letters
    ImFont* m_pixelFont = nullptr; // for the game's menu: sharp at every multiple of its 13 pixels
    std::array<char, 256> m_chatText{};
    i32 m_chatHistory = 0;
    size_t m_chatLines = 0;
    bool m_chatWasOpen = false;
    std::array<char, 48> m_modelFilter{};
    std::array<f32, 240> m_frameTimes{};
    u32 m_frameTimeIndex = 0;
    i32 m_selectedDebris = -1;
    bool m_consoleAutoScroll = true;
    // Model panel.
    bool m_allPanels = false;
    size_t m_draftIndex = ~size_t{0}; // palette color being edited
    voxel::ModelColor m_draft;
    std::array<i32, 3> m_newSize{};
    std::array<char, 64> m_viewName{};
};

} // namespace nova
