#pragma once

#include <optional>
#include <string>
#include <vector>

#include "Core/Types.h"

namespace nova {

// The chat as the editor draws it: a see-through box in the middle of the left side. The runtime fills
// it every frame and does what was entered after Editor::Update.
struct ChatPanel {
    struct Line {
        std::string text;
        u32 color = 0xFFFFFFFF; // ABGR (ImGui)
        f32 opacity = 1.0f;     // lines fade away while the chat is closed
    };
    std::vector<Line> lines; // oldest first
    bool open = false;       // typing
    const std::vector<std::string>* history = nullptr; // up and down go through it
    std::vector<std::string> commands;                 // Tab completes them

    std::optional<std::string> entered; // Enter was pressed
    bool close = false;                 // Esc, or Enter
};

} // namespace nova
