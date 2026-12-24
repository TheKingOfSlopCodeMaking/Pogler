#pragma once

#include "Core/Types.h"

#include <array>

namespace nova {

// The light of the game world at one time of day. Colors are linear.
struct DayLight {
    f32 elevationDegrees = 0.0f; // of the light in the sky: the sun by day, the moon by night
    f32 azimuthDegrees = 0.0f;
    f32 intensity = 0.0f; // of that light; 0 while it is at the horizon
    std::array<f32, 3> color{};
    std::array<f32, 3> horizon{}; // also the fog color
    std::array<f32, 3> zenith{};
    std::array<f32, 3> cloudDark{}; // the shaded side of clouds
    std::array<f32, 3> cloudGlow{}; // where the sun lights them, from below when it is low
    f32 stars = 0.0f; // 0 = none .. 1 = a clear night
    f32 exposure = 1.0f;
    f32 bloom = 0.0f;
};

// Light at an hour of the day (any value; 24 hours wrap around). The sun rises at 6, stands highest
// at 12 and sets at 18; the moon is always opposite, so it stands highest at midnight. Everything
// changes without jumps. At 12 it is the renderer's default light (FrameView).
[[nodiscard]] DayLight DayLightAt(f32 hour);

// The hour within [0, 24).
[[nodiscard]] f32 WrapHour(f32 hour);

inline constexpr f32 kNoon = 12.0f;
inline constexpr f32 kMidnight = 0.0f;

// Whether the sun is up.
[[nodiscard]] bool IsDay(f32 hour);

// Moves `hour` forward towards `target` by at most `step` hours, past midnight if needed.
[[nodiscard]] f32 AdvanceHour(f32 hour, f32 target, f32 step);

} // namespace nova
