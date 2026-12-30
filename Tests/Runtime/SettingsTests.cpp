#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <fstream>

#include "Runtime/Settings.h"

using namespace nova;

namespace {

Settings Changed() {
    Settings s;
    s.fullscreen = true;
    s.width = 2560;
    s.height = 1440;
    s.vsync = false;
    s.frameLimit = 144;
    s.showFps = true;
    s.hdr = true;
    s.paperWhite = 260;
    s.dlss = DlssMode::Balanced;
    s.generatedFrames = 2;
    s.renderScale = 75;
    s.rayTracing = false;
    s.ambientOcclusion = false;
    s.indirectLight = false;
    s.bloom = false;
    s.fieldOfView = 90;
    s.mouseSensitivity = 40;
    s.invertMouse = true;
    s.musicVolume = 15;
    return s;
}

} // namespace

TEST_CASE("Settings come back as they were written", "[runtime][settings]") {
    CHECK(Settings::Parse(Settings{}.Write()) == Settings{});
    CHECK(Settings::Parse(Changed().Write()) == Changed());
}

TEST_CASE("A damaged settings file keeps what makes sense", "[runtime][settings]") {
    CHECK(Settings::Parse("") == Settings{});
    const Settings s = Settings::Parse("# comment\r\n"
                                       "width=1920\r\n"
                                       "  height =  1080 \r\n"
                                       "vsync = maybe\n"
                                       "vsync = 2\n"
                                       "frame_limit = -5\n"
                                       "field_of_view = 9000\n"
                                       "dlss = 77\n"
                                       "render_scale = 60%\n"
                                       "something_new = 3\n"
                                       "= 4\n"
                                       "bloom\n"
                                       "ray_tracing = 0");
    Settings expected;
    expected.width = 1920;
    expected.height = 1080;
    expected.rayTracing = false;
    CHECK(s == expected);
}

TEST_CASE("Settings are kept in a file", "[runtime][settings]") {
    const std::filesystem::path file = std::filesystem::temp_directory_path() / "pogler_settings_test.ini";
    std::filesystem::remove(file);
    CHECK(Settings::Load(file) == Settings{}); // none yet
    REQUIRE(Changed().Save(file));
    CHECK(Settings::Load(file) == Changed());
    REQUIRE(Settings{}.Save(file)); // replaces it
    CHECK(Settings::Load(file) == Settings{});
    CHECK_FALSE(std::filesystem::exists(file.string() + ".tmp"));
    std::filesystem::remove(file);
    CHECK_FALSE(Changed().Save(std::filesystem::temp_directory_path() / "no such folder" / "settings.ini"));
}

TEST_CASE("The renderer gets what the player chose", "[runtime][settings]") {
    const DisplayOptions o = Changed().Display();
    CHECK(o.dlss == DlssMode::Balanced);
    CHECK(o.generatedFrames == 2);
    CHECK(o.renderScale == 0.75f);
    CHECK(o.hdr);
    CHECK(o.paperWhiteNits == 260.0f);
}
