#include "Platform/AudioFile.h"

#include <cstring>

#include "Platform/MediaFoundation.h"

namespace nova {

using Microsoft::WRL::ComPtr;

struct AudioFile::Impl {
    MediaSession session; // first: outlives the reader
    ComPtr<IMFSourceReader> reader;
    u32 channels = 0;
    u32 sampleRate = 0;
};

namespace {

constexpr DWORD kStream = static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM);

std::unexpected<Error> Failed(const std::filesystem::path& path, const char* step, HRESULT hr) {
    return MakeError("Cannot play {}: {} failed (0x{:08X})", path.string(), step, static_cast<u32>(hr));
}

} // namespace

AudioFile::AudioFile(std::unique_ptr<Impl> impl) : m_impl(std::move(impl)) {}
AudioFile::~AudioFile() = default;

u32 AudioFile::Channels() const {
    return m_impl->channels;
}

u32 AudioFile::SampleRate() const {
    return m_impl->sampleRate;
}

Result<std::unique_ptr<AudioFile>> AudioFile::Open(const std::filesystem::path& path) {
    if (std::error_code ignored; !std::filesystem::is_regular_file(path, ignored)) {
        return MakeError("Cannot play {}: there is no such file", path.string());
    }
    auto impl = std::make_unique<Impl>();
    HRESULT hr = impl->session.Status();
    if (FAILED(hr)) {
        return Failed(path, "starting Media Foundation", hr);
    }
    if (hr = MFCreateSourceReaderFromURL(path.c_str(), nullptr, &impl->reader); FAILED(hr)) {
        return Failed(path, "opening it", hr);
    }
    // Sound only (a cover picture is a stream of its own), decoded to 16-bit samples.
    ComPtr<IMFMediaType> wanted;
    if (hr = impl->reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE); SUCCEEDED(hr)) {
        hr = impl->reader->SetStreamSelection(kStream, TRUE);
    }
    if (SUCCEEDED(hr)) {
        hr = MFCreateMediaType(&wanted);
    }
    if (SUCCEEDED(hr)) {
        hr = wanted->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    }
    if (SUCCEEDED(hr)) {
        hr = wanted->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
    }
    if (SUCCEEDED(hr)) {
        hr = wanted->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    }
    if (SUCCEEDED(hr)) {
        hr = impl->reader->SetCurrentMediaType(kStream, nullptr, wanted.Get());
    }
    ComPtr<IMFMediaType> given;
    if (SUCCEEDED(hr)) {
        hr = impl->reader->GetCurrentMediaType(kStream, &given);
    }
    UINT32 channels = 0, rate = 0, bits = 0;
    if (SUCCEEDED(hr)) {
        hr = given->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &channels);
    }
    if (SUCCEEDED(hr)) {
        hr = given->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &rate);
    }
    if (SUCCEEDED(hr)) {
        hr = given->GetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, &bits);
    }
    if (FAILED(hr)) {
        return Failed(path, "choosing the format", hr);
    }
    if (channels == 0 || channels > 8 || rate == 0 || bits != 16) {
        return MakeError("Cannot play {}: {} channels, {} Hz, {} bits are not supported", path.string(), channels, rate, bits);
    }
    impl->channels = channels;
    impl->sampleRate = rate;
    return std::unique_ptr<AudioFile>(new AudioFile(std::move(impl)));
}

Result<std::vector<i16>> AudioFile::Read() {
    for (;;) {
        DWORD flags = 0;
        ComPtr<IMFSample> sample;
        HRESULT hr = m_impl->reader->ReadSample(kStream, 0, nullptr, &flags, nullptr, &sample);
        if (FAILED(hr) || (flags & MF_SOURCE_READERF_ERROR) != 0) {
            return MakeError("Reading the sound file failed (0x{:08X})", static_cast<u32>(hr));
        }
        if (sample) {
            ComPtr<IMFMediaBuffer> buffer;
            if (hr = sample->ConvertToContiguousBuffer(&buffer); FAILED(hr)) {
                return MakeError("Reading the sound file failed (0x{:08X})", static_cast<u32>(hr));
            }
            BYTE* data = nullptr;
            DWORD bytes = 0;
            if (hr = buffer->Lock(&data, nullptr, &bytes); FAILED(hr)) {
                return MakeError("Reading the sound file failed (0x{:08X})", static_cast<u32>(hr));
            }
            std::vector<i16> samples(bytes / sizeof(i16));
            std::memcpy(samples.data(), data, samples.size() * sizeof(i16));
            buffer->Unlock();
            if (!samples.empty()) {
                return samples;
            }
        }
        if ((flags & MF_SOURCE_READERF_ENDOFSTREAM) != 0) {
            return std::vector<i16>{};
        }
    }
}

Result<void> AudioFile::Rewind() {
    if (const HRESULT hr = SeekTo(*m_impl->reader.Get(), 0.0); FAILED(hr)) {
        return MakeError("Going back to the start of the sound file failed (0x{:08X})", static_cast<u32>(hr));
    }
    return {};
}

} // namespace nova
