#include "Graphics/DayCycle.h"

#include "Renderer/Renderer.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <numbers>

using namespace nova;
using Catch::Approx;

namespace {

f32 Brightness(const std::array<f32, 3>& c) {
    return 0.2126f * c[0] + 0.7152f * c[1] + 0.0722f * c[2];
}

} // namespace

TEST_CASE("Noon is the renderer's default light", "[graphics][daycycle]") {
    const DayLight noon = DayLightAt(kNoon);
    const FrameView view;
    const f32 el = noon.elevationDegrees * std::numbers::pi_v<f32> / 180.0f;
    const f32 az = noon.azimuthDegrees * std::numbers::pi_v<f32> / 180.0f;
    const auto& d = view.sunDirection;
    const f32 length = std::hypot(d.x, d.y, d.z);
    CHECK(-std::cos(el) * std::sin(az) == Approx(d.x / length).margin(1e-4));
    CHECK(-std::sin(el) == Approx(d.y / length).margin(1e-4));
    CHECK(-std::cos(el) * std::cos(az) == Approx(d.z / length).margin(1e-4));
    CHECK(noon.intensity == Approx(view.sunIntensity));
    CHECK(noon.color == std::array<f32, 3>{view.sunColor.x, view.sunColor.y, view.sunColor.z});
    CHECK(noon.horizon == std::array<f32, 3>{view.skyColor.x, view.skyColor.y, view.skyColor.z});
    CHECK(noon.zenith == std::array<f32, 3>{view.zenithColor.x, view.zenithColor.y, view.zenithColor.z});
    CHECK(noon.exposure == Approx(view.exposure));
    CHECK(noon.bloom == Approx(view.bloomIntensity));
    CHECK(noon.stars == 0.0f);
}

TEST_CASE("Midnight has a cool moon, stars and a dark sky", "[graphics][daycycle]") {
    const DayLight night = DayLightAt(kMidnight);
    const DayLight noon = DayLightAt(kNoon);
    CHECK(night.elevationDegrees == Approx(noon.elevationDegrees).margin(0.01));
    CHECK(night.stars == 1.0f);
    CHECK(night.color[2] > night.color[0]);
    CHECK(night.intensity > 0.0f);
    CHECK(night.intensity < noon.intensity * 0.2f);
    CHECK(Brightness(night.horizon) < Brightness(noon.horizon) * 0.1f);
}

TEST_CASE("The light changes without jumps over the whole day", "[graphics][daycycle]") {
    constexpr int kSteps = 24 * 120; // half a minute each
    DayLight before = DayLightAt(0.0f);
    for (int i = 1; i <= kSteps; ++i) {
        const f32 hour = static_cast<f32>(i) / 120.0f;
        const DayLight now = DayLightAt(hour);
        INFO("hour " << hour);
        REQUIRE(now.elevationDegrees >= 0.0f);
        REQUIRE(std::abs(now.exposure - before.exposure) < 0.01f);
        REQUIRE(std::abs(now.stars - before.stars) < 0.05f);
        for (size_t c = 0; c < 3; ++c) {
            REQUIRE(std::abs(now.horizon[c] - before.horizon[c]) < 0.02f);
            REQUIRE(std::abs(now.zenith[c] - before.zenith[c]) < 0.02f);
            // Sun and moon swap places at the horizon, where neither gives light.
            REQUIRE(std::abs(now.color[c] * now.intensity - before.color[c] * before.intensity) < 0.06f);
        }
        before = now;
    }
}

TEST_CASE("The clock wraps around midnight and only runs forward", "[graphics][daycycle]") {
    CHECK(WrapHour(24.0f) == 0.0f);
    CHECK(WrapHour(-1.0f) == Approx(23.0f));
    CHECK(WrapHour(49.5f) == Approx(1.5f));
    CHECK(WrapHour(-1e-9f) < 24.0f);
    CHECK(IsDay(kNoon));
    CHECK_FALSE(IsDay(kMidnight));
    CHECK(AdvanceHour(12.0f, kMidnight, 1.0f) == Approx(13.0f));
    CHECK(AdvanceHour(23.5f, kMidnight, 1.0f) == 0.0f);
    CHECK(AdvanceHour(23.5f, 1.0f, 1.0f) == Approx(0.5f));
    CHECK(AdvanceHour(kNoon, kNoon, 1.0f) == kNoon);
}
