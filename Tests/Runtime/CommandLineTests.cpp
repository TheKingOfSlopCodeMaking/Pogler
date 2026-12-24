#include <catch2/catch_test_macros.hpp>

#include <array>
#include <string_view>

#include "Runtime/CommandLine.h"

using nova::ParseCommandLine;

TEST_CASE("No arguments gives defaults", "[runtime][cli]") {
    const auto o = ParseCommandLine({});
    CHECK(o.errors.empty());
    CHECK_FALSE(o.useWarp);
    CHECK(o.vsync);
    CHECK(o.maxFrames == 0);
    CHECK(o.width == 1600);
    CHECK(o.height == 900);
}

TEST_CASE("Flags and values are parsed", "[runtime][cli]") {
    constexpr std::array<std::string_view, 8> args = {"--warp", "--no-vsync", "--frames", "120",
                                                      "--width", "1280",      "--height", "720"};
    const auto o = ParseCommandLine(args);
    CHECK(o.errors.empty());
    CHECK(o.useWarp);
    CHECK_FALSE(o.vsync);
    CHECK(o.maxFrames == 120);
    CHECK(o.width == 1280);
    CHECK(o.height == 720);
}

TEST_CASE("GPU validation implies the debug layer", "[runtime][cli]") {
    constexpr std::array<std::string_view, 2> args = {"--no-debug-layer", "--gpu-validation"};
    const auto o = ParseCommandLine(args);
    CHECK(o.gpuValidation);
    CHECK(o.debugLayer);
}

TEST_CASE("Bad input is reported, not ignored", "[runtime][cli]") {
    constexpr std::array<std::string_view, 6> args = {"--bogus", "--frames", "abc", "--width", "10", "--height"};
    const auto o = ParseCommandLine(args);
    REQUIRE(o.errors.size() == 4);
}

TEST_CASE("The blast option parses four numbers in meters", "[runtime][cli]") {
    constexpr std::array<std::string_view, 5> good = {"--blast", "1.5", "-2", "0.25", "1"};
    const auto ok = ParseCommandLine(good);
    CHECK(ok.errors.empty());
    REQUIRE(ok.blasts.size() == 1);
    CHECK(ok.blasts[0][0] == 1.5f);
    CHECK(ok.blasts[0][1] == -2.0f);
    CHECK(ok.blasts[0][3] == 1.0f);

    constexpr std::array<std::string_view, 5> commaDecimal = {"--blast", "1,5", "0", "0", "1"};
    CHECK_FALSE(ParseCommandLine(commaDecimal).errors.empty()); // '.' is the only decimal separator
    constexpr std::array<std::string_view, 3> tooFew = {"--blast", "1", "2"};
    CHECK_FALSE(ParseCommandLine(tooFew).errors.empty());
}

TEST_CASE("The debug view option selects a view", "[runtime][cli]") {
    constexpr std::array<std::string_view, 2> ssao = {"--debug-view", "ssao"};
    CHECK(ParseCommandLine(ssao).debugView == 1);
    constexpr std::array<std::string_view, 2> bloom = {"--debug-view", "bloom"};
    CHECK(ParseCommandLine(bloom).debugView == 2);
    constexpr std::array<std::string_view, 2> noTaa = {"--debug-view", "notaa"};
    CHECK(ParseCommandLine(noTaa).debugView == 3);
    constexpr std::array<std::string_view, 2> bad = {"--debug-view", "fog"};
    const auto o = ParseCommandLine(bad);
    CHECK(o.debugView == 0);
    CHECK_FALSE(o.errors.empty());
}

TEST_CASE("Editor and ray tracing switches", "[runtime][cli]") {
    CHECK_FALSE(ParseCommandLine({}).showEditor);
    CHECK_FALSE(ParseCommandLine({}).noRayTracing);
    constexpr std::array<std::string_view, 2> args = {"--editor", "--no-rt"};
    const auto o = ParseCommandLine(args);
    CHECK(o.showEditor);
    CHECK(o.noRayTracing);
    CHECK(o.errors.empty());
}

TEST_CASE("The place option takes a file and a position", "[runtime][cli]") {
    constexpr std::array<std::string_view, 8> args{"--place", "a.rhai", "1.5", "-20", "--place", "b.nvm", "0", "3"};
    const auto options = nova::ParseCommandLine(args);
    REQUIRE(options.errors.empty());
    REQUIRE(options.placedModels.size() == 2);
    CHECK(options.placedModels[0] == nova::CommandLineOptions::PlacedModel{"a.rhai", 1.5f, -20.0f});
    constexpr std::array<std::string_view, 3> bad{"--place", "a.rhai", "here"};
    CHECK_FALSE(nova::ParseCommandLine(bad).errors.empty());
}

TEST_CASE("The time option takes an hour of the day", "[runtime][cli]") {
    CHECK(nova::ParseCommandLine({}).hour == 12.0f);
    constexpr std::array<std::string_view, 2> evening{"--time", "21.5"};
    CHECK(nova::ParseCommandLine(evening).hour == 21.5f);
    CHECK(nova::ParseCommandLine(evening).errors.empty());
    for (const std::string_view value : {"24", "-1", "night", "nan"}) {
        const std::array<std::string_view, 2> bad{"--time", value};
        const auto options = nova::ParseCommandLine(bad);
        CHECK(options.hour == 12.0f);
        CHECK_FALSE(options.errors.empty());
    }
}

TEST_CASE("Scripted pours and debris shots are parsed", "[runtime][cli]") {
    constexpr std::array<std::string_view, 7> args{"--pour", "1.5", "2", "-3", "0.15", "--shoot-debris", "12"};
    const auto options = nova::ParseCommandLine(args);
    CHECK(options.errors.empty());
    REQUIRE(options.pours.size() == 1);
    CHECK(options.pours[0] == std::array<float, 4>{1.5f, 2.0f, -3.0f, 0.15f});
    CHECK(options.blasts.empty());
    CHECK(options.debrisShots == 12);
    constexpr std::array<std::string_view, 5> bad{"--pour", "1", "2", "3", "0"};
    CHECK(nova::ParseCommandLine(bad).errors.size() == 1);
}

TEST_CASE("The terrain option asks for the terrain world", "[runtime][cli]") {
    constexpr std::array<std::string_view, 1> args{"--terrain"};
    const auto options = nova::ParseCommandLine(args);
    CHECK(options.errors.empty());
    CHECK(options.scenePath.empty());
}

TEST_CASE("The stress radius is in meters and limited", "[runtime][cli]") {
    constexpr std::array<std::string_view, 2> good = {"--stress-radius", "1.5"};
    CHECK(ParseCommandLine(good).stressRadius == 1.5f);
    constexpr std::array<std::string_view, 2> tooLarge = {"--stress-radius", "50"};
    CHECK_FALSE(ParseCommandLine(tooLarge).errors.empty());
    constexpr std::array<std::string_view, 1> missing = {"--stress-radius"};
    CHECK_FALSE(ParseCommandLine(missing).errors.empty());
}

TEST_CASE("The main menu is asked for with --menu", "[runtime][cli][menu]") {
    constexpr std::array<std::string_view, 3> args{"--menu", "--scene", "a.scene"};
    const auto o = ParseCommandLine(args);
    CHECK(o.errors.empty());
    CHECK(o.menu);
    CHECK(o.scenePath == "a.scene");
    CHECK_FALSE(ParseCommandLine({}).menu); // main() adds it when there are no options at all
}
