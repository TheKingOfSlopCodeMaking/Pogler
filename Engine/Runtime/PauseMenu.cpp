#include "Runtime/PauseMenu.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <utility>

namespace nova {
namespace {

// Menu pixels. A letter is 7 wide and 13 high.
constexpr i32 kWidth = 330;
constexpr i32 kEdge = 10;     // from the frame to what is in it
constexpr i32 kTop = 42;      // the title
constexpr i32 kRowHeight = 17;
constexpr i32 kNoteHeight = 36;
constexpr i32 kFaceHeight = 20; // the head that looks over the frame (Editor::DrawMenu)
constexpr i32 kChoiceWidth = 150;
constexpr i32 kSwitchWidth = 26;
constexpr i32 kSliderWidth = 100;
constexpr size_t kNoteColumns = 44;

constexpr std::array<u32, 10> kFrameLimits{0, 30, 60, 75, 90, 120, 144, 165, 240, 360};

struct Range {
    u32 smallest, largest, step;
};
constexpr Range kPaperWhite{80, 500, 20};
constexpr Range kRenderScale{50, 100, 5};
constexpr Range kFieldOfView{50, 110, 5};
constexpr Range kSensitivity{10, 300, 10};
constexpr Range kMusic{0, 100, 5};

u32 Stepped(u32 value, i32 steps, const Range& range) {
    const i32 next = static_cast<i32>(value) + steps * static_cast<i32>(range.step);
    return static_cast<u32>(std::clamp(next, static_cast<i32>(range.smallest), static_cast<i32>(range.largest)));
}

f32 Fill(u32 value, const Range& range) {
    return static_cast<f32>(std::clamp(value, range.smallest, range.largest) - range.smallest) / static_cast<f32>(range.largest - range.smallest);
}

u32 AtFill(f32 fill, const Range& range) {
    const f32 steps = std::round(std::clamp(fill, 0.0f, 1.0f) * static_cast<f32>(range.largest - range.smallest) / static_cast<f32>(range.step));
    return range.smallest + static_cast<u32>(steps) * range.step;
}

// Round and round through `count` things.
size_t Turned(size_t at, i32 steps, size_t count) {
    const i64 n = static_cast<i64>(count);
    return static_cast<size_t>(((static_cast<i64>(at) + steps) % n + n) % n);
}

} // namespace

std::vector<std::string> WrapText(std::string_view text, size_t columns) {
    std::vector<std::string> lines;
    while (!text.empty()) {
        size_t end = text.size();
        if (end > columns) {
            end = text.rfind(' ', columns);
            if (end == std::string_view::npos || end == 0) {
                end = columns; // one long word
            }
        }
        lines.emplace_back(text.substr(0, end));
        text.remove_prefix(end);
        text.remove_prefix(std::min(text.find_first_not_of(' '), text.size()));
    }
    return lines;
}

void PauseMenu::Open(const Settings& settings, Choices choices) {
    m_choices = std::move(choices);
    m_open = true;
    m_seconds = 0.0;
    m_held.reset();
    m_pointer.reset();
    m_mainSelected = 0;
    TakeWindow(settings);
    m_page = Page::Main;
    Show(Page::Main);
}

void PauseMenu::Refresh(const Settings& settings, Choices choices) {
    m_choices = std::move(choices);
    TakeWindow(settings);
}

void PauseMenu::TakeWindow(const Settings& settings) {
    m_fullscreen = settings.fullscreen;
    const auto same = [&](const Extent2D& r) { return r.width == settings.width && r.height == settings.height; };
    if (std::ranges::none_of(m_choices.resolutions, same)) {
        m_choices.resolutions.push_back({settings.width, settings.height}); // a window pulled to a size of its own
        std::ranges::stable_sort(m_choices.resolutions, [](const Extent2D& a, const Extent2D& b) {
            return std::pair(a.width, a.height) > std::pair(b.width, b.height);
        });
    }
    m_resolution = static_cast<size_t>(std::ranges::find_if(m_choices.resolutions, same) - m_choices.resolutions.begin());
}

void PauseMenu::Show(Page page) {
    if (m_page == Page::Main && page != Page::Main) {
        m_mainSelected = m_selected;
    }
    m_selected = page == Page::Main ? m_mainSelected : 0;
    m_page = page;
    m_held.reset();
}

std::string_view PauseMenu::Title(Page page) {
    switch (page) {
    case Page::Display: return "DISPLAY";
    case Page::Graphics: return "GRAPHICS";
    case Page::Game: return "GAME";
    case Page::Main: break;
    }
    return "PAUSED";
}

bool PauseMenu::WindowChanged(const Settings& settings) const {
    const Extent2D& r = m_choices.resolutions[m_resolution];
    return m_fullscreen != settings.fullscreen || r.width != settings.width || r.height != settings.height;
}

std::vector<PauseMenu::Row> PauseMenu::Rows(const Settings& s) const {
    using Kind = MenuPanel::RowKind;
    std::vector<Row> rows;
    const auto button = [&](Item item, std::string label, std::string note, bool enabled = true) {
        rows.push_back({item, {.label = std::move(label), .kind = Kind::Button, .enabled = enabled}, std::move(note)});
    };
    const auto choice = [&](Item item, std::string label, std::string value, std::string note, bool enabled = true) {
        rows.push_back({item, {.label = std::move(label), .value = std::move(value), .kind = Kind::Choice, .enabled = enabled}, std::move(note)});
    };
    const auto toggle = [&](Item item, std::string label, bool on, std::string note, bool enabled = true) {
        rows.push_back({item, {.label = std::move(label), .kind = Kind::Switch, .enabled = enabled, .on = on && enabled}, std::move(note)});
    };
    const auto slider = [&](Item item, std::string label, u32 value, const Range& range, std::string_view unit, std::string note, bool enabled = true) {
        rows.push_back({item, {.label = std::move(label), .value = std::format("{}{}", value, unit), .kind = Kind::Slider, .enabled = enabled,
                               .fill = Fill(value, range)}, std::move(note)});
    };
    const DisplaySupport& can = m_choices.support;

    switch (m_page) {
    case Page::Main:
        button(Item::Resume, "RESUME", m_choices.online ? "The game goes on: you are playing together." : "Back into the game.");
        button(Item::OpenDisplay, "DISPLAY", "Resolution, full screen, V-Sync, frame limit, HDR.");
        button(Item::OpenGraphics, "GRAPHICS", "DLSS, frame generation, ray tracing and effects.");
        button(Item::OpenGame, "GAME", "Field of view, mouse, music.");
        button(Item::Save, "SAVE WORLD", m_choices.canSave ? "Keeps what was built and destroyed (F5)." : "Only the host can save this world.", m_choices.canSave);
        button(Item::Quit, "QUIT GAME", "Closes the game. What was not saved is lost.");
        return rows;
    case Page::Display: {
        const Extent2D& r = m_choices.resolutions[m_resolution];
        choice(Item::Mode, "Mode", m_fullscreen ? "Full screen" : "Window", "F11 or Alt+Enter switches too.");
        choice(Item::Resolution, "Resolution", std::format("{} x {}", r.width, r.height), "Choose, then press APPLY.");
        button(Item::Apply, "APPLY", WindowChanged(s) ? "Sets the mode and the resolution." : "Mode and resolution are as shown.", WindowChanged(s));
        toggle(Item::VSync, "V-Sync", s.vsync, "No torn pictures; at most as many frames as the screen shows.");
        choice(Item::FrameLimit, "Frame limit", s.frameLimit == 0 ? std::string("Off") : std::format("{} FPS", s.frameLimit),
               "A steady limit a little below what is possible feels the smoothest.");
        toggle(Item::Hdr, "HDR", s.hdr, can.hdr ? std::format("Brighter lights on this screen, up to {:.0f} nits.", can.peakNits) : can.hdrNote, can.hdr);
        slider(Item::PaperWhite, "HDR brightness", s.paperWhite, kPaperWhite, " nits", "How bright white paper is. Lamps and the sun go beyond it.", can.hdr && s.hdr);
        toggle(Item::ShowFps, "Show FPS", s.showFps, "Frames per second in the corner.");
        break;
    }
    case Page::Graphics: {
        const bool dlss = can.dlss && s.dlss != DlssMode::Off;
        choice(Item::Dlss, "NVIDIA DLSS", can.dlss ? std::string(ToString(s.dlss)) : std::string("Not available"),
               !can.dlss                      ? can.dlssNote
               : s.dlss == DlssMode::Native   ? "Full resolution, with the best edges. Costs a little."
               : s.dlss == DlssMode::Off      ? "Draws less and lets AI fill in the rest: more frames."
                                              : "AI rebuilds the picture from a smaller one: more frames.",
               can.dlss);
        const u32 extra = std::min(s.generatedFrames, can.maxGeneratedFrames);
        choice(Item::FrameGeneration, "Frame generation", can.maxGeneratedFrames == 0 ? "Not available" : extra == 0 ? "Off" : std::format("{}x", extra + 1),
               can.maxGeneratedFrames == 0 ? can.frameGenerationNote : "DLSS 3: AI pictures between the drawn ones. Best from 50 FPS up.",
               can.maxGeneratedFrames > 0);
        slider(Item::RenderScale, "Render scale", s.renderScale, kRenderScale, "%",
               dlss ? "DLSS chooses the size." : "Less is faster and softer. For cards without DLSS.", !dlss);
        toggle(Item::RayTracing, "Ray tracing", s.rayTracing,
               m_choices.rayTracing ? "Real shadows and reflections. Costs the most: add DLSS." : "This graphics card or driver has no DXR 1.1.",
               m_choices.rayTracing);
        toggle(Item::AmbientOcclusion, "Contact shadows", s.ambientOcclusion, "Darkens corners and gaps (SSAO).");
        toggle(Item::IndirectLight, "Bounced light", s.indirectLight, "Lamps and sunlit walls light up what is around them.");
        toggle(Item::Bloom, "Glow", s.bloom, "Bright lights shine beyond their edges.");
        break;
    }
    case Page::Game:
        slider(Item::FieldOfView, "Field of view", s.fieldOfView, kFieldOfView, "", "How much you see at once, in degrees from bottom to top.");
        slider(Item::Sensitivity, "Mouse speed", s.mouseSensitivity, kSensitivity, "%", "How far the view turns.");
        toggle(Item::InvertMouse, "Invert mouse", s.invertMouse, "Up looks down.");
        slider(Item::Music, "Music", s.musicVolume, kMusic, "%", "The song of the main menu, from the next start on.");
        break;
    }
    button(Item::Back, "BACK", "");
    return rows;
}

i32 PauseMenu::PixelSize(Extent2D screen) {
    const i32 high = static_cast<i32>(std::lround(static_cast<f32>(screen.height) / 360.0f));
    const i32 wide = static_cast<i32>(screen.width) / (kWidth + 10);
    return std::max(std::min(high, wide), 1);
}

MenuBox PauseMenu::LayOut(std::vector<Row>& rows, Extent2D screen) {
    const i32 pixel = PixelSize(screen);
    const i32 width = static_cast<i32>(screen.width) / pixel, height = static_cast<i32>(screen.height) / pixel;
    MenuBox frame{.width = kWidth, .height = kTop + static_cast<i32>(rows.size()) * kRowHeight + kNoteHeight};
    frame.x = (width - frame.width) / 2;
    frame.y = std::max((height - frame.height + kFaceHeight) / 2, 0);
    i32 y = frame.y + kTop;
    for (Row& row : rows) {
        MenuPanel::Row& r = row.shown;
        r.box = {frame.x + kEdge, y, frame.width - 2 * kEdge, kRowHeight - 1};
        const i32 control = r.kind == MenuPanel::RowKind::Choice ? kChoiceWidth
                          : r.kind == MenuPanel::RowKind::Switch ? kSwitchWidth
                          : r.kind == MenuPanel::RowKind::Slider ? kSliderWidth
                                                                 : 0;
        r.control = {r.box.x + r.box.width - 6 - control, y + 2, control, kRowHeight - 5};
        y += kRowHeight;
    }
    return frame;
}

void PauseMenu::Turn(Item item, i32 steps, Settings& s) {
    switch (item) {
    case Item::Mode: m_fullscreen = !m_fullscreen; break;
    // Largest first: to the right it gets larger.
    case Item::Resolution: m_resolution = Turned(m_resolution, -steps, m_choices.resolutions.size()); break;
    case Item::VSync: s.vsync = !s.vsync; break;
    case Item::FrameLimit: {
        // From a value of the player's own (written into the file) to the next one in the list.
        const auto at = std::ranges::lower_bound(kFrameLimits, s.frameLimit);
        const size_t index = std::min(static_cast<size_t>(at - kFrameLimits.begin()), kFrameLimits.size() - 1);
        s.frameLimit = kFrameLimits[Turned(index, steps, kFrameLimits.size())];
        break;
    }
    case Item::Hdr: s.hdr = !s.hdr; break;
    case Item::PaperWhite: s.paperWhite = Stepped(s.paperWhite, steps, kPaperWhite); break;
    case Item::ShowFps: s.showFps = !s.showFps; break;
    case Item::Dlss: s.dlss = static_cast<DlssMode>(Turned(static_cast<size_t>(s.dlss), steps, kDlssModes)); break;
    case Item::FrameGeneration: {
        const u32 most = m_choices.support.maxGeneratedFrames;
        s.generatedFrames = static_cast<u32>(Turned(std::min(s.generatedFrames, most), steps, size_t{most} + 1));
        break;
    }
    case Item::RenderScale: s.renderScale = Stepped(s.renderScale, steps, kRenderScale); break;
    case Item::RayTracing: s.rayTracing = !s.rayTracing; break;
    case Item::AmbientOcclusion: s.ambientOcclusion = !s.ambientOcclusion; break;
    case Item::IndirectLight: s.indirectLight = !s.indirectLight; break;
    case Item::Bloom: s.bloom = !s.bloom; break;
    case Item::FieldOfView: s.fieldOfView = Stepped(s.fieldOfView, steps, kFieldOfView); break;
    case Item::Sensitivity: s.mouseSensitivity = Stepped(s.mouseSensitivity, steps, kSensitivity); break;
    case Item::InvertMouse: s.invertMouse = !s.invertMouse; break;
    case Item::Music: s.musicVolume = Stepped(s.musicVolume, steps, kMusic); break;
    default: break; // a button
    }
}

PauseMenu::Action PauseMenu::Press(Item item, Settings& s) {
    switch (item) {
    case Item::Resume:
        Close();
        return Action::Resume;
    case Item::OpenDisplay: Show(Page::Display); break;
    case Item::OpenGraphics: Show(Page::Graphics); break;
    case Item::OpenGame: Show(Page::Game); break;
    case Item::Save: return Action::SaveWorld;
    case Item::Quit: return Action::Quit;
    case Item::Back: Show(Page::Main); break;
    case Item::Apply:
        s.fullscreen = m_fullscreen;
        s.width = m_choices.resolutions[m_resolution].width;
        s.height = m_choices.resolutions[m_resolution].height;
        return Action::ApplyWindow;
    default: break;
    }
    return Action::None;
}

PauseMenu::Action PauseMenu::Update(const Keys& keys, const Pointer& pointer, Extent2D screen, f64 deltaSeconds, Settings& settings) {
    if (!m_open) {
        return Action::None;
    }
    m_seconds += deltaSeconds;
    if (keys.back) {
        if (m_page == Page::Main) {
            Close();
            return Action::Resume;
        }
        Show(Page::Main);
        return Action::None;
    }

    std::vector<Row> rows = Rows(settings);
    LayOut(rows, screen);
    const i32 pixel = PixelSize(screen);
    const i32 x = static_cast<i32>(std::floor(pointer.x / static_cast<f32>(pixel)));
    const i32 y = static_cast<i32>(std::floor(pointer.y / static_cast<f32>(pixel)));
    std::optional<size_t> under;
    for (size_t i = 0; i < rows.size(); ++i) {
        if (rows[i].shown.box.Contains(x, y)) {
            under = i;
        }
    }
    // The pointer only counts when it moves or clicks, so that it does not hold back the keyboard. Where it
    // happens to be when the menu opens means nothing.
    const std::pair at{pointer.x, pointer.y};
    const bool moved = m_pointer && *m_pointer != at;
    m_pointer = at;
    if (under && (moved || pointer.pressed) && !m_held) {
        m_selected = *under;
    }
    if (pointer.pressed) {
        m_held = under;
    }
    if (m_held && *m_held < rows.size()) {
        const Row& row = rows[*m_held];
        const MenuPanel::Row& r = row.shown;
        if (pointer.released) {
            m_held.reset();
        }
        if (r.enabled && r.kind == MenuPanel::RowKind::Slider && x >= r.control.x - 8) {
            // Follows the pointer while the button is held.
            const f32 fill = (pointer.x / static_cast<f32>(pixel) - static_cast<f32>(r.control.x)) / static_cast<f32>(r.control.width);
            switch (row.item) {
            case Item::PaperWhite: settings.paperWhite = AtFill(fill, kPaperWhite); break;
            case Item::RenderScale: settings.renderScale = AtFill(fill, kRenderScale); break;
            case Item::FieldOfView: settings.fieldOfView = AtFill(fill, kFieldOfView); break;
            case Item::Sensitivity: settings.mouseSensitivity = AtFill(fill, kSensitivity); break;
            case Item::Music: settings.musicVolume = AtFill(fill, kMusic); break;
            default: break;
            }
        } else if (r.enabled && pointer.released && r.box.Contains(x, y)) { // a click begins and ends on the row
            if (r.kind == MenuPanel::RowKind::Button) {
                return Press(row.item, settings);
            }
            if (r.kind != MenuPanel::RowKind::Slider) {
                Turn(row.item, r.kind == MenuPanel::RowKind::Choice && x >= r.control.x && x < r.control.x + 16 ? -1 : 1, settings);
            }
        }
        return Action::None;
    }

    if (keys.up != keys.down) {
        m_selected = Turned(m_selected, keys.down ? 1 : -1, rows.size());
        return Action::None;
    }
    const Row& row = rows[std::min(m_selected, rows.size() - 1)];
    if (!row.shown.enabled) {
        return Action::None;
    }
    if (row.shown.kind == MenuPanel::RowKind::Button) {
        return keys.enter ? Press(row.item, settings) : Action::None;
    }
    if (keys.left != keys.right) {
        Turn(row.item, keys.right ? 1 : -1, settings);
    } else if (keys.enter && row.shown.kind != MenuPanel::RowKind::Slider) {
        Turn(row.item, 1, settings);
    }
    return Action::None;
}

MenuPanel PauseMenu::Describe(const Settings& settings, Extent2D screen) const {
    std::vector<Row> rows = Rows(settings);
    MenuPanel panel;
    panel.frame = LayOut(rows, screen);
    panel.title = Title(m_page);
    panel.pixel = PixelSize(screen);
    panel.seconds = m_seconds;
    panel.selected = std::min(m_selected, rows.size() - 1);
    panel.note = WrapText(rows[panel.selected].note, kNoteColumns);
    panel.world = m_choices.online;
    panel.rows.reserve(rows.size());
    for (Row& row : rows) {
        panel.rows.push_back(std::move(row.shown));
    }
    return panel;
}

} // namespace nova
