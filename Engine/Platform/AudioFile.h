#pragma once

#include <filesystem>
#include <memory>
#include <vector>

#include "Core/Error.h"
#include "Core/Types.h"

namespace nova {

// Reads a sound file (MP3, WAV, M4A, WMA: whatever Windows' Media Foundation knows) piece by piece as
// 16-bit samples. Use it on one thread only: the one that opened it.
class AudioFile {
public:
    static Result<std::unique_ptr<AudioFile>> Open(const std::filesystem::path& path);
    ~AudioFile();

    AudioFile(const AudioFile&) = delete;
    AudioFile& operator=(const AudioFile&) = delete;

    [[nodiscard]] u32 Channels() const;
    [[nodiscard]] u32 SampleRate() const;

    // The next piece, channels interleaved; empty at the end of the file.
    Result<std::vector<i16>> Read();
    Result<void> Rewind();

private:
    struct Impl;
    explicit AudioFile(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> m_impl;
};

} // namespace nova
