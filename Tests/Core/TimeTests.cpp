#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <thread>

#include "Core/Time.h"

using nova::FrameStats;

TEST_CASE("FrameStats publishes an average once per window", "[core][time]") {
    FrameStats stats(0.5);

    // 1/16 s is exact in binary floating point, so the sums below are exact too.
    // 7 frames of 62.5 ms = 0.4375 s: still inside the window.
    for (int i = 0; i < 7; ++i) {
        REQUIRE_FALSE(stats.AddFrame(0.0625));
    }
    // The 8th frame completes 0.5 s.
    REQUIRE(stats.AddFrame(0.0625));
    CHECK(stats.AverageFps() == Catch::Approx(16.0));
    CHECK(stats.AverageFrameMs() == Catch::Approx(62.5));
    CHECK(stats.TotalFrames() == 8);
}

TEST_CASE("FrameStats starts a fresh window after publishing", "[core][time]") {
    FrameStats stats(0.1);
    REQUIRE(stats.AddFrame(0.1)); // one 100 ms frame -> 10 FPS
    CHECK(stats.AverageFps() == Catch::Approx(10.0));

    REQUIRE_FALSE(stats.AddFrame(0.01));
    for (int i = 0; i < 8; ++i) {
        REQUIRE_FALSE(stats.AddFrame(0.01));
    }
    REQUIRE(stats.AddFrame(0.0100001)); // 10 frames of ~10 ms -> ~100 FPS
    CHECK(stats.AverageFps() == Catch::Approx(100.0).epsilon(0.001));
}

TEST_CASE("FrameStats ignores negative deltas and invalid windows", "[core][time]") {
    FrameStats stats(-1.0); // falls back to 0.5 s
    REQUIRE_FALSE(stats.AddFrame(-5.0));
    REQUIRE_FALSE(stats.AddFrame(0.4));
    REQUIRE(stats.AddFrame(0.1));
    CHECK(stats.TotalFrames() == 3);
}

TEST_CASE("Stopwatch is monotonic", "[core][time]") {
    nova::Stopwatch watch;
    const double a = watch.Elapsed();
    const double lap = watch.Lap();
    const double b = watch.Elapsed();
    CHECK(a >= 0.0);
    CHECK(lap >= 0.0);
    CHECK(b >= a);
}

TEST_CASE("ThreadCpuSeconds counts work, not waiting", "[core][time]") {
    const nova::f64 start = nova::ThreadCpuSeconds();
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    const nova::f64 slept = nova::ThreadCpuSeconds();
    CHECK(slept - start < 0.02);
    const nova::Stopwatch clock;
    while (clock.Elapsed() < 0.06) {
    }
    const nova::f64 worked = nova::ThreadCpuSeconds() - slept;
    CHECK(worked > 0.005); // the machine may be busy with something else for a while
    CHECK(worked < 0.09);
}
