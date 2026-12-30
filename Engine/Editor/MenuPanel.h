#pragma once

#include <string>
#include <vector>

#include "Core/Types.h"

namespace nova {

// A rectangle in menu pixels: the menu is made of big square pixels, each MenuPanel::pixel screen pixels wide.
struct MenuBox {
    i32 x = 0;
    i32 y = 0;
    i32 width = 0;
    i32 height = 0;

    [[nodiscard]] bool Contains(i32 px, i32 py) const { return px >= x && px < x + width && py >= y && py < y + height; }
};

// The game's menu as the editor draws it (Esc, see PauseMenu). The runtime decides what is where; drawing
// changes nothing.
struct MenuPanel {
    enum class RowKind : u8 { Button, Choice, Switch, Slider };
    struct Row {
        std::string label;
        std::string value; // of a choice or a slider
        RowKind kind = RowKind::Button;
        bool enabled = true;
        bool on = false; // a switch
        f32 fill = 0.0f; // a slider, 0..1
        MenuBox box;
        MenuBox control; // the switch, the slider's track, or the choice with its arrows
    };
    std::string title;
    std::vector<Row> rows;
    size_t selected = 0;
    std::vector<std::string> note; // about the selected row, at most two lines
    MenuBox frame;
    i32 pixel = 1;      // screen pixels per menu pixel
    f64 seconds = 0.0;  // since it opened
    bool world = true;  // the game goes on behind it (playing together)
};

} // namespace nova
