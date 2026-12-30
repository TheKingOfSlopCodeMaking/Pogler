// The parts of the application that belong to the game's menu (Esc) and to what the player sets in it.
#include "Runtime/Application.h"

#include <algorithm>

#include <SDL3/SDL.h>

#include "Core/Log.h"
#include "Core/Paths.h"
#include "Editor/Editor.h"
#include "Platform/Window.h"
#include "Renderer/Renderer.h"
#include "Runtime/DebrisSystem.h"
#include "Runtime/ModelStudio.h"
#include "Runtime/Multiplayer.h"
#include "Runtime/RemotePlayers.h"
#include "Runtime/PlacedModels.h"
#include "Runtime/RubbleSystem.h"
#include "Runtime/Scene.h"
#include "Runtime/WaterSystem.h"

using namespace DirectX;

namespace nova {
namespace {

std::filesystem::path SettingsFile() { return ExecutableDirectory() / "settings.ini"; }

} // namespace

void Application::LoadSettings() {
    const ApplicationDesc defaults;
    if (!Unattended()) { // scripted runs must not depend on what somebody set
        m_settings = Settings::Load(SettingsFile());
    }
    m_savedSettings = m_settings;
    // What the command line asks for counts for this run.
    if (Unattended() || m_desc.width != defaults.width || m_desc.height != defaults.height) {
        m_settings.width = m_desc.width;
        m_settings.height = m_desc.height;
        m_settings.fullscreen = false;
    }
    m_settings.vsync = m_settings.vsync && m_desc.vsync;
}

void Application::SaveSettings() {
    if (Unattended() || !m_renderer) {
        return;
    }
    // V, F2 and the editor change these too.
    m_settings.vsync = m_renderer->VSync();
    m_settings.rayTracing = m_rayTracedShadows;
    if (m_settings == m_savedSettings) {
        return;
    }
    if (const auto saved = m_settings.Save(SettingsFile()); !saved) {
        NOVA_LOG_WARN("The settings are not kept: {}", saved.error().message);
        return;
    }
    m_savedSettings = m_settings;
}

void Application::ApplySettings() {
    m_rayTracedShadows = m_settings.rayTracing;
    m_editorSettings->rayTracedShadows = m_settings.rayTracing;
    m_editorSettings->vsync = m_settings.vsync;
    m_renderer->SetVSync(m_settings.vsync);
    m_renderer->SetDisplayOptions(m_settings.Display());
    m_camera.SetPerspective(XMConvertToRadians(static_cast<f32>(m_settings.fieldOfView)), m_camera.AspectRatio(), m_camera.NearZ());
}

void Application::ApplyWindow() {
    m_window->SetMode(m_settings.fullscreen, {m_settings.width, m_settings.height});
}

void Application::ToggleFullscreen() {
    m_settings.fullscreen = !m_window->Fullscreen();
    Extent2D size;
    if (m_settings.fullscreen) {
        m_windowSize = m_window->PixelSize();
        size = m_window->ScreenResolutions().front();
    } else {
        const Settings defaults;
        size = m_windowSize.IsEmpty() ? Extent2D{defaults.width, defaults.height} : m_windowSize;
    }
    m_settings.width = size.width;
    m_settings.height = size.height;
    ApplyWindow();
    if (m_pauseMenu.IsOpen()) {
        m_pauseMenu.Refresh(m_settings, MenuChoices());
    }
}

bool Application::Online() const {
    return m_net && m_net->Connected();
}

PauseMenu::Choices Application::MenuChoices() const {
    return {.resolutions = m_window->ScreenResolutions(),
            .support = m_renderer->Support(),
            .rayTracing = m_renderer->RayTracingAvailable(),
            .online = Online(),
            .canSave = !m_hostsWorld};
}

void Application::OpenPauseMenu() {
    m_settings.vsync = m_renderer->VSync();
    m_settings.rayTracing = m_rayTracedShadows;
    m_settings.fullscreen = m_window->Fullscreen();
    if (!m_settings.fullscreen) {
        const Extent2D size = m_window->PixelSize(); // it may have been pulled to another size
        m_settings.width = size.width;
        m_settings.height = size.height;
    }
    m_renderer->RefreshDisplaySupport();
    m_pauseMenu.Open(m_settings, MenuChoices());
}

void Application::UpdatePauseMenu(f64 deltaSeconds) {
    if (m_window->RelativeMouseMode()) {
        m_window->SetRelativeMouseMode(false);
    }
    PauseMenu::Keys keys;
    PauseMenu::Pointer pointer;
    const Extent2D screen = m_window->PixelSize();
    if (Unattended()) {
        const PlayScript::MenuKeys k = RunPlayScript(deltaSeconds).menu;
        keys = {.up = k.up, .down = k.down, .left = k.left, .right = k.right, .enter = k.enter, .back = k.escape};
    } else {
        keys = {.up = m_input.WasKeyPressed(Key::Up) || m_input.WasKeyPressed(Key::W),
                .down = m_input.WasKeyPressed(Key::Down) || m_input.WasKeyPressed(Key::S),
                .left = m_input.WasKeyPressed(Key::Left) || m_input.WasKeyPressed(Key::A),
                .right = m_input.WasKeyPressed(Key::Right) || m_input.WasKeyPressed(Key::D),
                .enter = m_input.WasKeyPressed(Key::Enter) && !AltHeld(),
                .back = m_input.WasKeyPressed(Key::Escape) && m_pauseMenu.Seconds() > 0.0}; // not the press that opened it
        int width = 0, height = 0;
        SDL_GetWindowSize(m_window->SdlHandle(), &width, &height); // the pointer is not in pixels on scaled displays
        if (width > 0 && height > 0) {
            pointer.x = m_input.MouseX() * static_cast<f32>(screen.width) / static_cast<f32>(width);
            pointer.y = m_input.MouseY() * static_cast<f32>(screen.height) / static_cast<f32>(height);
        }
        pointer.pressed = m_input.WasMousePressed(MouseButton::Left);
        pointer.down = m_input.IsMouseDown(MouseButton::Left);
        pointer.released = m_input.WasMouseReleased(MouseButton::Left);
    }

    m_pauseMenu.SetSupport(m_renderer->Support()); // DLSS may have given up
    const Settings before = m_settings;
    const PauseMenu::Action action = m_pauseMenu.Update(keys, pointer, screen, deltaSeconds, m_settings);
    if (m_settings != before) {
        ApplySettings();
    }
    switch (action) {
    case PauseMenu::Action::Resume: SaveSettings(); break;
    case PauseMenu::Action::SaveWorld: SaveWorld(); break;
    case PauseMenu::Action::ApplyWindow: ApplyWindow(); break;
    case PauseMenu::Action::Quit: m_running = false; break;
    case PauseMenu::Action::None: break;
    }

    m_playerInput = {};
    if (!Paused()) {
        UpdateSystems(deltaSeconds); // playing together, or just closed
        return;
    }
    m_worldSystem->Update(m_camera.Position(), m_desc.worldBudgetMs / 1000.0); // goes on loading
    UpdateEditor(deltaSeconds);
}

void Application::LimitFrameRate() {
    if (m_settings.frameLimit == 0 || InMenu()) {
        return;
    }
    // Generated frames count too: the limit is what the screen gets.
    const u32 shown = 1 + m_renderer->LastFrameStats().generatedFrames;
    const f64 interval = static_cast<f64>(shown) / static_cast<f64>(m_settings.frameLimit);
    const f64 now = m_limitClock.Elapsed();
    if (now < m_nextFrameAt) {
        SDL_DelayPrecise(static_cast<Uint64>((m_nextFrameAt - now) * 1e9));
    }
    // A late frame is not made up for by several quick ones.
    m_nextFrameAt = std::max(m_nextFrameAt, m_limitClock.Elapsed() - interval) + interval;
}

} // namespace nova
