#pragma once

#include <DirectXMath.h>

#include <array>
#include <filesystem>
#include <memory>

#include "Core/Error.h"
#include "Core/Types.h"
#include "Renderer/DX12/D3D12Common.h"

namespace nova {

namespace dx12 {
class UploadRing;
}

struct SkyParameters {
    DirectX::XMFLOAT4X4 viewProjectionCameraRelative{}; // row-vector, not transposed (jittered)
    DirectX::XMFLOAT3 sunDirection{};                   // direction light travels
    DirectX::XMFLOAT3 horizonColor{};                   // linear (= fog color)
    DirectX::XMFLOAT3 zenithColor{};                    // linear
    f32 sunIntensity = 1.0f;
    DirectX::XMFLOAT3 sunColor{1.0f, 1.0f, 1.0f};
    f32 stars = 0.0f;
};

// Camera data the screen-space passes share (b1 in Post.hlsl). Matrices are row-vector, not
// transposed; positions camera-relative.
struct PostFrameData {
    DirectX::XMFLOAT4X4 viewProjection{};             // jittered
    DirectX::XMFLOAT4X4 viewProjectionNoJitter{};
    DirectX::XMFLOAT4X4 prevViewProjectionNoJitter{}; // last frame, relative to last frame's camera
    DirectX::XMFLOAT3 cameraDelta{};                  // camera position minus last frame's
    u32 frameIndex = 0;
    u32 width = 0;
    u32 height = 0;
    bool historyValid = false;
    f32 ssaoRadius = 0.5f;   // meters
    f32 ssaoStrength = 1.0f;
    DirectX::XMFLOAT3 cloudDark{}; // see SkyLook in Sky.hlsli
    DirectX::XMFLOAT3 cloudGlow{};
    f32 clouds = 0.0f;
    f32 timeSeconds = 0.0f;
};

// The last step from the scene to the screen.
struct TonemapParameters {
    f32 exposure = 1.0f;
    f32 bloomIntensity = 0.0f;
    u32 debugView = 0; // 0 = normal, 1 = show the SSAO, 2 = show the bloom
    // Size of the scene if it is not that of the target: it is scaled then. 0 = the same.
    u32 sceneWidth = 0;
    u32 sceneHeight = 0;
    // HDR10 target: how bright white paper and the brightest spot are. Without it an sRGB target.
    bool hdr = false;
    f32 paperWhiteNits = 200.0f;
    f32 peakNits = 1000.0f;
    bool raw = false; // the sRGB target is bound without its encoding view: the shader encodes
};

// Full-screen passes around the HDR scene (see Post.hlsl): sky, SSAO + blur, TAA resolve, bloom
// down/upsampling and tone mapping. The caller owns the render targets, their resource states and
// the bound render targets/viewports; this class only records the draws. The shader-visible
// heap holding every SRV passed in must be bound.
class PostProcess {
public:
    struct Formats {
        DXGI_FORMAT hdr;
        DXGI_FORMAT backBuffer;    // a view that encodes to sRGB
        DXGI_FORMAT backBufferRaw; // the same buffer without
        DXGI_FORMAT backBufferHdr; // HDR10
        DXGI_FORMAT velocity;
        DXGI_FORMAT ao;
        DXGI_FORMAT bloom;
        DXGI_FORMAT depth; // bound read-only while the sky is drawn
    };

    static Result<std::unique_ptr<PostProcess>> Create(ID3D12Device* device, const std::filesystem::path& shaderDirectory,
                                                       const Formats& formats);

    // Uploads this frame's camera data; call once per frame before the screen-space passes.
    bool BeginFrame(dx12::UploadRing& ring, const PostFrameData& frame);

    void Sky(ID3D12GraphicsCommandList* cmd, const SkyParameters& sky) const;
    void Ssao(ID3D12GraphicsCommandList* cmd, D3D12_GPU_DESCRIPTOR_HANDLE depth) const;
    void SsaoBlur(ID3D12GraphicsCommandList* cmd, D3D12_GPU_DESCRIPTOR_HANDLE rawAo, D3D12_GPU_DESCRIPTOR_HANDLE depth) const;
    void Taa(ID3D12GraphicsCommandList* cmd, D3D12_GPU_DESCRIPTOR_HANDLE current, D3D12_GPU_DESCRIPTOR_HANDLE history,
             D3D12_GPU_DESCRIPTOR_HANDLE depth) const;
    // Source of `sourceWidth` x `sourceHeight` into the bound (half-size) target; threshold 0 = none.
    void BloomDownsample(ID3D12GraphicsCommandList* cmd, D3D12_GPU_DESCRIPTOR_HANDLE source, u32 sourceWidth,
                         u32 sourceHeight, f32 threshold, f32 knee) const;
    // Adds the blurred source (smaller level) onto the bound target.
    void BloomUpsample(ID3D12GraphicsCommandList* cmd, D3D12_GPU_DESCRIPTOR_HANDLE source, u32 sourceWidth,
                       u32 sourceHeight, f32 radius) const;
    // How far everything that stands still moved on the screen since the last frame, in pixels, from now to then.
    void Velocity(ID3D12GraphicsCommandList* cmd, D3D12_GPU_DESCRIPTOR_HANDLE depth) const;
    void Tonemap(ID3D12GraphicsCommandList* cmd, D3D12_GPU_DESCRIPTOR_HANDLE scene, D3D12_GPU_DESCRIPTOR_HANDLE bloom,
                 D3D12_GPU_DESCRIPTOR_HANDLE ssao, const TonemapParameters& parameters) const;
    // Lays a picture with sRGB-encoded colors, premultiplied with alpha (the user interface), over the bound
    // target. HDR: white becomes `paperWhiteNits`. `opaque`: its alpha means nothing, it covers everything.
    void Composite(ID3D12GraphicsCommandList* cmd, D3D12_GPU_DESCRIPTOR_HANDLE picture, bool hdr, f32 paperWhiteNits, bool opaque) const;

private:
    struct PassConstants {
        DirectX::XMFLOAT4X4 matrix; // transposed for HLSL
        DirectX::XMFLOAT4 params0;
        DirectX::XMFLOAT4 params1;
        DirectX::XMFLOAT4 params2;
        DirectX::XMFLOAT4 params3;
    };

    PostProcess() = default;
    void Draw(ID3D12GraphicsCommandList* cmd, ID3D12PipelineState* pso, const PassConstants& constants,
              std::array<D3D12_GPU_DESCRIPTOR_HANDLE, 4> inputs) const;

    dx12::ComPtr<ID3D12RootSignature> m_rootSignature;
    dx12::ComPtr<ID3D12PipelineState> m_sky;
    dx12::ComPtr<ID3D12PipelineState> m_ssao;
    dx12::ComPtr<ID3D12PipelineState> m_ssaoBlur;
    dx12::ComPtr<ID3D12PipelineState> m_taa;
    dx12::ComPtr<ID3D12PipelineState> m_bloomDown;
    dx12::ComPtr<ID3D12PipelineState> m_bloomUp;
    dx12::ComPtr<ID3D12PipelineState> m_velocity;
    dx12::ComPtr<ID3D12PipelineState> m_tonemap;
    dx12::ComPtr<ID3D12PipelineState> m_tonemapRaw;
    dx12::ComPtr<ID3D12PipelineState> m_tonemapHdr;
    dx12::ComPtr<ID3D12PipelineState> m_composite;
    dx12::ComPtr<ID3D12PipelineState> m_compositeHdr;
    D3D12_GPU_VIRTUAL_ADDRESS m_frameData = 0;
};

} // namespace nova
