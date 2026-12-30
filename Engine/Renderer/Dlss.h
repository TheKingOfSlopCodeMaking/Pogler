#pragma once

#include <DirectXMath.h>

#include <filesystem>
#include <memory>
#include <string>

#include "Core/Error.h"
#include "Core/Types.h"
#include "Renderer/DisplayOptions.h"
#include "Renderer/DX12/D3D12Common.h"

namespace nova {

// NVIDIA DLSS through the NGX SDK: the upscaler (Super Resolution, DLAA) and frame generation (DLSS 3 and
// later). This is the only file that knows the SDK. Without it (NOVA_DLSS off), or on other graphics cards,
// everything is there and Support() says that nothing works.
//
// NGX is not thread-safe: everything is called on the render thread. A feature is created once per size and
// format while the GPU is idle; Upscale and Generate then record into the frame's command list. They leave
// their own descriptor heaps, root signatures and pipelines behind on it.
class Dlss {
public:
    struct Support {
        bool upscaling = false;
        std::string upscalingNote; // why not
        u32 maxGeneratedFrames = 0; // between two drawn ones
        std::string generationNote;
    };

    // `library`: the folder with nvngx_dlss.dll and nvngx_dlssg.dll. Never fails, see Support.
    static std::unique_ptr<Dlss> Create(ID3D12Device* device, const std::filesystem::path& library);
    ~Dlss(); // the GPU must be done with everything recorded

    Dlss(const Dlss&) = delete;
    Dlss& operator=(const Dlss&) = delete;

    [[nodiscard]] const Support& GetSupport() const { return m_support; }

    // The size to draw the scene at for a picture of `output`.
    [[nodiscard]] Extent2D RenderSize(DlssMode mode, Extent2D output) const;

    // These replace what there was. The command list has to be executed before the feature is used by others.
    Result<void> CreateUpscaler(ID3D12GraphicsCommandList* cmd, DlssMode mode, Extent2D render, Extent2D output);
    void ReleaseUpscaler();
    Result<void> CreateGenerator(ID3D12GraphicsCommandList* cmd, DXGI_FORMAT format, Extent2D render, Extent2D output);
    void ReleaseGenerator();

    struct UpscaleInputs {
        // Readable by pixel and compute shaders, at render size; the motion in pixels, from now to the last frame.
        ID3D12Resource* color = nullptr;
        ID3D12Resource* depth = nullptr;
        ID3D12Resource* motion = nullptr;
        ID3D12Resource* output = nullptr; // UNORDERED_ACCESS, at output size
        Extent2D render;
        f32 jitterX = 0.0f, jitterY = 0.0f; // how far the picture was moved, pixels to the right and down
        bool reset = false;                 // nothing in common with the last frame
    };
    Result<void> Upscale(ID3D12GraphicsCommandList* cmd, const UpscaleInputs& inputs);

    struct GenerateInputs {
        // NON_PIXEL_SHADER_RESOURCE. All pictures in the back buffer's format and size.
        ID3D12Resource* picture = nullptr;    // finished, with the user interface
        ID3D12Resource* pictureNoUi = nullptr;
        ID3D12Resource* ui = nullptr;         // premultiplied with alpha; may be null
        ID3D12Resource* depth = nullptr;
        ID3D12Resource* motion = nullptr;
        ID3D12Resource* output = nullptr;     // UNORDERED_ACCESS
        u32 index = 1, count = 1;             // which of how many between the last frame and this one
        bool hdr = false;
        bool reset = false;
        f32 jitterX = 0.0f, jitterY = 0.0f;
        // Without jitter, row vectors. Clip space here is relative to each frame's own camera.
        DirectX::XMFLOAT4X4 projection{};
        DirectX::XMFLOAT4X4 clipToPrevClip{};
        DirectX::XMFLOAT3 cameraPosition{}, cameraRight{}, cameraUp{}, cameraForward{};
        f32 nearZ = 0.01f, fovY = 1.0f, aspect = 1.0f;
    };
    Result<void> Generate(ID3D12GraphicsCommandList* cmd, const GenerateInputs& inputs);

private:
    struct Impl;
    explicit Dlss(std::unique_ptr<Impl> impl);

    Support m_support;
    std::unique_ptr<Impl> m_impl; // null = not there
};

} // namespace nova
