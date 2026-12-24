#pragma once

#include <filesystem>
#include <memory>
#include <span>
#include <vector>

#include "Core/Error.h"
#include "Core/Types.h"
#include "Renderer/DX12/CommandQueue.h"
#include "Renderer/DX12/D3D12Common.h"
#include "Renderer/DX12/DescriptorHeap.h"
#include "Renderer/DX12/UploadRing.h"
#include "Renderer/ScreenImage.h"

namespace nova {

// The smaller copies of a picture (each half the size of the one before, down to 1 x 1), the
// picture itself first; colors premultiplied with alpha. RGBA, 8 bits each.
struct MipLevel {
    u32 width = 0;
    u32 height = 0;
    std::vector<u8> rgba;
};
std::vector<MipLevel> BuildMips(u32 width, u32 height, std::span<const u8> rgba);

// How a video's brightness (Y) and color (Cb, Cr), all 0..1, become red, green and blue:
// y = (Y - offset) * scale, r = y + redCr * (Cr - 128/255), and so on.
struct VideoColors {
    f32 redCr = 0.0f;
    f32 greenCb = 0.0f;
    f32 greenCr = 0.0f;
    f32 blueCb = 0.0f;
    f32 offset = 0.0f;
    f32 scale = 1.0f;
};
VideoColors ColorsOf(bool bt709, bool fullRange);

// Draws pictures and videos over the whole screen (the main menu).
class ImagePass {
public:
    static Result<std::unique_ptr<ImagePass>> Create(ID3D12Device* device, const std::filesystem::path& shaderDirectory,
                                                     DXGI_FORMAT renderTargetFormat);

    // Copies a picture to the GPU and waits for it (meant for start-up). Returns its number.
    Result<u32> Add(ID3D12Device* device, dx12::CommandQueue& queue, dx12::DescriptorHeap& heap, u32 width, u32 height,
                    std::span<const u8> rgba);
    // A video: a picture whose content changes. Black until the first SetVideoFrame. Even sizes only.
    Result<u32> AddVideo(ID3D12Device* device, dx12::DescriptorHeap& heap, u32 width, u32 height, const VideoColors& colors);
    // Its next frame as NV12 (see VideoFrame); shown from the next RecordUploads on.
    void SetVideoFrame(u32 image, std::vector<u8> nv12);
    // Copies new video frames to the GPU. What finds no room in the ring is tried again next time.
    void RecordUploads(ID3D12GraphicsCommandList* cmd, dx12::UploadRing& ring);
    // `heap` must be set on the command list, and the render target and viewport too.
    void Record(ID3D12GraphicsCommandList* cmd, const dx12::DescriptorHeap& heap, std::span<const ScreenImage> images,
                u32 viewportWidth, u32 viewportHeight) const;

private:
    ImagePass() = default;

    struct Texture {
        dx12::ComPtr<ID3D12Resource> resource; // a video's brightness
        u32 srv = 0;
        // Video only.
        dx12::ComPtr<ID3D12Resource> color; // its SRV follows the first one
        VideoColors colors;
        u32 width = 0;
        u32 height = 0;
        std::vector<u8> next;
        bool filled = false;
    };
    dx12::ComPtr<ID3D12RootSignature> m_rootSignature;
    dx12::ComPtr<ID3D12PipelineState> m_pipeline;
    dx12::ComPtr<ID3D12RootSignature> m_videoRootSignature;
    dx12::ComPtr<ID3D12PipelineState> m_videoPipeline;
    std::vector<Texture> m_textures;
};

} // namespace nova
