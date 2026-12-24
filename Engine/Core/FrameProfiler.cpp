#include "Core/FrameProfiler.h"

#include <algorithm>
#include <numeric>

#include "Core/Assert.h"

namespace nova {
namespace {

FrameProfiler::Summary Summarize(std::string name, std::vector<f32> samples) {
    FrameProfiler::Summary summary{.name = std::move(name)};
    if (samples.empty()) {
        return summary;
    }
    f64 total = 0.0;
    for (const f32 s : samples) {
        total += s;
    }
    summary.averageMs = total / static_cast<f64>(samples.size());
    auto percentile = [&](f64 p) {
        const size_t index = std::min(samples.size() - 1, static_cast<size_t>(p * static_cast<f64>(samples.size() - 1) + 0.5));
        std::nth_element(samples.begin(), samples.begin() + static_cast<std::ptrdiff_t>(index), samples.end());
        return static_cast<f64>(samples[index]);
    };
    summary.p50Ms = percentile(0.50);
    summary.p99Ms = percentile(0.99);
    summary.maxMs = *std::max_element(samples.begin(), samples.end());
    return summary;
}

} // namespace

u32 FrameProfiler::AddSection(std::string_view name) {
    NOVA_ASSERT(m_names.size() < kMaxSections);
    m_names.emplace_back(name);
    return static_cast<u32>(m_names.size() - 1);
}

void FrameProfiler::Record(u32 section, f64 milliseconds) {
    NOVA_ASSERT(section < m_names.size());
    m_current[section] += milliseconds;
}

void FrameProfiler::EndFrame(f64 frameMilliseconds) {
    constexpr f64 kSmoothing = 0.02; // ~50 frames
    const bool store = m_frames < kMaxStoredFrames;
    for (size_t i = 0; i < m_names.size(); ++i) {
        m_recent[i] += (m_current[i] - m_recent[i]) * kSmoothing;
        if (store) {
            m_samples[i].push_back(static_cast<f32>(m_current[i]));
        }
        m_current[i] = 0.0;
    }
    if (store) {
        m_frameSamples.push_back(static_cast<f32>(frameMilliseconds));
    }
    ++m_frames;
}

void FrameProfiler::Reset() {
    for (auto& samples : m_samples) {
        samples.clear();
    }
    m_frameSamples.clear();
    m_current.fill(0.0);
    m_recent.fill(0.0);
    m_frames = 0;
}

std::vector<FrameProfiler::Summary> FrameProfiler::Summarize() const {
    std::vector<Summary> result;
    result.reserve(m_names.size() + 1);
    for (size_t i = 0; i < m_names.size(); ++i) {
        result.push_back(nova::Summarize(m_names[i], m_samples[i]));
    }
    result.push_back(nova::Summarize("frame", m_frameSamples));
    return result;
}

std::vector<FrameProfiler::SlowFrame> FrameProfiler::Slowest(size_t count) const {
    std::vector<size_t> order(m_frameSamples.size());
    std::iota(order.begin(), order.end(), size_t{0});
    count = std::min(count, order.size());
    std::partial_sort(order.begin(), order.begin() + static_cast<std::ptrdiff_t>(count), order.end(),
                      [&](size_t a, size_t b) { return m_frameSamples[a] > m_frameSamples[b]; });
    std::vector<SlowFrame> result;
    result.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        SlowFrame slow{.frame = order[i], .milliseconds = m_frameSamples[order[i]]};
        for (size_t section = 0; section < m_names.size(); ++section) {
            slow.sectionMs.push_back(m_samples[section][order[i]]);
        }
        result.push_back(std::move(slow));
    }
    return result;
}

} // namespace nova
