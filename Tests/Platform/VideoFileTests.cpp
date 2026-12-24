#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <thread>

#include "Platform/VideoFile.h"
#include "Platform/VideoPlayer.h"
#include "Renderer/ImagePass.h"

using namespace nova;
using Catch::Approx;

namespace {
const std::filesystem::path kVideo = std::filesystem::path(NOVA_PROJECT_DIR) / "UI" / "video_backround.mp4";

void SkipWithoutVideo() {
    if (!std::filesystem::exists(kVideo)) {
        SKIP("the menu's video is not part of the repository");
    }
}
} // namespace

TEST_CASE("The menu's video decodes, ends and starts again", "[platform][menu][video]") {
    SkipWithoutVideo();
    auto file = VideoFile::Open(kVideo);
    REQUIRE(file.has_value());
    VideoFile& video = **file;
    CHECK(video.Format().width == 1560);
    CHECK(video.Format().height == 866);
    CHECK(video.Format().bt709);
    CHECK_FALSE(video.Format().fullRange);
    CHECK(video.Seconds() == Approx(50.4).margin(0.1));

    f64 last = -1.0;
    for (int i = 0; i < 30; ++i) {
        const auto frame = video.Read();
        REQUIRE(frame.has_value());
        REQUIRE(frame->has_value());
        CHECK((*frame)->nv12.size() == size_t{1560} * 866 * 3 / 2);
        CHECK((*frame)->seconds > last);
        last = (*frame)->seconds;
        const auto [low, high] = std::ranges::minmax_element((*frame)->nv12.begin(), (*frame)->nv12.begin() + 1560 * 866);
        CHECK(int{*high} - int{*low} > 20); // a picture, not one gray
    }
    CHECK(last == Approx(29.0 / 30.0).margin(0.05));

    REQUIRE(video.Seek(video.Seconds() - 0.5).has_value());
    int rest = 0;
    for (;; ++rest) {
        const auto frame = video.Read();
        REQUIRE(frame.has_value());
        if (!frame->has_value()) {
            break;
        }
        last = (*frame)->seconds;
    }
    CHECK(rest >= 10);
    CHECK(last > 50.0);
    REQUIRE(video.Seek(0.0).has_value());
    const auto again = video.Read();
    REQUIRE((again.has_value() && again->has_value()));
    CHECK((*again)->seconds < 0.05);
}

TEST_CASE("The player hands out the picture of the moment and skips late ones", "[platform][menu][video]") {
    SkipWithoutVideo();
    auto started = VideoPlayer::Start(kVideo);
    REQUIRE(started.has_value());
    VideoPlayer& player = **started;
    const auto wait = [] { std::this_thread::sleep_for(std::chrono::milliseconds(400)); }; // decodes ahead
    wait();
    const auto first = player.Take(0.0);
    REQUIRE(first.has_value());
    CHECK(first->seconds < 0.01);
    CHECK_FALSE(player.Take(0.0).has_value()); // the same moment: nothing new
    wait();
    const auto later = player.Take(0.1); // three pictures further
    REQUIRE(later.has_value());
    CHECK(later->seconds == Approx(0.1).margin(0.035));
    CHECK(player.Statistics().shown == 2);
    CHECK(player.Statistics().skipped >= 1);
    player.Stop();
}

TEST_CASE("A missing or broken video is an error, not a crash", "[platform][menu][video]") {
    CHECK_FALSE(VideoPlayer::Start("no_such_video.mp4").has_value());
    const auto path = std::filesystem::temp_directory_path() / "nova_not_a_video.mp4";
    std::ofstream(path) << "this is not a video";
    CHECK_FALSE(VideoPlayer::Start(path).has_value());
    std::filesystem::remove(path);
}

TEST_CASE("Video colors become red, green and blue", "[renderer][menu][video]") {
    const auto convert = [](const VideoColors& c, f32 y, f32 cb, f32 cr) {
        const f32 b = (y / 255.0f - c.offset) * c.scale, u = (cb - 128.0f) / 255.0f, v = (cr - 128.0f) / 255.0f;
        return std::array<f32, 3>{b + c.redCr * v, b + c.greenCb * u + c.greenCr * v, b + c.blueCb * u};
    };
    const VideoColors hd = ColorsOf(true, false);
    for (const f32 v : convert(hd, 235, 128, 128)) {
        CHECK(v == Approx(1.0f).margin(0.002)); // white
    }
    for (const f32 v : convert(hd, 16, 128, 128)) {
        CHECK(v == Approx(0.0f).margin(0.002)); // black
    }
    const auto red = convert(hd, 63, 102, 240); // pure red in BT.709
    CHECK(red[0] == Approx(1.0f).margin(0.01));
    CHECK(red[1] == Approx(0.0f).margin(0.01));
    CHECK(red[2] == Approx(0.0f).margin(0.01));
    const auto blue = convert(ColorsOf(false, true), 29, 255, 107); // pure blue in BT.601, full range
    CHECK(blue[0] == Approx(0.0f).margin(0.01));
    CHECK(blue[1] == Approx(0.0f).margin(0.01));
    CHECK(blue[2] == Approx(1.0f).margin(0.01));
}
