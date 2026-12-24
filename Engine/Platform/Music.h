#pragma once

#include <atomic>
#include <filesystem>
#include <memory>
#include <thread>

#include "Core/Types.h"

struct SDL_AudioStream;

namespace nova {

// Plays one song over and over on the default sound device. A thread of its own decodes it a second
// ahead, so the frame rate never matters to it. Everything that goes wrong is logged and leaves
// silence: no sound card is no reason not to play.
class Music {
public:
    // volume: 0 = silent .. 1 = as recorded. Call on the main thread, after PlatformContext::Create().
    static std::unique_ptr<Music> Start(const std::filesystem::path& song, f32 volume);
    ~Music(); // stops at once

    Music(const Music&) = delete;
    Music& operator=(const Music&) = delete;

    // Gets quieter for that long, then ends. Returns at once.
    void FadeOut(f32 seconds) { m_fadeSeconds = seconds; }
    [[nodiscard]] bool Finished() const { return m_finished; } // faded out or failed

private:
    Music() = default;
    void Play(const std::stop_token& stop, const std::filesystem::path& song, f32 volume);

    std::atomic<f32> m_fadeSeconds = 0.0f; // 0 = not asked to
    std::atomic<bool> m_finished = false;
    std::jthread m_thread; // last: it uses the others
};

} // namespace nova
