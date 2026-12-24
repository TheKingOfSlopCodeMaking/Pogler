#include "Graphics/DayCycle.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace nova {
namespace {

using Color = std::array<f32, 3>;

constexpr f32 kDegrees = 180.0f / std::numbers::pi_v<f32>;

// Towards the sun at noon: opposite to FrameView's default sun direction.
constexpr Color kNoonSun{-0.35f, 0.85f, -0.40f};

constexpr f32 kSunIntensity = 2.6f;
constexpr f32 kMoonIntensity = 0.22f;
constexpr Color kMoonColor{0.58f, 0.74f, 1.0f};
constexpr f32 kFadeDegrees = 16.0f; // sun and moon fade in over this much above the horizon

// The sky by the height of the sun.
struct SkyKey {
    f32 sunElevation;
    Color horizon;
    Color zenith;
    Color sun;
    Color cloudDark;
    Color cloudGlow;
    f32 stars;
    f32 exposure;
    f32 bloom;
};
constexpr std::array<SkyKey, 5> kSky{{
    {-16.0f, {0.020f, 0.034f, 0.070f}, {0.004f, 0.008f, 0.024f}, {1.00f, 0.45f, 0.20f},
     {0.008f, 0.011f, 0.022f}, {0.022f, 0.026f, 0.045f}, 1.0f, 1.0f, 0.09f},
    {-7.0f, {0.120f, 0.085f, 0.150f}, {0.018f, 0.032f, 0.095f}, {1.00f, 0.45f, 0.20f},
     {0.030f, 0.032f, 0.075f}, {0.300f, 0.085f, 0.130f}, 0.35f, 0.95f, 0.08f},
    {1.0f, {0.640f, 0.270f, 0.120f}, {0.090f, 0.130f, 0.300f}, {1.00f, 0.42f, 0.14f},
     {0.110f, 0.095f, 0.170f}, {1.050f, 0.300f, 0.200f}, 0.0f, 0.85f, 0.07f},
    {12.0f, {0.620f, 0.430f, 0.330f}, {0.130f, 0.250f, 0.550f}, {1.00f, 0.66f, 0.36f},
     {0.300f, 0.290f, 0.360f}, {1.300f, 0.850f, 0.600f}, 0.0f, 0.80f, 0.06f},
    {30.0f, {0.450f, 0.620f, 0.850f}, {0.160f, 0.330f, 0.720f}, {1.00f, 0.93f, 0.80f},
     {0.550f, 0.600f, 0.680f}, {1.350f, 1.350f, 1.350f}, 0.0f, 0.80f, 0.06f},
}};

Color Mix(const Color& a, const Color& b, f32 t) {
    return {std::lerp(a[0], b[0], t), std::lerp(a[1], b[1], t), std::lerp(a[2], b[2], t)};
}

SkyKey SkyAt(f32 sunElevation) {
    if (sunElevation <= kSky.front().sunElevation) {
        return kSky.front();
    }
    for (size_t i = 1; i < kSky.size(); ++i) {
        const SkyKey& a = kSky[i - 1];
        const SkyKey& b = kSky[i];
        if (sunElevation < b.sunElevation) {
            const f32 t = (sunElevation - a.sunElevation) / (b.sunElevation - a.sunElevation);
            return {sunElevation, Mix(a.horizon, b.horizon, t), Mix(a.zenith, b.zenith, t), Mix(a.sun, b.sun, t),
                    Mix(a.cloudDark, b.cloudDark, t), Mix(a.cloudGlow, b.cloudGlow, t),
                    std::lerp(a.stars, b.stars, t), std::lerp(a.exposure, b.exposure, t), std::lerp(a.bloom, b.bloom, t)};
        }
    }
    return kSky.back();
}

} // namespace

f32 WrapHour(f32 hour) {
    const f32 wrapped = std::fmod(hour, 24.0f);
    const f32 positive = wrapped < 0.0f ? wrapped + 24.0f : wrapped;
    return positive < 24.0f ? positive : 0.0f; // a tiny negative rounds up to 24
}

bool IsDay(f32 hour) {
    const f32 h = WrapHour(hour);
    return h >= 6.0f && h < 18.0f;
}

f32 AdvanceHour(f32 hour, f32 target, f32 step) {
    const f32 left = WrapHour(target - hour);
    return left <= step ? WrapHour(target) : WrapHour(hour + step);
}

DayLight DayLightAt(f32 hour) {
    // A circle through the noon position and the horizontal direction square to it.
    const f32 angle = (WrapHour(hour) - 6.0f) / 24.0f * 2.0f * std::numbers::pi_v<f32>;
    const f32 length = std::hypot(kNoonSun[0], kNoonSun[1], kNoonSun[2]);
    const f32 flat = std::hypot(kNoonSun[0], kNoonSun[2]);
    const f32 up = std::sin(angle) / length;
    const f32 side = std::cos(angle) / flat;
    Color light{kNoonSun[0] * up + kNoonSun[2] * side, kNoonSun[1] * up, kNoonSun[2] * up - kNoonSun[0] * side};

    const f32 sunElevation = std::asin(std::clamp(light[1], -1.0f, 1.0f)) * kDegrees;
    const bool moon = sunElevation < 0.0f;
    if (moon) {
        light = {-light[0], -light[1], -light[2]};
    }
    const f32 elevation = std::abs(sunElevation);
    const f32 rise = std::clamp(elevation / kFadeDegrees, 0.0f, 1.0f);
    const SkyKey sky = SkyAt(sunElevation);
    return {.elevationDegrees = elevation,
            .azimuthDegrees = std::atan2(light[0], light[2]) * kDegrees,
            .intensity = (moon ? kMoonIntensity : kSunIntensity) * rise * rise * (3.0f - 2.0f * rise),
            .color = moon ? kMoonColor : sky.sun,
            .horizon = sky.horizon,
            .zenith = sky.zenith,
            .cloudDark = sky.cloudDark,
            .cloudGlow = sky.cloudGlow,
            .stars = sky.stars,
            .exposure = sky.exposure,
            .bloom = sky.bloom};
}

} // namespace nova
