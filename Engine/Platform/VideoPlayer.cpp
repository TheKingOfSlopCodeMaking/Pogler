#include "Platform/VideoPlayer.h"

#include <algorithm>

#include <SDL3/SDL.h>

#include "Core/Log.h"

namespace nova {

Result<std::unique_ptr<VideoPlayer>> VideoPlayer::Start(const std::filesystem::path& path) {
    auto player = std::unique_ptr<VideoPlayer>(new VideoPlayer());
    player->m_thread = std::jthread([p = player.get(), path](const std::stop_token& stop) { p->Play(stop, path); });
    std::unique_lock lock(player->m_mutex);
    player->m_changed.wait(lock, [&] { return player->m_error.has_value() || !player->m_frames.empty(); });
    if (player->m_error) {
        return std::unexpected(*player->m_error); // the lock goes before the player: declared after it
    }
    return player;
}

VideoPlayer::~VideoPlayer() {
    m_thread.request_stop();
    if (m_thread.joinable()) {
        m_thread.join();
    }
}

std::optional<VideoFrame> VideoPlayer::Take(f64 seconds) {
    std::optional<VideoFrame> due;
    {
        const std::lock_guard lock(m_mutex);
        while (!m_frames.empty() && m_frames.front().seconds <= seconds) {
            m_counts.skipped += due ? 1 : 0;
            due = std::move(m_frames.front());
            m_frames.pop_front();
        }
        m_counts.shown += due ? 1 : 0;
    }
    if (due) {
        m_changed.notify_all();
    }
    return due;
}

VideoPlayer::Counts VideoPlayer::Statistics() const {
    const std::lock_guard lock(m_mutex);
    return m_counts;
}

void VideoPlayer::Play(const std::stop_token& stop, const std::filesystem::path& path) {
    // Loading keeps every core busy meanwhile; a late picture would be seen, a slightly later chunk not.
    SDL_SetCurrentThreadPriority(SDL_THREAD_PRIORITY_HIGH);
    const auto fail = [&](const Error& error) {
        {
            const std::lock_guard lock(m_mutex);
            m_error = error;
        }
        m_changed.notify_all();
    };
    auto file = VideoFile::Open(path);
    if (!file) {
        fail(file.error());
        return;
    }
    VideoFile& video = **file;
    m_format = video.Format();
    f64 offset = 0.0;  // where this repetition starts
    f64 last = 0.0;    // time of its last picture
    f64 step = 1.0 / 30.0;
    bool any = false;
    while (!stop.stop_requested()) {
        auto frame = video.Read();
        if (!frame) {
            NOVA_LOG_WARN("The video stops: {}", frame.error().message);
            fail(frame.error());
            return;
        }
        if (!*frame) {
            const auto rewound = video.Seek(0.0);
            if (!rewound || !any) {
                fail(rewound ? Error{"the video is empty"} : rewound.error());
                return;
            }
            offset += std::max(video.Seconds(), last + step);
            last = 0.0;
            any = false;
            NOVA_LOG_INFO("Menu video: from the start again");
            const std::lock_guard lock(m_mutex);
            ++m_counts.repeats;
            continue;
        }
        any = true;
        VideoFrame& f = **frame;
        step = f.seconds > last ? f.seconds - last : step;
        last = f.seconds;
        f.seconds += offset;
        std::unique_lock lock(m_mutex);
        m_frames.push_back(std::move(f));
        m_changed.notify_all();
        m_changed.wait(lock, stop, [&] { return m_frames.size() < kAhead; });
    }
    const std::lock_guard lock(m_mutex);
    m_frames.clear();
}

} // namespace nova
