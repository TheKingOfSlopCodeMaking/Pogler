#include "Platform/VideoFile.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>

#include "Platform/MediaFoundation.h"

namespace nova {

using Microsoft::WRL::ComPtr;

struct VideoFile::Impl {
    MediaSession session; // first: outlives the reader
    ComPtr<IMFSourceReader> reader;
    VideoFormat format;
    f64 seconds = 0.0;
    // The decoder's buffers can be larger than the picture.
    u32 stride = 0;
    u32 rows = 0;
    u32 left = 0;
    u32 top = 0;

    HRESULT ReadLayout();
};

namespace {

constexpr DWORD kStream = static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM);

} // namespace

HRESULT VideoFile::Impl::ReadLayout() {
    ComPtr<IMFMediaType> type;
    HRESULT hr = reader->GetCurrentMediaType(kStream, &type);
    if (FAILED(hr)) {
        return hr;
    }
    UINT32 width = 0, height = 0;
    if (hr = MFGetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, &width, &height); FAILED(hr)) {
        return hr;
    }
    rows = height;
    stride = static_cast<u32>(std::abs(static_cast<INT32>(MFGetAttributeUINT32(type.Get(), MF_MT_DEFAULT_STRIDE, width))));
    left = top = 0;
    MFVideoArea area{};
    if (SUCCEEDED(type->GetBlob(MF_MT_MINIMUM_DISPLAY_APERTURE, reinterpret_cast<UINT8*>(&area), sizeof(area), nullptr)) &&
        area.Area.cx > 0 && area.Area.cy > 0) {
        left = static_cast<u32>(std::max<int>(area.OffsetX.value, 0)) & ~1u;
        top = static_cast<u32>(std::max<int>(area.OffsetY.value, 0)) & ~1u;
        width = std::min(static_cast<u32>(area.Area.cx), width - std::min(left, width));
        height = std::min(static_cast<u32>(area.Area.cy), height - std::min(top, height));
    }
    format.width = width & ~1u;
    format.height = height & ~1u;
    const UINT32 matrix = MFGetAttributeUINT32(type.Get(), MF_MT_YUV_MATRIX, MFVideoTransferMatrix_Unknown);
    format.bt709 = matrix == MFVideoTransferMatrix_Unknown ? height >= 720 : matrix != MFVideoTransferMatrix_BT601;
    format.fullRange = MFGetAttributeUINT32(type.Get(), MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235) == MFNominalRange_0_255;
    return format.width == 0 || format.height == 0 || stride < left + format.width ? MF_E_INVALIDMEDIATYPE : S_OK;
}

VideoFile::VideoFile(std::unique_ptr<Impl> impl) : m_impl(std::move(impl)) {}
VideoFile::~VideoFile() = default;

const VideoFormat& VideoFile::Format() const {
    return m_impl->format;
}

f64 VideoFile::Seconds() const {
    return m_impl->seconds;
}

Result<std::unique_ptr<VideoFile>> VideoFile::Open(const std::filesystem::path& path) {
    if (std::error_code ignored; !std::filesystem::is_regular_file(path, ignored)) {
        return MakeError("Cannot play {}: there is no such file", path.string());
    }
    auto impl = std::make_unique<Impl>();
    HRESULT hr = impl->session.Status();
    if (SUCCEEDED(hr)) {
        hr = MFCreateSourceReaderFromURL(path.c_str(), nullptr, &impl->reader);
    }
    if (SUCCEEDED(hr)) {
        hr = impl->reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE);
    }
    if (SUCCEEDED(hr)) {
        hr = impl->reader->SetStreamSelection(kStream, TRUE);
    }
    ComPtr<IMFMediaType> wanted;
    if (SUCCEEDED(hr)) {
        hr = MFCreateMediaType(&wanted);
    }
    if (SUCCEEDED(hr)) {
        hr = wanted->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    }
    if (SUCCEEDED(hr)) {
        hr = wanted->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    }
    if (SUCCEEDED(hr)) {
        hr = impl->reader->SetCurrentMediaType(kStream, nullptr, wanted.Get());
    }
    if (SUCCEEDED(hr)) {
        hr = impl->ReadLayout();
    }
    if (FAILED(hr)) {
        return MakeError("Cannot play {} (0x{:08X})", path.string(), static_cast<u32>(hr));
    }
    PROPVARIANT length;
    PropVariantInit(&length);
    if (SUCCEEDED(impl->reader->GetPresentationAttribute(static_cast<DWORD>(MF_SOURCE_READER_MEDIASOURCE), MF_PD_DURATION, &length)) &&
        length.vt == VT_UI8) {
        impl->seconds = static_cast<f64>(length.uhVal.QuadPart) / 1e7;
    }
    PropVariantClear(&length);
    return std::unique_ptr<VideoFile>(new VideoFile(std::move(impl)));
}

Result<std::optional<VideoFrame>> VideoFile::Read() {
    Impl& s = *m_impl;
    for (;;) {
        DWORD flags = 0;
        LONGLONG time = 0;
        ComPtr<IMFSample> sample;
        HRESULT hr = s.reader->ReadSample(kStream, 0, nullptr, &flags, &time, &sample);
        if (SUCCEEDED(hr) && (flags & MF_SOURCE_READERF_ERROR) != 0) {
            hr = E_FAIL;
        }
        if (SUCCEEDED(hr) && (flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) != 0) {
            // The decoder tells its real buffer size with the first picture; the picture itself must stay.
            const VideoFormat before = s.format;
            hr = s.ReadLayout();
            if (SUCCEEDED(hr) && (before.width != s.format.width || before.height != s.format.height)) {
                return MakeError("The video changes its size from {} x {} to {} x {}", before.width, before.height, s.format.width,
                                 s.format.height);
            }
        }
        if (SUCCEEDED(hr) && sample) {
            ComPtr<IMFMediaBuffer> buffer;
            BYTE* data = nullptr;
            DWORD bytes = 0;
            hr = sample->ConvertToContiguousBuffer(&buffer);
            if (SUCCEEDED(hr)) {
                hr = buffer->Lock(&data, nullptr, &bytes);
            }
            if (SUCCEEDED(hr)) {
                const size_t width = s.format.width, height = s.format.height, stride = s.stride;
                const size_t color = stride * s.rows;
                VideoFrame frame{.seconds = static_cast<f64>(time) / 1e7, .nv12 = {}};
                const bool complete = bytes >= color + stride * (s.rows / 2);
                if (complete) {
                    frame.nv12.resize(width * height * 3 / 2);
                    u8* to = frame.nv12.data();
                    for (size_t y = 0; y < height; ++y, to += width) {
                        std::memcpy(to, data + (y + s.top) * stride + s.left, width);
                    }
                    for (size_t y = 0; y < height / 2; ++y, to += width) {
                        std::memcpy(to, data + color + (y + s.top / 2) * stride + s.left, width);
                    }
                }
                buffer->Unlock();
                if (!complete) {
                    return MakeError("The video's pictures are smaller than announced ({} bytes)", bytes);
                }
                return frame;
            }
        }
        if (FAILED(hr)) {
            return MakeError("Reading the video failed (0x{:08X})", static_cast<u32>(hr));
        }
        if ((flags & MF_SOURCE_READERF_ENDOFSTREAM) != 0) {
            return std::optional<VideoFrame>{};
        }
    }
}

Result<void> VideoFile::Seek(f64 seconds) {
    if (const HRESULT hr = SeekTo(*m_impl->reader.Get(), seconds); FAILED(hr)) {
        return MakeError("Moving within the video failed (0x{:08X})", static_cast<u32>(hr));
    }
    return {};
}

} // namespace nova
