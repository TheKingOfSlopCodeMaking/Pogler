// The game's menu (Esc): big square pixels, in the colors of the main menu's picture, with its head looking
// over the frame.
#include <imgui.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <string_view>

#include "Editor/Editor.h"
#include "Editor/MenuPanel.h"

namespace nova {
namespace {

constexpr ImU32 kInk = IM_COL32(20, 14, 38, 255);
constexpr ImU32 kFrame = IM_COL32(88, 68, 200, 255);
constexpr ImU32 kFrameLight = IM_COL32(138, 120, 226, 255);
constexpr ImU32 kFrameDark = IM_COL32(56, 40, 142, 255);
constexpr ImU32 kInside = IM_COL32(28, 21, 52, 246);
constexpr ImU32 kGroove = IM_COL32(44, 34, 80, 255);
constexpr ImU32 kPaper = IM_COL32(255, 255, 255, 255);
constexpr ImU32 kSand = IM_COL32(222, 200, 172, 255); // the letters POGLER
constexpr ImU32 kText = IM_COL32(230, 226, 246, 255);
constexpr ImU32 kFaded = IM_COL32(118, 108, 156, 255);
constexpr ImU32 kGreen = IM_COL32(126, 200, 120, 255);
constexpr f32 kLetter = 13.0f; // the height the pixel font is made for

// '#' ink, 'o' white. The neck goes on behind the frame.
constexpr std::array<std::string_view, 24> kFace{
    "......##################......",
    "......#oooooooooooooooo#......",
    "...####oooooooooooooooo####...",
    "...#oooooooooooooooooooooo#...",
    "...#oooooooooooooooooooooo#...",
    "####ooooooooooooooo###oooo####",
    "#oooo######ooooo####o####oooo#",
    "#oooo#oooo#ooooo#ooooooo#oooo#",
    "#oooo#oooo##oooo###ooo###oooo#",
    "#oooo#######ooooo#######ooooo#",
    "#oooooooooooooooooooooooooooo#",
    "#oooooooooooooooooooooooooooo#",
    "#oo####oooooooooooooooo####oo#",
    "#oo#oo#oooooooooooooooo#oo#oo#",
    "#oo##o##################o##oo#",
    "#ooo#oooooooooooooooooooo#ooo#",
    "#ooo######################ooo#",
    "####oooooooooooooooooooooo####",
    "...#oooooooooooooooooooooo#...",
    "...########oooooooo########...",
    "..........#oooooooo#..........",
    "..........#oooooooo#..........",
    "..........#oooooooo#..........",
    "..........#oooooooo#..........",
};

// Draws in menu pixels.
struct Painter {
    ImDrawList* list;
    ImFont* font;
    f32 pixel;

    void Fill(i32 x, i32 y, i32 width, i32 height, ImU32 color) const {
        list->AddRectFilled(ImVec2(static_cast<f32>(x) * pixel, static_cast<f32>(y) * pixel),
                            ImVec2(static_cast<f32>(x + width) * pixel, static_cast<f32>(y + height) * pixel), color);
    }
    void Fill(const MenuBox& b, ImU32 color) const { Fill(b.x, b.y, b.width, b.height, color); }
    // With its corners cut off by `cut` pixels, in steps.
    void Rounded(const MenuBox& b, i32 cut, ImU32 color) const {
        for (i32 i = 0; i < cut; ++i) {
            Fill(b.x + cut - i, b.y + i, b.width - 2 * (cut - i), 1, color);
            Fill(b.x + cut - i, b.y + b.height - 1 - i, b.width - 2 * (cut - i), 1, color);
        }
        Fill(b.x, b.y + cut, b.width, b.height - 2 * cut, color);
    }
    [[nodiscard]] i32 Width(std::string_view text, i32 scale = 1) const {
        const ImVec2 size = font->CalcTextSizeA(kLetter * pixel * static_cast<f32>(scale), 1e6f, 0.0f, text.data(), text.data() + text.size());
        return static_cast<i32>(std::ceil(size.x / pixel));
    }
    void Text(i32 x, i32 y, std::string_view text, ImU32 color, i32 scale = 1) const {
        list->AddText(font, kLetter * pixel * static_cast<f32>(scale), ImVec2(static_cast<f32>(x) * pixel, static_cast<f32>(y) * pixel), color,
                      text.data(), text.data() + text.size());
    }
    void Face(i32 x, i32 y) const {
        for (size_t row = 0; row < kFace.size(); ++row) {
            const std::string_view line = kFace[row];
            for (size_t from = 0; from < line.size();) {
                const size_t to = std::min(line.find_first_not_of(line[from], from), line.size());
                if (line[from] != '.') {
                    Fill(x + static_cast<i32>(from), y + static_cast<i32>(row), static_cast<i32>(to - from), 1, line[from] == '#' ? kInk : kPaper);
                }
                from = to;
            }
        }
    }
    // A triangle of steps, 4 wide and 7 high.
    void Arrow(i32 x, i32 y, bool right, ImU32 color) const {
        for (i32 i = 0; i < 4; ++i) {
            Fill(right ? x + i : x + 3 - i, y + i, 1, 7 - 2 * i, color);
        }
    }
};

} // namespace

void Editor::DrawMenu(const MenuPanel& menu) {
    const ImVec2 screen = ImGui::GetMainViewport()->Size;
    ImDrawList* list = ImGui::GetForegroundDrawList();
    const Painter p{list, m_pixelFont ? m_pixelFont : ImGui::GetFont(), static_cast<f32>(menu.pixel)};

    // The game behind it gets darker, with the lines of an old screen.
    list->AddRectFilled(ImVec2(0, 0), screen, IM_COL32(14, 8, 34, 128));
    const f32 step = p.pixel * 3.0f;
    for (f32 y = 0.0f; y < screen.y; y += step) {
        list->AddRectFilled(ImVec2(0, y), ImVec2(screen.x, y + p.pixel), IM_COL32(10, 4, 28, 42));
    }

    const MenuBox& f = menu.frame;
    const i32 faceWidth = static_cast<i32>(kFace[0].size());
    p.Face(f.x + (f.width - faceWidth) / 2, f.y - 20);

    // The frame: ink, light above and left, dark below and right.
    p.Rounded({f.x + 3, f.y + 4, f.width, f.height}, 4, IM_COL32(8, 4, 20, 110)); // its shadow
    p.Rounded(f, 4, kInk);
    p.Rounded({f.x + 1, f.y + 1, f.width - 2, f.height - 2}, 3, kFrameDark);
    p.Rounded({f.x + 1, f.y + 1, f.width - 3, f.height - 3}, 3, kFrameLight);
    p.Rounded({f.x + 2, f.y + 2, f.width - 4, f.height - 4}, 2, kFrame);
    p.Rounded({f.x + 5, f.y + 5, f.width - 10, f.height - 10}, 1, kInk);
    p.Fill({f.x + 6, f.y + 6, f.width - 12, f.height - 12}, kInside);

    const i32 titleX = f.x + (f.width - p.Width(menu.title, 2)) / 2;
    p.Text(titleX + 1, f.y + 11, menu.title, kInk, 2);
    p.Text(titleX, f.y + 10, menu.title, kSand, 2);

    for (size_t i = 0; i < menu.rows.size(); ++i) {
        const MenuPanel::Row& r = menu.rows[i];
        const bool selected = i == menu.selected;
        const ImU32 text = !r.enabled ? kFaded : selected ? kPaper : kText;
        const i32 textY = r.box.y + 2;
        if (selected) {
            p.Rounded(r.box, 1, r.enabled ? kFrameDark : kGroove);
            if (std::fmod(menu.seconds, 0.8) < 0.55) {
                p.Arrow(r.box.x + 4, r.box.y + 5, true, r.enabled ? kSand : kFaded);
            }
        }
        const MenuBox& c = r.control;
        switch (r.kind) {
        case MenuPanel::RowKind::Button:
            p.Text(r.box.x + (r.box.width - p.Width(r.label)) / 2, textY, r.label, text);
            continue;
        case MenuPanel::RowKind::Choice:
            p.Text(c.x + (c.width - p.Width(r.value)) / 2, textY, r.value, r.enabled ? (selected ? kSand : kText) : kFaded);
            if (r.enabled) {
                p.Arrow(c.x + 4, c.y + 3, false, selected ? kPaper : kFrameLight);
                p.Arrow(c.x + c.width - 8, c.y + 3, true, selected ? kPaper : kFrameLight);
            }
            break;
        case MenuPanel::RowKind::Switch: {
            p.Rounded(c, 1, kInk);
            p.Fill({c.x + 1, c.y + 1, c.width - 2, c.height - 2}, r.on ? kGreen : kGroove);
            p.Fill({r.on ? c.x + c.width - 11 : c.x + 1, c.y + 1, 10, c.height - 2}, r.enabled ? kPaper : kFaded);
            const std::string_view word = r.on ? "ON" : "OFF";
            p.Text(c.x - 8 - p.Width(word), textY, word, r.enabled ? (r.on ? kGreen : kText) : kFaded);
            break;
        }
        case MenuPanel::RowKind::Slider: {
            constexpr i32 kBlocks = 20;
            const i32 lit = static_cast<i32>(std::lround(r.fill * static_cast<f32>(kBlocks)));
            p.Fill({c.x - 1, c.y, c.width + 1, c.height}, kInk);
            for (i32 b = 0; b < kBlocks; ++b) {
                const ImU32 color = b >= lit ? kGroove : !r.enabled ? kFaded : selected ? kSand : kFrameLight;
                p.Fill(c.x + b * (c.width / kBlocks), c.y + 1, c.width / kBlocks - 1, c.height - 2, color);
            }
            p.Text(c.x - 9 - p.Width(r.value), textY, r.value, r.enabled ? kText : kFaded);
            break;
        }
        }
        p.Text(r.box.x + 13, textY, r.label, text);
    }

    const i32 noteY = f.y + f.height - 35;
    p.Fill(f.x + 12, noteY, f.width - 24, 1, kGroove);
    for (size_t i = 0; i < menu.note.size() && i < 2; ++i) {
        p.Text(f.x + (f.width - p.Width(menu.note[i])) / 2, noteY + 2 + static_cast<i32>(i) * 12, menu.note[i], kFrameLight);
    }
}

void Editor::DrawFps(std::string_view text) const {
    const f32 pixel = std::max(1.0f, std::round(ImGui::GetMainViewport()->Size.y / 540.0f));
    const Painter p{ImGui::GetForegroundDrawList(), m_pixelFont ? m_pixelFont : ImGui::GetFont(), pixel};
    p.Fill(4, 4, p.Width(text) + 8, 15, IM_COL32(20, 14, 38, 170));
    p.Text(8, 5, text, kGreen);
}

} // namespace nova
