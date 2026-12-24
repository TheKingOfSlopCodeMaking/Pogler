#pragma once

#include <array>
#include <string>
#include <string_view>
#include <vector>

#include "Core/Time.h"
#include "Core/Types.h"

// Profiling hooks. With the CMake option NOVA_TRACY=ON the zones and frame marks go to the Tracy
// profiler (on demand: no cost until a Tracy viewer connects); otherwise they compile to nothing.
#if defined(NOVA_TRACY)
#include <tracy/Tracy.hpp>
#define NOVA_PROFILE_ZONE(name) ZoneScopedN(name)
#define NOVA_PROFILE_FRAME() FrameMark
#else
#define NOVA_PROFILE_ZONE(name) ((void)0)
#define NOVA_PROFILE_FRAME() ((void)0)
#endif

namespace nova {

// Per-frame CPU time of named sections (physics, water, ...), always on and cheap: a few
// stopwatch reads per frame. Keeps every frame's sample (up to kMaxStoredFrames) so a run can be
// summarised with averages, percentiles and maxima, plus a smoothed recent value for display.
class FrameProfiler {
public:
    static constexpr u32 kMaxSections = 16;
    static constexpr size_t kMaxStoredFrames = 200'000; // ~1 hour at 60 FPS; 13 MiB at most

    struct Summary {
        std::string name;
        f64 averageMs = 0.0;
        f64 p50Ms = 0.0;
        f64 p99Ms = 0.0;
        f64 maxMs = 0.0;
    };

    // Registers a section; returns its index for Record() and Scope.
    u32 AddSection(std::string_view name);
    // Adds time to a section in the current frame (several calls per frame add up).
    void Record(u32 section, f64 milliseconds);
    // Closes the current frame: its section times and total frame time become one sample.
    void EndFrame(f64 frameMilliseconds);
    void Reset(); // forgets all samples, keeps the sections

    [[nodiscard]] u32 SectionCount() const { return static_cast<u32>(m_names.size()); }
    [[nodiscard]] const std::string& SectionName(u32 section) const { return m_names[section]; }
    [[nodiscard]] size_t FrameCount() const { return m_frames; }
    // Exponentially smoothed time of a section (about the last second), for live display.
    [[nodiscard]] f64 RecentMs(u32 section) const { return m_recent[section]; }

    // Statistics over every stored frame: one entry per section, then "frame" (total frame time).
    [[nodiscard]] std::vector<Summary> Summarize() const;

    struct SlowFrame {
        size_t frame = 0; // since the last Reset
        f64 milliseconds = 0.0;
        std::vector<f32> sectionMs; // by section index
    };
    // The slowest stored frames, slowest first, with what each section took in them.
    [[nodiscard]] std::vector<SlowFrame> Slowest(size_t count) const;

    class Scope {
    public:
        Scope(FrameProfiler& profiler, u32 section) : m_profiler(profiler), m_section(section) {}
        ~Scope() { m_profiler.Record(m_section, m_clock.Elapsed() * 1000.0); }
        Scope(const Scope&) = delete;
        Scope& operator=(const Scope&) = delete;

    private:
        FrameProfiler& m_profiler;
        u32 m_section;
        Stopwatch m_clock;
    };

private:
    std::vector<std::string> m_names;
    std::array<f64, kMaxSections> m_current{};
    std::array<f64, kMaxSections> m_recent{};
    std::array<std::vector<f32>, kMaxSections> m_samples;
    std::vector<f32> m_frameSamples;
    size_t m_frames = 0;
};

} // namespace nova
