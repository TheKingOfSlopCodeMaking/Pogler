#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "Core/Types.h"
#include "Editor/MenuPanel.h"
#include "Renderer/DisplayOptions.h"
#include "Runtime/Settings.h"

namespace nova {

// Breaks a text at spaces into lines of at most `columns` characters.
std::vector<std::string> WrapText(std::string_view text, size_t columns);

// The menu that Esc opens during the game: pages of buttons, choices, switches and sliders that change the
// settings at once (only the window waits for APPLY). For the mouse and for the keyboard. Knows neither the
// window nor the renderer: it says what was chosen, the application does it.
class PauseMenu {
public:
    // What can be chosen here and now.
    struct Choices {
        std::vector<Extent2D> resolutions; // of the screen, largest first; never empty
        DisplaySupport support;
        bool rayTracing = false;
        bool online = false;  // playing together: the game cannot stop
        bool canSave = true;
    };
    struct Keys { // pressed in this frame
        bool up = false, down = false, left = false, right = false;
        bool enter = false;
        bool back = false; // Esc
    };
    struct Pointer {
        f32 x = -1.0f; // screen pixels
        f32 y = -1.0f;
        bool pressed = false; // the left button went down in this frame
        bool down = false;
        bool released = false;
    };
    enum class Action : u8 { None, Resume, SaveWorld, ApplyWindow, Quit };

    void Open(const Settings& settings, Choices choices);
    void Close() { m_open = false; }
    [[nodiscard]] bool IsOpen() const { return m_open; }
    [[nodiscard]] f64 Seconds() const { return m_seconds; } // since it opened
    // While it is open: other things can be chosen now, or the window was changed without the menu.
    void Refresh(const Settings& settings, Choices choices);
    void SetSupport(const DisplaySupport& support) { m_choices.support = support; }

    // Moves, changes `settings`, and returns what else is to be done. Resume has closed the menu already;
    // ApplyWindow has put the window's size and mode into the settings.
    Action Update(const Keys& keys, const Pointer& pointer, Extent2D screen, f64 deltaSeconds, Settings& settings);

    [[nodiscard]] MenuPanel Describe(const Settings& settings, Extent2D screen) const;

private:
    enum class Page : u8 { Main, Display, Graphics, Game };
    enum class Item : u8 {
        Resume, OpenDisplay, OpenGraphics, OpenGame, Save, Quit, // the first page
        Mode, Resolution, Apply, VSync, FrameLimit, Hdr, PaperWhite, ShowFps,
        Dlss, FrameGeneration, RenderScale, RayTracing, AmbientOcclusion, IndirectLight, Bloom,
        FieldOfView, Sensitivity, InvertMouse, Music,
        Back,
    };
    struct Row {
        Item item;
        MenuPanel::Row shown;
        std::string note;
    };
    [[nodiscard]] std::vector<Row> Rows(const Settings& settings) const;
    [[nodiscard]] static std::string_view Title(Page page);
    [[nodiscard]] static i32 PixelSize(Extent2D screen);
    // Places the rows on the screen and returns the frame around them.
    static MenuBox LayOut(std::vector<Row>& rows, Extent2D screen);
    void Turn(Item item, i32 steps, Settings& settings); // a choice, a switch or a slider
    Action Press(Item item, Settings& settings);
    void Show(Page page);
    void TakeWindow(const Settings& settings); // as it is, nothing chosen yet
    [[nodiscard]] bool WindowChanged(const Settings& settings) const;

    bool m_open = false;
    Page m_page = Page::Main;
    size_t m_selected = 0;
    size_t m_mainSelected = 0; // where to return to
    Choices m_choices;
    // The window as chosen but not applied yet.
    bool m_fullscreen = false;
    size_t m_resolution = 0;
    std::optional<size_t> m_held; // the row the left button went down on
    std::optional<std::pair<f32, f32>> m_pointer; // where it was; none yet = the menu has just opened
    f64 m_seconds = 0.0;
};

} // namespace nova
