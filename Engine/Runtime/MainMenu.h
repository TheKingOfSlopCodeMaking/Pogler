#pragma once

#include "Core/Types.h"

namespace nova {

struct MenuRect {
    f32 x = 0.0f; // pixels from the top left of the window
    f32 y = 0.0f;
    f32 width = 0.0f;
    f32 height = 0.0f;

    [[nodiscard]] bool Contains(f32 px, f32 py) const { return px >= x && px < x + width && py >= y && py < y + height; }
};

struct MenuLayout {
    MenuRect background; // fills the window, what does not fit is cut off evenly on both sides
    MenuRect play;       // in the middle of the left side
};

// Aspects: width / height of the two pictures.
MenuLayout LayOutMenu(f32 windowWidth, f32 windowHeight, f32 backgroundAspect, f32 playAspect);

// The main menu: a picture and a PLAY button. Knows nothing about the window or the renderer.
class MainMenu {
public:
    struct Pointer {
        f32 x = -1.0f; // pixels, like the layout
        f32 y = -1.0f;
        bool pressed = false;  // the left button went down in this frame
        bool released = false; // and up
    };

    // A click counts when it begins and ends on the button; `enter` counts at once.
    void Update(const MenuLayout& layout, const Pointer& pointer, bool enter, f64 deltaSeconds);

    // PLAY was chosen (and stays chosen), and how long ago.
    [[nodiscard]] bool PlayChosen() const { return m_chosen; }
    [[nodiscard]] f64 SecondsSincePlay() const { return m_waited; }
    [[nodiscard]] bool Hovered() const { return m_hovered; }
    // The button as it is to be shown now: grows a little under the pointer, sinks when pressed.
    [[nodiscard]] MenuRect PlayRect(const MenuLayout& layout) const;
    [[nodiscard]] f32 PlayBrightness() const; // 1 = as painted; pulses while the world still loads

private:
    bool m_hovered = false;
    bool m_held = false; // pressed on the button and not released yet
    bool m_chosen = false;
    f64 m_waited = 0.0; // seconds since PLAY was chosen
    f32 m_grown = 0.0f; // 0 = at rest .. 1 = under the pointer
};

} // namespace nova
