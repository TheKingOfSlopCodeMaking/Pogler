#include "Core/Time.h"

#if defined(_WIN32)
#include <Windows.h>
#include <intrin.h>
#else
#include <ctime>
#endif

namespace nova {

Stopwatch::Stopwatch() : m_start(Clock::now()), m_last(m_start) {}

f64 Stopwatch::Lap() {
    const auto now = Clock::now();
    const std::chrono::duration<f64> delta = now - m_last;
    m_last = now;
    return delta.count();
}

f64 Stopwatch::Elapsed() const {
    const std::chrono::duration<f64> elapsed = Clock::now() - m_start;
    return elapsed.count();
}

void Stopwatch::Reset() {
    m_start = Clock::now();
    m_last = m_start;
}

f64 ThreadCpuSeconds() {
#if defined(_WIN32)
    // Windows counts a thread's time in ticks of the time stamp counter; GetThreadTimes only steps by 15 ms.
    static const f64 secondsPerTick = [] {
        const Stopwatch clock;
        const u64 start = __rdtsc();
        while (clock.Elapsed() < 0.005) {
        }
        return clock.Elapsed() / static_cast<f64>(__rdtsc() - start);
    }();
    ULONG64 ticks = 0;
    QueryThreadCycleTime(GetCurrentThread(), &ticks);
    return static_cast<f64>(ticks) * secondsPerTick;
#else
    timespec t{};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
    return static_cast<f64>(t.tv_sec) + static_cast<f64>(t.tv_nsec) * 1e-9;
#endif
}

FrameStats::FrameStats(f64 windowSeconds) : m_window(windowSeconds > 0.0 ? windowSeconds : 0.5) {}

bool FrameStats::AddFrame(f64 deltaSeconds) {
    if (deltaSeconds < 0.0) {
        deltaSeconds = 0.0;
    }
    ++m_totalFrames;
    ++m_accumulatedFrames;
    m_accumulatedSeconds += deltaSeconds;

    if (m_accumulatedSeconds < m_window) {
        return false;
    }

    m_averageFrameMs = (m_accumulatedSeconds * 1000.0) / static_cast<f64>(m_accumulatedFrames);
    m_averageFps = static_cast<f64>(m_accumulatedFrames) / m_accumulatedSeconds;
    m_accumulatedSeconds = 0.0;
    m_accumulatedFrames = 0;
    return true;
}

} // namespace nova
