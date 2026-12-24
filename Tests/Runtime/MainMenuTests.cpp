#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <filesystem>

#include "Platform/Image.h"
#include "Renderer/ImagePass.h"
#include "Runtime/MainMenu.h"

using namespace nova;
using Catch::Approx;

namespace {
constexpr f32 kAspect = 2289.0f / 1306.0f; // UI/Menu.png and UI/Play_button.png
} // namespace

TEST_CASE("The menu picture fills every window, PLAY sits in the middle of the left side", "[runtime][menu]") {
    constexpr std::array<std::array<f32, 2>, 5> windows{{{1600, 900}, {1280, 720}, {3440, 1440}, {800, 1200}, {64, 64}}};
    for (const auto& [w, h] : windows) {
        CAPTURE(w, h);
        const MenuLayout m = LayOutMenu(w, h, kAspect, kAspect);
        CHECK(m.background.x <= 0.01f);
        CHECK(m.background.y <= 0.01f);
        CHECK(m.background.x + m.background.width >= w - 0.01f);
        CHECK(m.background.y + m.background.height >= h - 0.01f);
        CHECK(m.background.width / m.background.height == Approx(kAspect)); // never stretched
        CHECK(m.play.width / m.play.height == Approx(kAspect));
        CHECK(m.play.y + m.play.height * 0.5f == Approx(h * 0.5f));
        CHECK(m.play.x > 0.0f);
        CHECK(m.play.x + m.play.width < w * 0.3f);
        CHECK(m.play.y > 0.0f);
    }
}

TEST_CASE("PLAY needs a whole click on the button", "[runtime][menu]") {
    const MenuLayout layout = LayOutMenu(1600, 900, kAspect, kAspect);
    const f32 x = layout.play.x + layout.play.width * 0.5f, y = 450.0f;
    MainMenu menu;
    menu.Update(layout, {.x = x, .y = y}, false, 0.016);
    CHECK(menu.Hovered());
    CHECK_FALSE(menu.PlayChosen());

    SECTION("pressed and released on it") {
        menu.Update(layout, {.x = x, .y = y, .pressed = true}, false, 0.016);
        CHECK_FALSE(menu.PlayChosen()); // not before the button is up: the game must not see a held button
        menu.Update(layout, {.x = x, .y = y, .released = true}, false, 0.016);
        CHECK(menu.PlayChosen());
        menu.Update(layout, {.x = 1200, .y = 100}, false, 0.016);
        CHECK(menu.PlayChosen()); // stays chosen while the world loads
    }
    SECTION("a quick click within one frame") {
        menu.Update(layout, {.x = x, .y = y, .pressed = true, .released = true}, false, 0.016);
        CHECK(menu.PlayChosen());
    }
    SECTION("dragged away before the release") {
        menu.Update(layout, {.x = x, .y = y, .pressed = true}, false, 0.016);
        menu.Update(layout, {.x = 1200, .y = 100, .released = true}, false, 0.016);
        CHECK_FALSE(menu.PlayChosen());
    }
    SECTION("pressed elsewhere, released on it") {
        menu.Update(layout, {.x = 1200, .y = 100, .pressed = true}, false, 0.016);
        menu.Update(layout, {.x = x, .y = y, .released = true}, false, 0.016);
        CHECK_FALSE(menu.PlayChosen());
    }
    SECTION("Enter") {
        menu.Update(layout, {}, true, 0.016);
        CHECK(menu.PlayChosen());
    }
}

TEST_CASE("PLAY grows under the pointer around its own middle", "[runtime][menu]") {
    const MenuLayout layout = LayOutMenu(1600, 900, kAspect, kAspect);
    MainMenu menu;
    CHECK(menu.PlayRect(layout).width == Approx(layout.play.width));
    CHECK(menu.PlayBrightness() == 1.0f); // as painted
    for (int i = 0; i < 30; ++i) {
        menu.Update(layout, {.x = layout.play.x + 5.0f, .y = 450.0f}, false, 0.016);
    }
    const MenuRect grown = menu.PlayRect(layout);
    CHECK(grown.width > layout.play.width * 1.05f);
    CHECK(grown.x + grown.width * 0.5f == Approx(layout.play.x + layout.play.width * 0.5f));
    CHECK(grown.x >= 0.0f);
}

TEST_CASE("The menu's pictures load", "[platform][menu]") {
    const std::filesystem::path ui = std::filesystem::path(NOVA_PROJECT_DIR) / "UI";
    for (const char* name : {"Menu.png", "Play_button.png"}) {
        CAPTURE(name);
        const auto image = LoadPng(ui / name);
        REQUIRE(image.has_value());
        CHECK(image->width == 2289);
        CHECK(image->height == 1306);
        CHECK(image->rgba.size() == size_t{2289} * 1306 * 4);
    }
    // The middle of the button is white paper between the letters.
    const auto button = LoadPng(ui / "Play_button.png");
    const size_t at = (size_t{250} * 2289 + 1144) * 4;
    CHECK(button->rgba[at] > 250);
    CHECK(button->rgba[at + 3] == 255);
    CHECK_FALSE(LoadPng(ui / "missing.png").has_value());
}

TEST_CASE("Smaller copies of a picture average it", "[renderer][menu]") {
    // Four pixels: red, green, blue and a white one that is fully transparent.
    const std::array<u8, 16> pixels{255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 255, 0};
    const auto levels = BuildMips(2, 2, pixels);
    REQUIRE(levels.size() == 2);
    CHECK(levels[0].rgba[12] == 0); // transparent pixels bring no color with them
    CHECK(levels[1].width == 1);
    CHECK(levels[1].rgba == std::vector<u8>{64, 64, 64, 191});
    CHECK(BuildMips(5, 3, std::vector<u8>(60, 200)).size() == 3); // 5x3, 2x1, 1x1
}
