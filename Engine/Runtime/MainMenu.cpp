#include "Runtime/MainMenu.h"

#include <algorithm>
#include <cmath>

namespace nova {
namespace {

constexpr f32 kPlayWidth = 0.20f;     // of the window's width,
constexpr f32 kPlayMaxHeight = 0.30f; // unless it would be higher than this part of the window
constexpr f32 kPlayLeft = 0.03f;
constexpr f32 kGrowth = 0.08f;
constexpr f64 kGrowSeconds = 0.10;

} // namespace

MenuLayout LayOutMenu(f32 windowWidth, f32 windowHeight, f32 backgroundAspect, f32 playAspect) {
    MenuLayout layout;
    MenuRect& b = layout.background;
    b.width = std::max(windowWidth, windowHeight * backgroundAspect);
    b.height = b.width / backgroundAspect;
    b.x = (windowWidth - b.width) * 0.5f;
    b.y = (windowHeight - b.height) * 0.5f;

    MenuRect& p = layout.play;
    p.width = std::min(windowWidth * kPlayWidth, windowHeight * kPlayMaxHeight * playAspect);
    p.height = p.width / playAspect;
    p.x = windowWidth * kPlayLeft;
    p.y = (windowHeight - p.height) * 0.5f;
    return layout;
}

void MainMenu::Update(const MenuLayout& layout, const Pointer& pointer, bool enter, f64 deltaSeconds) {
    m_hovered = layout.play.Contains(pointer.x, pointer.y);
    if (pointer.pressed) {
        m_held = m_hovered;
    }
    if (pointer.released) {
        m_chosen = m_chosen || (m_held && m_hovered);
        m_held = false;
    }
    m_chosen = m_chosen || enter;
    m_waited += m_chosen ? deltaSeconds : 0.0;
    const f32 step = static_cast<f32>(deltaSeconds / kGrowSeconds);
    m_grown = std::clamp(m_grown + (m_hovered && !m_chosen ? step : -step), 0.0f, 1.0f);
}

MenuRect MainMenu::PlayRect(const MenuLayout& layout) const {
    const MenuRect& p = layout.play;
    const f32 scale = 1.0f + kGrowth * (m_held ? 0.0f : m_grown);
    return {p.x - p.width * (scale - 1.0f) * 0.5f, p.y - p.height * (scale - 1.0f) * 0.5f, p.width * scale, p.height * scale};
}

f32 MainMenu::PlayBrightness() const {
    if (m_chosen) {
        return 0.7f + 0.2f * static_cast<f32>(std::cos(m_waited * 6.0)); // the world is still loading
    }
    return m_held && m_hovered ? 0.65f : 1.0f;
}

} // namespace nova
