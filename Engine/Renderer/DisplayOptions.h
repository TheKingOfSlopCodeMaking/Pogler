#pragma once

#include <string>
#include <string_view>

#include "Core/Types.h"

namespace nova {

// NVIDIA DLSS: the scene is drawn smaller and rebuilt at the size of the window. Native = full size, only
// smoother edges ("DLAA").
enum class DlssMode : u8 { Off, Quality, Balanced, Performance, UltraPerformance, Native };
inline constexpr u32 kDlssModes = 6;

constexpr std::string_view ToString(DlssMode mode) {
    constexpr std::string_view kNames[kDlssModes] = {"Off", "Quality", "Balanced", "Performance", "Ultra performance", "DLAA"};
    return kNames[static_cast<u32>(mode)];
}

// What the player chose for the picture (Renderer::SetDisplayOptions). What the graphics card or the screen
// cannot do is ignored (see DisplaySupport).
struct DisplayOptions {
    DlssMode dlss = DlssMode::Off;
    u32 generatedFrames = 0;     // DLSS frame generation: extra pictures between two drawn ones, 0 = off
    f32 renderScale = 1.0f;      // 0.5..1 of the window's size; only without DLSS
    bool hdr = false;            // HDR10; needs a screen that is in HDR mode
    f32 paperWhiteNits = 200.0f; // HDR: how bright white paper (and the menus) are

    bool operator==(const DisplayOptions&) const = default;
};

// What this computer can do, and otherwise why not (for the menu).
struct DisplaySupport {
    bool dlss = false;
    std::string dlssNote;
    u32 maxGeneratedFrames = 0; // 0 = no frame generation, 1 = doubles the frames (RTX 40), 3 = up to four times (RTX 50)
    std::string frameGenerationNote;
    bool hdr = false;
    f32 peakNits = 0.0f; // of the screen
    std::string hdrNote;
};

} // namespace nova
