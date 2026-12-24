#include "Platform/Input.h"

#include <SDL3/SDL.h>

namespace nova {
namespace {

constexpr usize Index(Key key) {
    return static_cast<usize>(key);
}
constexpr usize Index(MouseButton button) {
    return static_cast<usize>(button);
}

Key Offset(Key first, int offset) {
    return static_cast<Key>(static_cast<int>(first) + offset);
}

MouseButton TranslateMouseButton(Uint8 sdlButton, bool& valid) {
    valid = true;
    switch (sdlButton) {
    case SDL_BUTTON_LEFT: return MouseButton::Left;
    case SDL_BUTTON_MIDDLE: return MouseButton::Middle;
    case SDL_BUTTON_RIGHT: return MouseButton::Right;
    case SDL_BUTTON_X1: return MouseButton::X1;
    case SDL_BUTTON_X2: return MouseButton::X2;
    default: valid = false; return MouseButton::Left;
    }
}

} // namespace

void Input::BeginFrame() {
    m_keysPressed.reset();
    m_keysReleased.reset();
    m_buttonsPressed.reset();
    m_buttonsReleased.reset();
    m_mouseDeltaX = 0.0f;
    m_mouseDeltaY = 0.0f;
    m_wheelDelta = 0.0f;
}

void Input::ProcessEvent(const SDL_Event& event) {
    switch (event.type) {
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP:
        if (!event.key.repeat) {
            SetKeyState(TranslateScancode(static_cast<int>(event.key.scancode)), event.key.down);
        }
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP: {
        bool valid = false;
        const MouseButton button = TranslateMouseButton(event.button.button, valid);
        if (valid) {
            SetMouseButtonState(button, event.button.down);
        }
        break;
    }
    case SDL_EVENT_MOUSE_MOTION:
        AddMouseDelta(event.motion.xrel, event.motion.yrel);
        SetMousePosition(event.motion.x, event.motion.y);
        break;
    case SDL_EVENT_MOUSE_WHEEL:
        AddWheelDelta(event.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -event.wheel.y : event.wheel.y);
        break;
    case SDL_EVENT_WINDOW_FOCUS_LOST:
        ResetAll();
        break;
    default:
        break;
    }
}

void Input::SetKeyState(Key key, bool down) {
    if (key == Key::Unknown || key == Key::Count) {
        return;
    }
    const usize i = Index(key);
    if (down && !m_keysDown[i]) {
        m_keysPressed[i] = true;
    } else if (!down && m_keysDown[i]) {
        m_keysReleased[i] = true;
    }
    m_keysDown[i] = down;
}

void Input::SetMouseButtonState(MouseButton button, bool down) {
    if (button == MouseButton::Count) {
        return;
    }
    const usize i = Index(button);
    if (down && !m_buttonsDown[i]) {
        m_buttonsPressed[i] = true;
    } else if (!down && m_buttonsDown[i]) {
        m_buttonsReleased[i] = true;
    }
    m_buttonsDown[i] = down;
}

void Input::AddMouseDelta(f32 dx, f32 dy) {
    m_mouseDeltaX += dx;
    m_mouseDeltaY += dy;
}

void Input::AddWheelDelta(f32 dy) {
    m_wheelDelta += dy;
}

void Input::ResetAll() {
    // Report releases for whatever was held so edge-triggered logic sees a clean "up".
    m_keysReleased |= m_keysDown;
    m_buttonsReleased |= m_buttonsDown;
    m_keysDown.reset();
    m_buttonsDown.reset();
    m_keysPressed.reset();
    m_buttonsPressed.reset();
}

bool Input::IsKeyDown(Key key) const {
    return key < Key::Count && m_keysDown[Index(key)];
}
bool Input::WasKeyPressed(Key key) const {
    return key < Key::Count && m_keysPressed[Index(key)];
}
bool Input::WasKeyReleased(Key key) const {
    return key < Key::Count && m_keysReleased[Index(key)];
}
bool Input::IsMouseDown(MouseButton button) const {
    return button < MouseButton::Count && m_buttonsDown[Index(button)];
}
bool Input::WasMousePressed(MouseButton button) const {
    return button < MouseButton::Count && m_buttonsPressed[Index(button)];
}
bool Input::WasMouseReleased(MouseButton button) const {
    return button < MouseButton::Count && m_buttonsReleased[Index(button)];
}

Key Input::TranslateScancode(int sc) {
    if (sc >= SDL_SCANCODE_A && sc <= SDL_SCANCODE_Z) {
        return Offset(Key::A, sc - SDL_SCANCODE_A);
    }
    if (sc >= SDL_SCANCODE_1 && sc <= SDL_SCANCODE_9) {
        return Offset(Key::Num1, sc - SDL_SCANCODE_1);
    }
    if (sc >= SDL_SCANCODE_F1 && sc <= SDL_SCANCODE_F12) {
        return Offset(Key::F1, sc - SDL_SCANCODE_F1);
    }
    switch (sc) {
    case SDL_SCANCODE_0: return Key::Num0;
    case SDL_SCANCODE_ESCAPE: return Key::Escape;
    case SDL_SCANCODE_SPACE: return Key::Space;
    case SDL_SCANCODE_RETURN: return Key::Enter;
    case SDL_SCANCODE_TAB: return Key::Tab;
    case SDL_SCANCODE_BACKSPACE: return Key::Backspace;
    case SDL_SCANCODE_DELETE: return Key::Delete;
    case SDL_SCANCODE_LSHIFT: return Key::LeftShift;
    case SDL_SCANCODE_RSHIFT: return Key::RightShift;
    case SDL_SCANCODE_LCTRL: return Key::LeftCtrl;
    case SDL_SCANCODE_RCTRL: return Key::RightCtrl;
    case SDL_SCANCODE_LALT: return Key::LeftAlt;
    case SDL_SCANCODE_RALT: return Key::RightAlt;
    case SDL_SCANCODE_LEFT: return Key::Left;
    case SDL_SCANCODE_RIGHT: return Key::Right;
    case SDL_SCANCODE_UP: return Key::Up;
    case SDL_SCANCODE_DOWN: return Key::Down;
    default: return Key::Unknown;
    }
}

} // namespace nova
