#pragma once

#include <condition_variable>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>

#include "Core/Types.h"
#include "Platform/VideoFile.h"

namespace nova {

// Plays a video without its sound, over and over. A thread of its own decodes a few pictures ahead; the
// caller asks for the picture that belongs to the present moment.
class VideoPlayer {
public:
    // Waits until the first picture is there. An error (no file, no decoder) means there is nothing to play.
    static Result<std::unique_ptr<VideoPlayer>> Start(const std::filesystem::path& path);
    ~VideoPlayer(); // waits for the thread, briefly

    VideoPlayer(const VideoPlayer&) = delete;
    VideoPlayer& operator=(const VideoPlayer&) = delete;

    [[nodiscard]] const VideoFormat& Format() const { return m_format; }

    // The newest picture due `seconds` after the start, if it was not handed out yet; older ones are
    // skipped. Never waits. Time goes on across repetitions.
    std::optional<VideoFrame> Take(f64 seconds);
    // Ends the thread soon and lets go of the file; returns at once.
    void Stop() { m_thread.request_stop(); }

    struct Counts {
        u32 shown = 0;
        u32 skipped = 0;
        u32 repeats = 0;
    };
    [[nodiscard]] Counts Statistics() const;

private:
    VideoPlayer() = default;
    void Play(const std::stop_token& stop, const std::filesystem::path& path);

    static constexpr size_t kAhead = 6;

    VideoFormat m_format; // set before Start returns
    mutable std::mutex m_mutex;
    std::condition_variable_any m_changed;
    std::deque<VideoFrame> m_frames; // guarded, like what follows
    std::optional<Error> m_error;
    Counts m_counts;
    std::jthread m_thread; // last: it uses the others
};

} // namespace nova
