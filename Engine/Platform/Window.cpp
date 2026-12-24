#include "Platform/Window.h"

#include <string>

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

void Window::SetRelativeMouseMode(bool enabled) {
    if (!SDL_SetWindowRelativeMouseMode(m_window, enabled)) {
        NOVA_LOG_WARN("SDL_SetWindowRelativeMouseMode({}) failed: {}", enabled, SDL_GetError());
    }
}

bool Window::RelativeMouseMode() const {
    return SDL_GetWindowRelativeMouseMode(m_window);
}

} // namespace nova
