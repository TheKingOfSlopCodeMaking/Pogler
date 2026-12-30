#pragma once

#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "Core/Error.h"
#include "Core/Types.h"

struct SDL_Window;

namespace nova {

struct WindowDesc {
    std::string title = "NOVA Voxel Engine";
    u32 width = 1600;
    u32 height = 900;
    bool resizable = true;
};

// An OS window. Sizes reported by PixelSize() are in physical pixels (high-DPI aware),
// which is what the swap chain needs.
class Window {
public:
    static Result<std::unique_ptr<Window>> Create(const WindowDesc& desc);
    ~Window();

    Window(const Window&) = delete;
    Window& operator=(const Window&) = delete;

    // The Win32 HWND, as an opaque pointer so this header does not pull in <Windows.h>.
    [[nodiscard]] void* NativeHandle() const { return m_hwnd; }
    [[nodiscard]] SDL_Window* SdlHandle() const { return m_window; }
    [[nodiscard]] u32 Id() const;
    [[nodiscard]] Extent2D PixelSize() const;

    void SetTitle(std::string_view title);

    // A window of that size (pixels) in the middle of its screen, or the whole screen. At the screen's own size
    // full screen is a window without a border, so switching to other programs is instant; at any other size
    // the screen changes its mode. The new size arrives as an event as well.
    void SetMode(bool fullscreen, Extent2D size);
    [[nodiscard]] bool Fullscreen() const;
    // The sizes the screen it is on can show, largest first; never empty.
    [[nodiscard]] std::vector<Extent2D> ScreenResolutions() const;

    // Relative mouse mode hides the cursor and reports unbounded motion (for mouse look).
    void SetRelativeMouseMode(bool enabled);
    [[nodiscard]] bool RelativeMouseMode() const;

private:
    Window() = default;

    SDL_Window* m_window = nullptr;
    void* m_hwnd = nullptr;
};

} // namespace nova
