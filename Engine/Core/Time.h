#pragma once

#include <chrono>

#include "Core/Types.h"

namespace nova {

// Monotonic stopwatch based on std::chrono::steady_clock.
class Stopwatch {
public:
    Stopwatch();

    // Seconds since the previous Lap() (or construction / Reset()).
    f64 Lap();
    // Seconds since construction / Reset(), not affected by Lap().
    [[nodiscard]] f64 Elapsed() const;
    void Reset();

private:
    using Clock = std::chrono::steady_clock;
    Clock::time_point m_start;
    Clock::time_point m_last;
};

// Processor time used by the calling thread so far. Compared with a Stopwatch it tells work from waiting.
[[nodiscard]] f64 ThreadCpuSeconds();

// Rolling frame-time statistics, averaged over a fixed time window so the displayed
// numbers are readable instead of flickering every frame.
class FrameStats {
public:
    explicit FrameStats(f64 windowSeconds = 0.5);

    // Records one frame. Returns true when a new average has just been published.
    bool AddFrame(f64 deltaSeconds);

    [[nodiscard]] f64 AverageFps() const { return m_averageFps; }
    [[nodiscard]] f64 AverageFrameMs() const { return m_averageFrameMs; }
    [[nodiscard]] u64 TotalFrames() const { return m_totalFrames; }

private:
    f64 m_window;
    f64 m_accumulatedSeconds = 0.0;
    u64 m_accumulatedFrames = 0;
    u64 m_totalFrames = 0;
    f64 m_averageFps = 0.0;
    f64 m_averageFrameMs = 0.0;
};

} // namespace nova
