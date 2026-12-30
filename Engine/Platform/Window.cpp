#include "Platform/Window.h"

#include <algorithm>
#include <string>
#include <utility>

#include <SDL3/SDL.h>

#include "Core/Log.h"

namespace nova {

Result<std::unique_ptr<Window>> Window::Create(const WindowDesc& desc) {
    SDL_WindowFlags flags = SDL_WINDOW_HIGH_PIXEL_DENSITY;
    if (desc.resizable) {
        flags |= SDL_WINDOW_RESIZABLE;
    }

    SDL_Window* sdlWindow =
        SDL_CreateWindow(desc.title.c_str(), static_cast<int>(desc.width), static_cast<int>(desc.height), flags);
    if (!sdlWindow) {
        return MakeError("SDL_CreateWindow failed: {}", SDL_GetError());
    }

    void* hwnd =
        SDL_GetPointerProperty(SDL_GetWindowProperties(sdlWindow), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr);
    if (!hwnd) {
        SDL_DestroyWindow(sdlWindow);
        return MakeError("SDL window has no Win32 HWND: {}", SDL_GetError());
    }

    auto window = std::unique_ptr<Window>(new Window());
    window->m_window = sdlWindow;
    window->m_hwnd = hwnd;

    const Extent2D pixels = window->PixelSize();
    NOVA_LOG_INFO("Window created: {}x{} logical, {}x{} pixels", desc.width, desc.height, pixels.width,
                  pixels.height);
    return window;
}

Window::~Window() {
    if (m_window) {
        SDL_DestroyWindow(m_window);
    }
}

u32 Window::Id() const {
    return SDL_GetWindowID(m_window);
}

Extent2D Window::PixelSize() const {
    int w = 0;
    int h = 0;
    if (!SDL_GetWindowSizeInPixels(m_window, &w, &h)) {
        return {};
    }
    return {static_cast<u32>(w > 0 ? w : 0), static_cast<u32>(h > 0 ? h : 0)};
}

void Window::SetTitle(std::string_view title) {
    const std::string copy(title);
    SDL_SetWindowTitle(m_window, copy.c_str());
}

void Window::SetMode(bool fullscreen, Extent2D size) {
    const int width = static_cast<int>(size.width), height = static_cast<int>(size.height);
    if (fullscreen) {
        const SDL_DisplayID display = SDL_GetDisplayForWindow(m_window);
        const SDL_DisplayMode* desktop = SDL_GetDesktopDisplayMode(display);
        SDL_DisplayMode mode{};
        const bool native = !desktop || (desktop->w == width && desktop->h == height) ||
                            !SDL_GetClosestFullscreenDisplayMode(display, width, height, 0.0f, true, &mode);
        if (!SDL_SetWindowFullscreenMode(m_window, native ? nullptr : &mode) || !SDL_SetWindowFullscreen(m_window, true)) {
            NOVA_LOG_WARN("Full screen failed: {}", SDL_GetError());
        }
    } else {
        SDL_SetWindowFullscreen(m_window, false);
        SDL_SyncWindow(m_window);
        SDL_RestoreWindow(m_window); // a maximized window ignores its size
        SDL_SetWindowSize(m_window, width, height);
        SDL_SetWindowPosition(m_window, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
    }
    SDL_SyncWindow(m_window);
    const Extent2D now = PixelSize();
    NOVA_LOG_INFO("{} of {} x {} pixels", Fullscreen() ? "Full screen" : "Window", now.width, now.height);
}

bool Window::Fullscreen() const {
    return (SDL_GetWindowFlags(m_window) & SDL_WINDOW_FULLSCREEN) != 0;
}

std::vector<Extent2D> Window::ScreenResolutions() const {
    std::vector<Extent2D> sizes;
    const auto add = [&](const SDL_DisplayMode& mode) {
        const Extent2D size{static_cast<u32>(std::max(mode.w, 0)), static_cast<u32>(std::max(mode.h, 0))};
        if (size.width >= 800 && size.height >= 600 && std::ranges::find(sizes, size) == sizes.end()) {
            sizes.push_back(size);
        }
    };
    const SDL_DisplayID display = SDL_GetDisplayForWindow(m_window);
    if (const SDL_DisplayMode* desktop = SDL_GetDesktopDisplayMode(display)) {
        add(*desktop);
    }
    int count = 0;
    if (SDL_DisplayMode** modes = SDL_GetFullscreenDisplayModes(display, &count)) {
        for (int i = 0; i < count; ++i) {
            add(*modes[i]);
        }
        SDL_free(modes);
    }
    if (sizes.empty()) {
        sizes.push_back(PixelSize());
    }
    std::ranges::sort(sizes, [](const Extent2D& a, const Extent2D& b) { return std::pair(a.width, a.height) > std::pair(b.width, b.height); });
    return sizes;
}

void Window::SetRelativeMouseMode(bool enabled) {
    if (!SDL_SetWindowRelativeMouseMode(m_window, enabled)) {
        NOVA_LOG_WARN("SDL_SetWindowRelativeMouseMode({}) failed: {}", enabled, SDL_GetError());
    }
}

bool Window::RelativeMouseMode() const {
    return SDL_GetWindowRelativeMouseMode(m_window);
}

} // namespace nova
