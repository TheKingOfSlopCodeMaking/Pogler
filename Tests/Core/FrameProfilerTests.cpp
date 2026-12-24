#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "Core/FrameProfiler.h"

using namespace nova;

TEST_CASE("FrameProfiler sums a section within a frame and summarises over frames", "[core][profiler]") {
    FrameProfiler profiler;
    const u32 water = profiler.AddSection("water");
    const u32 physics = profiler.AddSection("physics");
    REQUIRE(profiler.SectionCount() == 2);
    REQUIRE(profiler.SectionName(water) == "water");

    // 100 frames: water 1 ms (two calls of 0.5), physics 2 ms, except one 50 ms physics spike.
    for (int frame = 0; frame < 100; ++frame) {
        profiler.Record(water, 0.5);
        profiler.Record(water, 0.5);
        profiler.Record(physics, frame == 42 ? 50.0 : 2.0);
        profiler.EndFrame(frame == 42 ? 60.0 : 10.0);
    }
    REQUIRE(profiler.FrameCount() == 100);

    const auto summary = profiler.Summarize();
    REQUIRE(summary.size() == 3); // two sections + the frame total
    CHECK(summary[0].name == "water");
    CHECK(summary[0].averageMs == Catch::Approx(1.0));
    CHECK(summary[0].maxMs == Catch::Approx(1.0));
    CHECK(summary[1].averageMs == Catch::Approx((99 * 2.0 + 50.0) / 100.0));
    CHECK(summary[1].p50Ms == Catch::Approx(2.0));
    CHECK(summary[1].maxMs == Catch::Approx(50.0));
    CHECK(summary[2].name == "frame");
    CHECK(summary[2].p50Ms == Catch::Approx(10.0));
    CHECK(summary[2].maxMs == Catch::Approx(60.0));
    CHECK(profiler.RecentMs(water) > 0.5); // smoothing converges towards 1 ms
}

TEST_CASE("FrameProfiler scopes record elapsed time and Reset forgets samples", "[core][profiler]") {
    FrameProfiler profiler;
    const u32 section = profiler.AddSection("work");
    {
        FrameProfiler::Scope scope(profiler, section);
        volatile u64 sink = 0;
        for (u64 i = 0; i < 100'000; ++i) {
            sink = sink + i;
        }
    }
    profiler.EndFrame(1.0);
    const auto summary = profiler.Summarize();
    CHECK(summary[0].maxMs >= 0.0);
    CHECK(summary[0].maxMs < 1000.0);

    profiler.Reset();
    CHECK(profiler.FrameCount() == 0);
    CHECK(profiler.Summarize()[0].averageMs == 0.0);
}

TEST_CASE("FrameProfiler tells what the slowest frames were spent on", "[core][profiler]") {
    FrameProfiler profiler;
    const u32 water = profiler.AddSection("water");
    const u32 physics = profiler.AddSection("physics");
    for (int frame = 0; frame < 50; ++frame) {
        profiler.Record(water, frame == 10 ? 30.0 : 1.0);
        profiler.Record(physics, frame == 20 ? 60.0 : 2.0);
        profiler.EndFrame(frame == 10 ? 35.0 : frame == 20 ? 65.0 : 5.0);
    }
    const auto slowest = profiler.Slowest(2);
    REQUIRE(slowest.size() == 2);
    CHECK(slowest[0].frame == 20);
    CHECK(slowest[0].milliseconds == Catch::Approx(65.0));
    REQUIRE(slowest[0].sectionMs.size() == 2);
    CHECK(slowest[0].sectionMs[physics] == Catch::Approx(60.0));
    CHECK(slowest[1].frame == 10);
    CHECK(slowest[1].sectionMs[water] == Catch::Approx(30.0));
    CHECK(profiler.Slowest(1000).size() == 50);
}
