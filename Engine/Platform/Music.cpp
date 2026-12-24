#include "Platform/Music.h"

#include <algorithm>
#include <chrono>

#include <SDL3/SDL.h>

#include "Core/Log.h"
#include "Core/Time.h"
#include "Platform/AudioFile.h"

namespace nova {

std::unique_ptr<Music> Music::Start(const std::filesystem::path& song, f32 volume) {
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) { // counted: undone by the destructor
        NOVA_LOG_WARN("No music, there is no sound device: {}", SDL_GetError());
        return nullptr;
    }
    auto music = std::unique_ptr<Music>(new Music());
    music->m_thread = std::jthread([m = music.get(), song, volume](const std::stop_token& stop) {
        m->Play(stop, song, volume);
        m->m_finished = true;
    });
    return music;
}

Music::~Music() {
    m_thread.request_stop();
    m_thread.join();
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
}

void Music::Play(const std::stop_token& stop, const std::filesystem::path& song, f32 volume) {
    auto file = AudioFile::Open(song);
    if (!file) {
        NOVA_LOG_WARN("No music: {}", file.error().message);
        return;
    }
    AudioFile& source = **file;
    const SDL_AudioSpec spec{.format = SDL_AUDIO_S16, .channels = static_cast<int>(source.Channels()), .freq = static_cast<int>(source.SampleRate())};
    const std::unique_ptr<SDL_AudioStream, decltype(&SDL_DestroyAudioStream)> stream(
        SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr), &SDL_DestroyAudioStream);
    if (!stream || !SDL_SetAudioStreamGain(stream.get(), volume)) {
        NOVA_LOG_WARN("No music: {}", SDL_GetError());
        return;
    }
    const char* driver = SDL_GetCurrentAudioDriver();
    NOVA_LOG_INFO("Music: {} ({} channels, {} Hz, {}), volume {:.2f}", song.filename().string(), spec.channels, spec.freq,
                  driver ? driver : "?", volume);

    const int secondBytes = spec.freq * spec.channels * static_cast<int>(sizeof(i16));
    bool playing = false;
    bool anything = false; // read since the last start: an empty file must not spin
    f32 fade = 1.0f;
    Stopwatch clock;
    while (!stop.stop_requested()) {
        while (SDL_GetAudioStreamQueued(stream.get()) < secondBytes) {
            const auto samples = source.Read();
            if (!samples) {
                NOVA_LOG_WARN("The music stops: {}", samples.error().message);
                return;
            }
            if (samples->empty()) {
                const auto rewound = source.Rewind();
                if (!rewound || !anything) {
                    NOVA_LOG_WARN("The music stops: {}", rewound ? "the song is empty" : rewound.error().message);
                    return;
                }
                anything = false;
                NOVA_LOG_INFO("Music: from the start again");
                continue;
            }
            anything = true;
            if (!SDL_PutAudioStreamData(stream.get(), samples->data(), static_cast<int>(samples->size() * sizeof(i16)))) {
                NOVA_LOG_WARN("The music stops: {}", SDL_GetError());
                return;
            }
        }
        if (!playing) {
            playing = true;
            SDL_ResumeAudioStreamDevice(stream.get()); // opened paused
        }
        const f32 passed = static_cast<f32>(clock.Lap());
        if (const f32 seconds = m_fadeSeconds; seconds > 0.0f) {
            fade -= passed / seconds;
            if (fade <= 0.0f) {
                NOVA_LOG_INFO("Music: faded out");
                return;
            }
            SDL_SetAudioStreamGain(stream.get(), volume * fade * fade); // squared: even to the ear
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
}

} // namespace nova
