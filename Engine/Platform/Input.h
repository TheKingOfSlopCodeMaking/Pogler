#pragma once

#include <bitset>

#include "Core/Types.h"

union SDL_Event;

namespace nova {

// Engine key codes, independent of SDL so gameplay and editor code never include SDL.
// Keys are identified by physical position (scancode): W/A/S/D stay in place on AZERTY.
enum class Key : u16 {
    Unknown = 0,
    A, B, C, D, E, F, G, H, I, J, K, L, M, N, O, P, Q, R, S, T, U, V, W, X, Y, Z,
    Num0, Num1, Num2, Num3, Num4, Num5, Num6, Num7, Num8, Num9,
    F1, F2, F3, F4, F5, F6, F7, F8, F9, F10, F11, F12,
    Escape, Space, Enter, Tab, Backspace, Delete,
    LeftShift, RightShift, LeftCtrl, RightCtrl, LeftAlt, RightAlt,
    Left, Right, Up, Down,
    Count
};

enum class MouseButton : u8 { Left, Middle, Right, X1, X2, Count };

// Per-frame input state. Call BeginFrame() once per frame before feeding that frame's
// events, then query. "Pressed"/"Released" are edges within the current frame; "Down" is
// the held state.
class Input {
public:
    void BeginFrame();
    void ProcessEvent(const SDL_Event& event);

    // Low-level setters used by ProcessEvent (public so tests can drive Input without SDL).
    void SetKeyState(Key key, bool down);
    void SetMouseButtonState(MouseButton button, bool down);
    void AddMouseDelta(f32 dx, f32 dy);
    void AddWheelDelta(f32 dy);
    // Releases everything (e.g. when the window loses focus, so keys do not get stuck).
    void ResetAll();

    [[nodiscard]] bool IsKeyDown(Key key) const;
    [[nodiscard]] bool WasKeyPressed(Key key) const;
    [[nodiscard]] bool WasKeyReleased(Key key) const;
    [[nodiscard]] bool IsMouseDown(MouseButton button) const;
    [[nodiscard]] bool WasMousePressed(MouseButton button) const;
    [[nodiscard]] bool WasMouseReleased(MouseButton button) const;

    // Pointer position in window coordinates (from the top left).
    void SetMousePosition(f32 x, f32 y) { m_mouseX = x; m_mouseY = y; }
    [[nodiscard]] f32 MouseX() const { return m_mouseX; }
    [[nodiscard]] f32 MouseY() const { return m_mouseY; }
    [[nodiscard]] f32 MouseDeltaX() const { return m_mouseDeltaX; }
    [[nodiscard]] f32 MouseDeltaY() const { return m_mouseDeltaY; }
    [[nodiscard]] f32 WheelDelta() const { return m_wheelDelta; }

    // Maps an SDL_Scancode value to a Key (Key::Unknown for keys the engine does not use).
    static Key TranslateScancode(int sdlScancode);

private:
    static constexpr usize kKeyCount = static_cast<usize>(Key::Count);
    static constexpr usize kButtonCount = static_cast<usize>(MouseButton::Count);

    std::bitset<kKeyCount> m_keysDown;
    std::bitset<kKeyCount> m_keysPressed;
    std::bitset<kKeyCount> m_keysReleased;
    std::bitset<kButtonCount> m_buttonsDown;
    std::bitset<kButtonCount> m_buttonsPressed;
    std::bitset<kButtonCount> m_buttonsReleased;
    f32 m_mouseX = 0.0f;
    f32 m_mouseY = 0.0f;
    f32 m_mouseDeltaX = 0.0f;
    f32 m_mouseDeltaY = 0.0f;
    f32 m_wheelDelta = 0.0f;
};

} // namespace nova
