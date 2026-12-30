#include "Runtime/Settings.h"

#include <algorithm>
#include <charconv>
#include <format>
#include <fstream>
#include <iterator>
#include <system_error>
#include <type_traits>

namespace nova {
namespace {

std::string_view Trim(std::string_view s) {
    constexpr std::string_view kBlank = " \t\r";
    const size_t a = s.find_first_not_of(kBlank);
    return a == std::string_view::npos ? std::string_view{} : s.substr(a, s.find_last_not_of(kBlank) - a + 1);
}

// Calls visit(name, value, smallest, largest) for every setting: the one list that reading and writing share.
template <typename S, typename Visitor>
void ForEach(S& s, Visitor&& visit) {
    visit("fullscreen", s.fullscreen, 0u, 1u);
    visit("width", s.width, 640u, 16'384u);
    visit("height", s.height, 360u, 16'384u);
    visit("vsync", s.vsync, 0u, 1u);
    visit("frame_limit", s.frameLimit, 0u, 1'000u);
    visit("show_fps", s.showFps, 0u, 1u);
    visit("hdr", s.hdr, 0u, 1u);
    visit("hdr_paper_white", s.paperWhite, 80u, 500u);
    visit("dlss", s.dlss, 0u, kDlssModes - 1);
    visit("dlss_generated_frames", s.generatedFrames, 0u, 3u);
    visit("render_scale", s.renderScale, 50u, 100u);
    visit("ray_tracing", s.rayTracing, 0u, 1u);
    visit("ambient_occlusion", s.ambientOcclusion, 0u, 1u);
    visit("indirect_light", s.indirectLight, 0u, 1u);
    visit("bloom", s.bloom, 0u, 1u);
    visit("field_of_view", s.fieldOfView, 50u, 110u);
    visit("mouse_sensitivity", s.mouseSensitivity, 10u, 300u);
    visit("invert_mouse", s.invertMouse, 0u, 1u);
    visit("music_volume", s.musicVolume, 0u, 100u);
}

} // namespace

Settings Settings::Parse(std::string_view text) {
    Settings settings;
    while (!text.empty()) {
        const size_t end = std::min(text.find('\n'), text.size());
        const std::string_view line = Trim(text.substr(0, end));
        text.remove_prefix(std::min(end + 1, text.size()));
        const size_t equals = line.find('=');
        if (line.starts_with('#') || equals == std::string_view::npos) {
            continue;
        }
        const std::string_view name = Trim(line.substr(0, equals)), number = Trim(line.substr(equals + 1));
        u32 value = 0;
        const auto [rest, error] = std::from_chars(number.data(), number.data() + number.size(), value);
        if (error != std::errc{} || rest != number.data() + number.size()) {
            continue;
        }
        ForEach(settings, [&](std::string_view known, auto& setting, u32 smallest, u32 largest) {
            if (known == name && value >= smallest && value <= largest) {
                setting = static_cast<std::remove_reference_t<decltype(setting)>>(value);
            }
        });
    }
    return settings;
}

std::string Settings::Write() const {
    std::string text = "# Pogler settings, written by the game's menu (Esc)\n";
    ForEach(*this, [&](std::string_view name, const auto& setting, u32, u32) {
        text += std::format("{} = {}\n", name, static_cast<u32>(setting));
    });
    return text;
}

Settings Settings::Load(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    return in ? Parse(std::string(std::istreambuf_iterator<char>(in), {})) : Settings{};
}

Result<void> Settings::Save(const std::filesystem::path& file) const {
    // Beside it first: a crash while writing must not leave half a file.
    std::filesystem::path fresh = file;
    fresh += ".tmp";
    {
        std::ofstream out(fresh, std::ios::binary | std::ios::trunc);
        out << Write();
        out.flush();
        if (!out) {
            return MakeError("cannot write {}", fresh.string());
        }
    }
    std::error_code ec;
    std::filesystem::rename(fresh, file, ec);
    if (ec) {
        return MakeError("cannot replace {}: {}", file.string(), ec.message());
    }
    return {};
}

DisplayOptions Settings::Display() const {
    return {.dlss = dlss,
            .generatedFrames = generatedFrames,
            .renderScale = static_cast<f32>(renderScale) / 100.0f,
            .hdr = hdr,
            .paperWhiteNits = static_cast<f32>(paperWhite)};
}

} // namespace nova
