#pragma once

#include <filesystem>
#include <memory>
#include <optional>
#include <vector>

#include "Core/Error.h"
#include "Core/Types.h"

namespace nova {

struct VideoFormat {
    u32 width = 0; // even, like the height
    u32 height = 0;
    bool bt709 = true;      // how brightness and color are mixed: BT.709 (HD), else BT.601
    bool fullRange = false; // brightness uses 0..255, else 16..235

    [[nodiscard]] f32 Aspect() const { return static_cast<f32>(width) / static_cast<f32>(height); }
};

// One picture as NV12: width x height bytes of brightness, then half as many rows of color, where two
// bytes (Cb, Cr) stand for 2 x 2 pixels. No padding.
struct VideoFrame {
    f64 seconds = 0.0; // when it is to be shown, from the start of the video
    std::vector<u8> nv12;
};

// Decodes the pictures of a video file (MP4 with H.264 and whatever else Windows' Media Foundation knows); its
// sound is ignored. Use it on one thread only: the one that opened it.
class VideoFile {
public:
    static Result<std::unique_ptr<VideoFile>> Open(const std::filesystem::path& path);
    ~VideoFile();

    VideoFile(const VideoFile&) = delete;
    VideoFile& operator=(const VideoFile&) = delete;

    [[nodiscard]] const VideoFormat& Format() const;
    [[nodiscard]] f64 Seconds() const; // length

    Result<std::optional<VideoFrame>> Read(); // nullopt at the end
    // Goes on from the last complete picture stored at or before that time.
    Result<void> Seek(f64 seconds);

private:
    struct Impl;
    explicit VideoFile(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> m_impl;
};

} // namespace nova
