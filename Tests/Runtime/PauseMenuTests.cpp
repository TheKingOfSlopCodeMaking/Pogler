#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <string_view>

#include "Runtime/PauseMenu.h"
#include "Runtime/PlayScript.h"

using namespace nova;
using Action = PauseMenu::Action;

namespace {

constexpr Extent2D kScreen{1920, 1080};

PauseMenu::Choices Everything() {
    PauseMenu::Choices c;
    c.resolutions = {{2560, 1440}, {1920, 1080}, {1600, 900}, {1280, 720}};
    c.support = {.dlss = true, .maxGeneratedFrames = 3, .hdr = true, .peakNits = 800.0f};
    c.rayTracing = true;
    return c;
}

PauseMenu::Choices Nothing() {
    PauseMenu::Choices c;
    c.resolutions = {{1600, 900}};
    c.support = {.dlssNote = "no card", .frameGenerationNote = "no card either", .hdrNote = "no screen"};
    return c;
}

// Works the menu like a player.
struct Hand {
    PauseMenu menu;
    Settings settings;
    Extent2D screen = kScreen;

    explicit Hand(PauseMenu::Choices choices = Everything()) { menu.Open(settings, std::move(choices)); }

    Action Press(const PauseMenu::Keys& keys) { return menu.Update(keys, {}, screen, 0.016, settings); }
    [[nodiscard]] MenuPanel Panel() const { return menu.Describe(settings, screen); }
    [[nodiscard]] size_t RowOf(std::string_view label) const {
        const MenuPanel panel = Panel();
        const auto at = std::ranges::find(panel.rows, label, &MenuPanel::Row::label);
        REQUIRE(at != panel.rows.end());
        return static_cast<size_t>(at - panel.rows.begin());
    }
    [[nodiscard]] MenuPanel::Row Row(std::string_view label) const { return Panel().rows[RowOf(label)]; }
    void Select(std::string_view label) {
        for (size_t i = 0; i < 20 && Panel().selected != RowOf(label); ++i) {
            Press({.down = true});
        }
        REQUIRE(Panel().selected == RowOf(label));
    }
    Action Enter(std::string_view label) {
        Select(label);
        return Press({.enter = true});
    }
    // A click in the middle of a box, or `across` of its width from the left.
    Action Click(const MenuBox& box, f32 across = 0.5f) {
        const f32 pixel = static_cast<f32>(Panel().pixel);
        PauseMenu::Pointer p{.x = (static_cast<f32>(box.x) + static_cast<f32>(box.width) * across) * pixel,
                             .y = (static_cast<f32>(box.y) + static_cast<f32>(box.height) * 0.5f) * pixel,
                             .pressed = true,
                             .down = true};
        const Action first = menu.Update({}, p, screen, 0.016, settings);
        CHECK(first == Action::None); // a click counts when it ends
        p.pressed = p.down = false;
        p.released = true;
        return menu.Update({}, p, screen, 0.016, settings);
    }
};

} // namespace

TEST_CASE("Esc closes the menu, and leads back from its pages", "[runtime][pausemenu]") {
    Hand hand;
    REQUIRE(hand.menu.IsOpen());
    CHECK(hand.Panel().title == "PAUSED");
    CHECK(hand.Enter("GRAPHICS") == Action::None);
    CHECK(hand.Panel().title == "GRAPHICS");
    CHECK(hand.Press({.back = true}) == Action::None);
    CHECK(hand.Panel().title == "PAUSED");
    CHECK(hand.Panel().selected == hand.RowOf("GRAPHICS")); // where it was left
    CHECK(hand.Press({.back = true}) == Action::Resume);
    CHECK_FALSE(hand.menu.IsOpen());
    CHECK(hand.Press({.enter = true}) == Action::None);
}

TEST_CASE("The buttons of the first page", "[runtime][pausemenu]") {
    CHECK(Hand().Enter("RESUME") == Action::Resume);
    CHECK(Hand().Enter("SAVE WORLD") == Action::SaveWorld);
    CHECK(Hand().Enter("QUIT GAME") == Action::Quit);
    PauseMenu::Choices guest = Everything();
    guest.canSave = false;
    CHECK(Hand(guest).Enter("SAVE WORLD") == Action::None);
}

TEST_CASE("Switches, choices and sliders by keyboard", "[runtime][pausemenu]") {
    Hand hand;
    hand.Enter("GRAPHICS");
    hand.Select("Ray tracing");
    hand.Press({.enter = true});
    CHECK_FALSE(hand.settings.rayTracing);
    hand.Press({.right = true});
    CHECK(hand.settings.rayTracing);

    hand.Select("NVIDIA DLSS");
    hand.Press({.right = true});
    CHECK(hand.settings.dlss == DlssMode::Quality);
    hand.Press({.left = true});
    hand.Press({.left = true}); // round to the end of the list
    CHECK(hand.settings.dlss == DlssMode::Native);
    CHECK_FALSE(hand.Row("Render scale").enabled); // DLSS decides
    hand.Press({.right = true});
    CHECK(hand.settings.dlss == DlssMode::Off);

    hand.Select("Frame generation");
    for (const u32 expected : {1u, 2u, 3u, 0u}) {
        hand.Press({.right = true});
        CHECK(hand.settings.generatedFrames == expected);
    }

    hand.Select("Render scale");
    for (int i = 0; i < 30; ++i) {
        hand.Press({.left = true});
    }
    CHECK(hand.settings.renderScale == 50); // stops at its end
    hand.Press({.enter = true});
    CHECK(hand.settings.renderScale == 50);
}

TEST_CASE("What the computer cannot do is shown with the reason and does nothing", "[runtime][pausemenu]") {
    Hand hand(Nothing());
    const Settings before = hand.settings;
    hand.Enter("GRAPHICS");
    for (const std::string_view label : {"NVIDIA DLSS", "Frame generation", "Ray tracing"}) {
        CAPTURE(label);
        CHECK_FALSE(hand.Row(label).enabled);
        hand.Select(label);
        hand.Press({.right = true});
        hand.Press({.enter = true});
        hand.Click(hand.Row(label).box);
    }
    CHECK(hand.settings == before);
    hand.Select("NVIDIA DLSS");
    REQUIRE(hand.Panel().note.size() == 1);
    CHECK(hand.Panel().note[0] == "no card");
    hand.Press({.back = true});
    hand.Enter("DISPLAY");
    CHECK_FALSE(hand.Row("HDR").enabled);
    CHECK_FALSE(hand.Row("HDR brightness").enabled);
    hand.Click(hand.Row("HDR").box);
    CHECK(hand.settings == before);
}

TEST_CASE("The window changes only with APPLY", "[runtime][pausemenu]") {
    Hand hand;
    hand.Enter("DISPLAY");
    CHECK_FALSE(hand.Row("APPLY").enabled);
    hand.Select("Resolution");
    CHECK(hand.Row("Resolution").value == "1600 x 900");
    hand.Press({.right = true}); // larger
    CHECK(hand.Row("Resolution").value == "1920 x 1080");
    hand.Select("Mode");
    hand.Press({.right = true});
    CHECK(hand.settings == Settings{});
    CHECK(hand.Enter("APPLY") == Action::ApplyWindow);
    CHECK(hand.settings.fullscreen);
    CHECK(hand.settings.width == 1920);
    CHECK(hand.settings.height == 1080);
    CHECK_FALSE(hand.Row("APPLY").enabled);
}

TEST_CASE("A window of a size of its own is in the list too", "[runtime][pausemenu]") {
    Settings settings;
    settings.width = 1700;
    settings.height = 1000;
    PauseMenu menu;
    menu.Open(settings, Everything());
    menu.Update({.down = true}, {}, kScreen, 0.016, settings);
    menu.Update({.enter = true}, {}, kScreen, 0.016, settings);
    const MenuPanel panel = menu.Describe(settings, kScreen);
    REQUIRE(panel.title == "DISPLAY");
    CHECK(panel.rows[1].value == "1700 x 1000");
    // Switched to another size without the menu (F11).
    settings.fullscreen = true;
    settings.width = 2560;
    settings.height = 1440;
    menu.Refresh(settings, Everything());
    CHECK(menu.Describe(settings, kScreen).rows[1].value == "2560 x 1440");
    CHECK(menu.Describe(settings, kScreen).rows[0].value == "Full screen");
}

TEST_CASE("The menu by mouse", "[runtime][pausemenu]") {
    Hand hand;
    CHECK(hand.Click(hand.Row("DISPLAY").box) == Action::None);
    CHECK(hand.Panel().title == "DISPLAY");
    hand.Click(hand.Row("V-Sync").box);
    CHECK_FALSE(hand.settings.vsync);
    hand.Click(hand.Row("Frame limit").control, 0.97f);
    CHECK(hand.settings.frameLimit == 30);
    hand.Click(hand.Row("Frame limit").control, 0.03f);
    CHECK(hand.settings.frameLimit == 0);
    hand.Click(hand.Row("HDR").box);
    CHECK(hand.settings.hdr);
    hand.Click(hand.Row("HDR brightness").control, 1.0f);
    CHECK(hand.settings.paperWhite == 500);
    hand.Click(hand.Row("BACK").box);
    CHECK(hand.Panel().title == "PAUSED");

    // Down on one button, up on another: nothing.
    const f32 pixel = static_cast<f32>(hand.Panel().pixel);
    const auto at = [&](std::string_view label) {
        const MenuBox b = hand.Row(label).box;
        return PauseMenu::Pointer{.x = static_cast<f32>(b.x + 5) * pixel, .y = static_cast<f32>(b.y + 5) * pixel};
    };
    PauseMenu::Pointer p = at("RESUME");
    p.pressed = p.down = true;
    CHECK(hand.menu.Update({}, p, kScreen, 0.016, hand.settings) == Action::None);
    p = at("QUIT GAME");
    p.released = true;
    CHECK(hand.menu.Update({}, p, kScreen, 0.016, hand.settings) == Action::None);
    CHECK(hand.menu.IsOpen());
}

TEST_CASE("The mouse selects when it moves, not where it lies when the menu opens", "[runtime][pausemenu]") {
    Hand hand;
    const f32 pixel = static_cast<f32>(hand.Panel().pixel);
    const MenuBox box = hand.Row("GRAPHICS").box;
    PauseMenu::Pointer p{.x = static_cast<f32>(box.x + 50) * pixel, .y = static_cast<f32>(box.y + 5) * pixel};
    hand.menu.Update({}, p, kScreen, 0.016, hand.settings);
    CHECK(hand.Panel().selected == hand.RowOf("RESUME"));
    p.x += 3.0f;
    hand.menu.Update({}, p, kScreen, 0.016, hand.settings);
    CHECK(hand.Panel().selected == hand.RowOf("GRAPHICS"));
    hand.menu.Update({.down = true}, p, kScreen, 0.016, hand.settings); // the keyboard goes on from there
    hand.menu.Update({}, p, kScreen, 0.016, hand.settings);
    CHECK(hand.Panel().selected == hand.RowOf("GAME"));
}

TEST_CASE("A slider follows the mouse while it is held", "[runtime][pausemenu]") {
    Hand hand;
    hand.Enter("GAME");
    const MenuBox track = hand.Row("Field of view").control;
    const f32 pixel = static_cast<f32>(hand.Panel().pixel);
    PauseMenu::Pointer p{.x = static_cast<f32>(track.x) * pixel, .y = static_cast<f32>(track.y + 4) * pixel, .pressed = true, .down = true};
    hand.menu.Update({}, p, kScreen, 0.016, hand.settings);
    CHECK(hand.settings.fieldOfView == 50);
    p.pressed = false;
    p.x = static_cast<f32>(track.x + track.width + 500) * pixel; // far beyond, and off the row
    p.y = 0.0f;
    hand.menu.Update({}, p, kScreen, 0.016, hand.settings);
    CHECK(hand.settings.fieldOfView == 110);
    p.down = false;
    p.released = true;
    hand.menu.Update({}, p, kScreen, 0.016, hand.settings);
    p.released = false;
    p.x = static_cast<f32>(track.x) * pixel;
    hand.menu.Update({}, p, kScreen, 0.016, hand.settings);
    CHECK(hand.settings.fieldOfView == 110); // let go
}

TEST_CASE("The menu fits every window, and its explanations fit into two lines", "[runtime][pausemenu]") {
    for (const Extent2D screen : {Extent2D{1280, 720}, Extent2D{1600, 900}, Extent2D{1920, 1080}, Extent2D{2560, 1440}, Extent2D{3840, 2160},
                                  Extent2D{3440, 1440}, Extent2D{1366, 768}, Extent2D{800, 600}, Extent2D{800, 1200}}) {
        for (const std::string_view page : {"", "DISPLAY", "GRAPHICS", "GAME"}) {
            for (const bool able : {true, false}) {
                Hand hand(able ? Everything() : Nothing());
                hand.screen = screen;
                if (!page.empty()) {
                    hand.Enter(page);
                }
                CAPTURE(screen.width, screen.height, page);
                const MenuPanel panel = hand.Panel();
                const i32 width = static_cast<i32>(screen.width) / panel.pixel, height = static_cast<i32>(screen.height) / panel.pixel;
                CHECK(panel.frame.x >= 0);
                CHECK(panel.frame.y >= 18); // room for the head
                CHECK(panel.frame.x + panel.frame.width <= width);
                CHECK(panel.frame.y + panel.frame.height <= height);
                for (size_t i = 0; i < panel.rows.size(); ++i) {
                    CHECK(hand.Panel().note.size() <= 2);
                    hand.Press({.down = true});
                }
            }
        }
    }
}

TEST_CASE("Text is broken at spaces", "[runtime][pausemenu]") {
    CHECK(WrapText("", 10).empty());
    CHECK(WrapText("short", 10) == std::vector<std::string>{"short"});
    CHECK(WrapText("one two three", 7) == std::vector<std::string>{"one two", "three"});
    CHECK(WrapText("one two three", 8) == std::vector<std::string>{"one two", "three"});
    CHECK(WrapText("abcdefgh", 3) == std::vector<std::string>{"abc", "def", "gh"});
}

TEST_CASE("A play script works the menu", "[runtime][pausemenu]") {
    auto script = PlayScript::Parse("Esc, Down 0.1, Enter");
    REQUIRE(script);
    CHECK(script->Next(0.05).menu.escape);
    CHECK(script->Next(0.05).menu.down);
    CHECK_FALSE(script->Next(0.05).menu.down); // held, but pressed only once
    CHECK(script->Next(0.05).menu.enter);
    CHECK(script->Done());
}
