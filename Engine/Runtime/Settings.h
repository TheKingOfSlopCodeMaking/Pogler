#pragma once

#include <filesystem>
#include <string>
#include <string_view>

#include "Core/Error.h"
#include "Core/Types.h"
#include "Renderer/DisplayOptions.h"

namespace nova {

// What the player sets in the game's menu. Kept in a text file next to the program (settings.ini), one
// "name = value" per line; unknown names and senseless values are skipped, so a damaged file never stops
// the game.
struct Settings {
    bool fullscreen = false;
    u32 width = 1600; // of the window, or of the screen in full screen
    u32 height = 900;
    bool vsync = true;
    u32 frameLimit = 0; // frames per second, 0 = none
    bool showFps = false;
    bool hdr = false;
    u32 paperWhite = 200; // nits

    DlssMode dlss = DlssMode::Off;
    u32 generatedFrames = 0;
    u32 renderScale = 100; // percent
    bool rayTracing = true;
    bool ambientOcclusion = true;
    bool indirectLight = true;
    bool bloom = true;

    u32 fieldOfView = 70;       // degrees from the bottom to the top of the picture
    u32 mouseSensitivity = 100; // percent
    bool invertMouse = false;
    u32 musicVolume = 100; // percent

    bool operator==(const Settings&) const = default;

    static Settings Parse(std::string_view text);
    [[nodiscard]] std::string Write() const;

    // A missing file gives the defaults.
    static Settings Load(const std::filesystem::path& file);
    [[nodiscard]] Result<void> Save(const std::filesystem::path& file) const;

    [[nodiscard]] DisplayOptions Display() const;
};

} // namespace nova
