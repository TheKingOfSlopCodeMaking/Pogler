#include "Renderer/Renderer.h"

#include <algorithm>
#include <array>
#include <fstream>
#include <optional>
#include <cmath>
#include <format>
#include <utility>

#include "Core/FrameProfiler.h"
#include "Core/Log.h"
#include "Core/Time.h"
#include "Renderer/DX12/CommandQueue.h"
#include "Renderer/DX12/D3D12Common.h"
#include "Renderer/DX12/DescriptorHeap.h"
#include "Renderer/DX12/Device.h"
#include "Renderer/ChunkRenderer.h"
#include "Renderer/Dlss.h"
#include "Renderer/FramePresenter.h"
#include "Renderer/GpuTimer.h"

#include "Renderer/ImagePass.h"
#include "Renderer/LightVolume.h"
#include "Renderer/OverlayPass.h"
#include "Renderer/PostProcess.h"
#include "Renderer/RayTracingScene.h"
#include "Renderer/WaterRenderer.h"
#include "Renderer/DX12/SwapChain.h"
#include "Renderer/DX12/UploadRing.h"

static_assert(std::tuple_size_v<decltype(nova::RenderStats::gpuPassMs)> == nova::GpuTimer::kPassCount);

using namespace DirectX;

namespace nova {

namespace {
constexpr DXGI_FORMAT kDepthFormat = DXGI_FORMAT_D32_FLOAT;
constexpr u32 kSwapChainBuffers = 3;
// Must hold kFramesInFlight frames of uploads (8 MiB budget each) plus the one-time
// 2.25 MiB quad index buffer and per-frame constants.
constexpr u64 kUploadRingBytes = 64ull * 1024 * 1024;

// Sun shadow map: one 4096^2 map following the camera, 40 m across (about 1 cm per texel, finer
// than a 2.5 cm voxel), 80 m deep. Covers the whole streamed view (12.8 m radius plus fog).
constexpr u32 kShadowMapSize = 4096;
constexpr f32 kShadowHalfExtent = 20.0f;
constexpr f32 kShadowDepthRange = 80.0f;
constexpr DXGI_FORMAT kShadowResourceFormat = DXGI_FORMAT_R32_TYPELESS;
constexpr DXGI_FORMAT kShadowDepthFormat = DXGI_FORMAT_D32_FLOAT;
constexpr DXGI_FORMAT kShadowSrvFormat = DXGI_FORMAT_R32_FLOAT;
// The scene is rendered in linear HDR and tone-mapped into the sRGB back buffer.
constexpr DXGI_FORMAT kHdrFormat = DXGI_FORMAT_R16G16B16A16_FLOAT;
constexpr DXGI_FORMAT kDepthResourceFormat = DXGI_FORMAT_R32_TYPELESS; // DSV D32_FLOAT + SRV R32_FLOAT
constexpr DXGI_FORMAT kDepthSrvFormat = DXGI_FORMAT_R32_FLOAT;
constexpr DXGI_FORMAT kAoFormat = DXGI_FORMAT_R8_UNORM;
constexpr DXGI_FORMAT kBloomFormat = DXGI_FORMAT_R11G11B10_FLOAT;
constexpr u32 kBloomLevels = 5; // 1/2 .. 1/32 resolution
constexpr DXGI_FORMAT kVelocityFormat = DXGI_FORMAT_R16G16_FLOAT;
// DLSS reads with compute shaders.
constexpr D3D12_RESOURCE_STATES kReadAnywhere = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
constexpr D3D12_RESOURCE_STATES kDepthRead = D3D12_RESOURCE_STATE_DEPTH_READ | kReadAnywhere;

// The Halton sequence: numbers in (0, 1) that fill the gaps between the earlier ones.
f32 Halton(u32 index, u32 base) {
    f32 result = 0.0f, fraction = 1.0f;
    for (; index > 0; index /= base) {
        fraction /= static_cast<f32>(base);
        result += fraction * static_cast<f32>(index % base);
    }
    return result;
}

void SetViewport(ID3D12GraphicsCommandList* cmd, u32 width, u32 height) {
    const D3D12_VIEWPORT viewport{0.0f, 0.0f, static_cast<f32>(width), static_cast<f32>(height), 0.0f, 1.0f};
    const D3D12_RECT scissor{0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};
    cmd->RSSetViewports(1, &viewport);
    cmd->RSSetScissorRects(1, &scissor);
}

// Camera-relative position -> shadow clip space. The light box is centred on the camera and
// snapped to whole texels in light space, so shadow edges do not shimmer when the camera moves.
XMMATRIX ComputeShadowMatrix(const XMFLOAT3& sunDirection, const XMFLOAT3& cameraPosition) {
    const XMVECTOR light = XMVector3Normalize(XMLoadFloat3(&sunDirection));
    const XMVECTOR up = std::abs(XMVectorGetY(light)) > 0.99f ? XMVectorSet(0, 0, 1, 0) : XMVectorSet(0, 1, 0, 0);
    const XMMATRIX rotation = XMMatrixLookToLH(XMVectorZero(), light, up);
    const XMVECTOR cameraInLight = XMVector3TransformCoord(XMLoadFloat3(&cameraPosition), rotation);
    const f32 texel = 2.0f * kShadowHalfExtent / static_cast<f32>(kShadowMapSize);
    const f32 cx = XMVectorGetX(cameraInLight);
    const f32 cy = XMVectorGetY(cameraInLight);
    const f32 snappedX = std::floor(cx / texel) * texel;
    const f32 snappedY = std::floor(cy / texel) * texel;
    const XMMATRIX recentre = XMMatrixTranslation(cx - snappedX, cy - snappedY, kShadowDepthRange * 0.5f);
    const XMMATRIX ortho = XMMatrixOrthographicLH(2.0f * kShadowHalfExtent, 2.0f * kShadowHalfExtent, 0.0f, kShadowDepthRange);
    return rotation * recentre * ortho;
}
} // namespace

struct Renderer::Impl {
    struct FrameContext {
        dx12::ComPtr<ID3D12CommandAllocator> allocator;
        u64 fenceValue = 0; // value signalled after this frame's commands were submitted
    };

    // Declaration order is destruction order in reverse: the device is released last.
    std::unique_ptr<dx12::Device> device;
    std::unique_ptr<dx12::CommandQueue> graphicsQueue;
    std::unique_ptr<dx12::DescriptorHeap> rtvHeap;
    std::unique_ptr<dx12::DescriptorHeap> dsvHeap;
    std::unique_ptr<dx12::SwapChain> swapChain;
    std::unique_ptr<FramePresenter> presenter; // only while frames are generated: then it presents, not we
    std::unique_ptr<Dlss> dlss;
    dx12::ComPtr<ID3D12Resource> depthBuffer;
    u32 depthDsvSlot = 0;
    std::array<FrameContext, kFramesInFlight> frames{};
    dx12::ComPtr<ID3D12GraphicsCommandList> commandList;
    std::unique_ptr<dx12::UploadRing> uploadRing;
    std::unique_ptr<ChunkRenderer> chunkRenderer;
    std::unique_ptr<OverlayPass> overlayPass;
    std::unique_ptr<OverlayPass> uiOverlayPass; // the same into the user interface's target
    std::unique_ptr<ImagePass> imagePass;
    std::unique_ptr<WaterRenderer> waterRenderer;
    std::unique_ptr<RiverRenderer> riverRenderer;
    std::unique_ptr<LightVolume> lightVolume; // null if the GPU cannot do it
    std::unique_ptr<LightVolume> farLightVolume; // coarse, for what is further away; null together with it
    u32 nullLightTable = 0;                   // two null SRVs, bound when there is no light volume

    // Sun shadows.
    std::unique_ptr<dx12::DescriptorHeap> srvHeap; // shader-visible CBV/SRV/UAV heap
    dx12::ComPtr<ID3D12Resource> shadowMap;
    u32 shadowDsvSlot = 0;
    u32 shadowSrvSlot = 0;

    // Screen-sized render targets, kept in PIXEL_SHADER_RESOURCE between passes.
    struct ScreenTarget {
        dx12::ComPtr<ID3D12Resource> resource;
        u32 rtv = UINT32_MAX;
        u32 srv = UINT32_MAX;
        u32 width = 0;
        u32 height = 0;
        D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    };
    std::unique_ptr<PostProcess> postProcess;
    GpuTimer gpuTimer;
    // DXR (null when the device lacks ray tracing tier 1.1 / Shader Model 6.5).
    std::unique_ptr<RayTracingScene> rayTracing;
    dx12::ComPtr<ID3D12GraphicsCommandList4> commandList4;
    std::vector<D3D12_RAYTRACING_INSTANCE_DESC> rtInstances; // scratch, reused every frame
    // The world's top-level structure stays until a chunk changes or the camera is far away.
    D3D12_GPU_VIRTUAL_ADDRESS rtWorld = 0;
    std::array<f64, 3> rtAnchor{};
    std::pair<u64, u64> rtWorldRevision{};
    u32 rtWorldInstances = 0;
    u32 rtInstanceCount = 0;
    std::function<void(ID3D12GraphicsCommandList*)> uiCallback;
    ScreenTarget hdr;                 // scene color, linear HDR
    std::array<ScreenTarget, 2> taa;  // TAA history ping-pong
    ScreenTarget ssaoRaw;
    ScreenTarget ssaoBlur;
    std::array<ScreenTarget, kBloomLevels> bloom;
    ScreenTarget velocity;            // only for DLSS
    ScreenTarget upscaled;            // what DLSS makes of the scene
    // The picture in layers, for HDR (the user interface has its own brightness) and for frame generation (it
    // must not be smeared along with the scene). Otherwise everything goes straight into the back buffer.
    ScreenTarget ui;                  // sRGB-encoded, premultiplied with alpha
    ScreenTarget pictureNoUi;         // only for frame generation, like the following
    struct PresentSlot {
        ScreenTarget drawn;
        std::array<ScreenTarget, FramePresenter::kMaxGenerated> generated;
    };
    std::array<PresentSlot, FramePresenter::kSlots> presentSlots;
    u32 presentSlot = 0;
    bool generatedLast = false; // the generator knows the last frame

    HWND window = nullptr;
    DisplayOptions wanted;  // by the player
    DisplayOptions options; // in effect
    DisplaySupport support;
    bool reconfigure = false;   // before the next frame
    bool makeUpscaler = false, makeGenerator = false; // at the start of the next command list
    bool hdrFailed = false; // the screen says it can, but it could not be switched on
    Extent2D renderSize;   // the scene is drawn at
    Extent2D resolvedSize; // after TAA (the same) or DLSS (that of the window)
    f32 jitterX = 0.0f, jitterY = 0.0f; // of this frame, pixels to the right and down
    XMFLOAT4X4 clipToPrevClip{};        // without jitter
    bool cut = false;                   // nothing in common with the last frame
    // While frames are generated the back buffers belong to the presenter's thread; nobody else asks for them.
    [[nodiscard]] u32 BackBufferIndex() const { return presenter ? 0 : swapChain->CurrentBackBufferIndex(); }
    [[nodiscard]] bool Layered() const { return options.hdr || options.generatedFrames > 0; }

    u32 depthReadOnlyDsvSlot = 0;
    u32 depthSrvSlot = 0;
    u32 taaIndex = 0;
    bool historyValid = false;
    XMFLOAT4X4 prevViewProjection{};
    XMFLOAT3 prevCameraPosition{};

    enum class TargetUse : u8 { Draw, Compute }; // written as a render target or as an unordered access view
    Result<void> CreateTarget(ScreenTarget& target, DXGI_FORMAT format, u32 width, u32 height, const wchar_t* name,
                              TargetUse use = TargetUse::Draw);
    // Everything whose size or format depends on the window and the display options. The GPU must be idle.
    Result<void> CreateSizedResources();
    void ApplyDisplayOptions();
    void GiveUpGenerating(const Error& why); // no frames in between any more
    void StopUsingWindow(); // before the swap chain changes: nothing is on its way to it any more
    void Transition(ID3D12GraphicsCommandList* cmd, ScreenTarget& target, D3D12_RESOURCE_STATES state) const {
        if (target.state != state) {
            const auto barrier = CD3DX12_RESOURCE_BARRIER::Transition(target.resource.Get(), target.state, state);
            cmd->ResourceBarrier(1, &barrier);
            target.state = state;
        }
    }

    GpuInfo gpuInfo;
    RenderStats stats;
    u64 frameCounter = 0;
    bool vsync = true;
    std::optional<std::filesystem::path> screenshotPath;

    void WriteScreenshot(ID3D12Resource* readback, const D3D12_PLACED_SUBRESOURCE_FOOTPRINT& footprint, u32 width,
                         u32 height, const std::filesystem::path& path) const;
    // Draws the frame's layers over each other, and the frames in between (returns how many).
    u32 FinishLayers(ID3D12GraphicsCommandList* cmd, const FrameView& view);

    Result<void> CreateDepthBuffer(u32 width, u32 height);
    Result<void> CreateShadowMap();

    f64 DrawScene(ID3D12GraphicsCommandList* cmd, const FrameView& view, u64 releaseFence, u64 completed);
    void DrawImages(ID3D12GraphicsCommandList* cmd, const FrameView& view, u64 releaseFence, u64 completed);

    [[noreturn]] void HandleDeviceLost(HRESULT hr, const char* operation) const;
};

Result<void> Renderer::Impl::CreateDepthBuffer(u32 width, u32 height) {
    depthBuffer.Reset();

    D3D12_CLEAR_VALUE clearValue{};
    clearValue.Format = kDepthFormat;
    clearValue.DepthStencil.Depth = 0.0f; // reversed-Z: far = 0

    const CD3DX12_HEAP_PROPERTIES heapProps(D3D12_HEAP_TYPE_DEFAULT);
    const CD3DX12_RESOURCE_DESC desc = CD3DX12_RESOURCE_DESC::Tex2D(kDepthResourceFormat, width, height, 1, 1, 1, 0,
                                                                    D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL);
    NOVA_HR_TRY(device->Get()->CreateCommittedResource(&heapProps, D3D12_HEAP_FLAG_NONE, &desc,
                                                       D3D12_RESOURCE_STATE_DEPTH_WRITE, &clearValue,
                                                       IID_PPV_ARGS(&depthBuffer)));
    dx12::SetDebugName(depthBuffer.Get(), L"NOVA Depth Buffer");

    D3D12_DEPTH_STENCIL_VIEW_DESC dsvDesc{};
    dsvDesc.Format = kDepthFormat;
    dsvDesc.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
    device->Get()->CreateDepthStencilView(depthBuffer.Get(), &dsvDesc, dsvHeap->Cpu(depthDsvSlot));
    dsvDesc.Flags = D3D12_DSV_FLAG_READ_ONLY_DEPTH; // bound while the depth is also sampled
    device->Get()->CreateDepthStencilView(depthBuffer.Get(), &dsvDesc, dsvHeap->Cpu(depthReadOnlyDsvSlot));

    D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc{};
    srvDesc.Format = kDepthSrvFormat;
    srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    srvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srvDesc.Texture2D.MipLevels = 1;
    device->Get()->CreateShaderResourceView(depthBuffer.Get(), &srvDesc, srvHeap->Cpu(depthSrvSlot));
    return {};
}

Result<void> Renderer::Impl::CreateShadowMap() {
    D3D12_CLEAR_VALUE clearValue{};
    clearValue.Format = kShadowDepthFormat;
    clearValue.DepthStencil.Depth = 1.0f; // standard depth: far = 1
    const CD3DX12_HEAP_PROPERTIES heapProps(D3D12_HEAP_TYPE_DEFAULT);
    const CD3DX12_RESOURCE_DESC desc = CD3DX12_RESOURCE_DESC::Tex2D(kShadowResourceFormat, kShadowMapSize, kShadowMapSize,
                                                                    1, 1, 1, 0, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL);
    NOVA_HR_TRY(device->Get()->CreateCommittedResource(&heapProps, D3D12_HEAP_FLAG_NONE, &desc,
                                                       D3D12_RESOURCE_STATE_DEPTH_WRITE, &clearValue,
                                                       IID_PPV_ARGS(&shadowMap)));
    dx12::SetDebugName(shadowMap.Get(), L"NOVA Sun Shadow Map");

    D3D12_DEPTH_STENCIL_VIEW_DESC dsvDesc{};
    dsvDesc.Format = kShadowDepthFormat;
    dsvDesc.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
    device->Get()->CreateDepthStencilView(shadowMap.Get(), &dsvDesc, dsvHeap->Cpu(shadowDsvSlot));

    D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc{};
    srvDesc.Format = kShadowSrvFormat;
    srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    srvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srvDesc.Texture2D.MipLevels = 1;
    device->Get()->CreateShaderResourceView(shadowMap.Get(), &srvDesc, srvHeap->Cpu(shadowSrvSlot));
    return {};
}

Result<void> Renderer::Impl::CreateTarget(ScreenTarget& target, DXGI_FORMAT format, u32 width, u32 height,
                                          const wchar_t* name, TargetUse use) {
    if (target.rtv == UINT32_MAX) {
        const auto rtvSlot = rtvHeap->Allocate();
        const auto srvSlot = srvHeap->Allocate();
        if (!rtvSlot || !srvSlot) {
            return MakeError("descriptor heap exhausted (render targets)");
        }
        target.rtv = *rtvSlot;
        target.srv = *srvSlot;
    }
    target.resource.Reset();
    target.width = std::max(width, 1u);
    target.height = std::max(height, 1u);
    target.state = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    const CD3DX12_HEAP_PROPERTIES heapProps(D3D12_HEAP_TYPE_DEFAULT);
    const CD3DX12_RESOURCE_DESC desc = CD3DX12_RESOURCE_DESC::Tex2D(format, target.width, target.height, 1, 1, 1, 0,
                                                                    use == TargetUse::Draw ? D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET
                                                                                           : D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    NOVA_HR_TRY(device->Get()->CreateCommittedResource(&heapProps, D3D12_HEAP_FLAG_NONE, &desc, target.state, nullptr,
                                                       IID_PPV_ARGS(&target.resource)));
    dx12::SetDebugName(target.resource.Get(), name);
    if (use == TargetUse::Draw) {
        device->Get()->CreateRenderTargetView(target.resource.Get(), nullptr, rtvHeap->Cpu(target.rtv));
    }
    device->Get()->CreateShaderResourceView(target.resource.Get(), nullptr, srvHeap->Cpu(target.srv));
    return {};
}

Result<void> Renderer::Impl::CreateSizedResources() {
    const Extent2D output{swapChain->Width(), swapChain->Height()};
    const bool upscaling = options.dlss != DlssMode::Off;
    const auto scaled = [&](u32 size) { return std::max(static_cast<u32>(std::lround(static_cast<f32>(size) * options.renderScale)), 1u); };
    renderSize = upscaling ? dlss->RenderSize(options.dlss, output) : Extent2D{scaled(output.width), scaled(output.height)};
    resolvedSize = upscaling ? output : renderSize;
    if (auto depth = CreateDepthBuffer(renderSize.width, renderSize.height); !depth) {
        return depth;
    }

    const bool generating = options.generatedFrames > 0;
    const DXGI_FORMAT pictureFormat = swapChain->BufferFormat();
    struct Spec {
        ScreenTarget* target;
        DXGI_FORMAT format;
        Extent2D size;
        u32 divisor;
        const wchar_t* name;
        bool needed = true;
        TargetUse use = TargetUse::Draw;
    };
    std::vector<Spec> specs{
        {&hdr, kHdrFormat, renderSize, 1, L"NOVA HDR Scene Color"},
        {&taa[0], kHdrFormat, renderSize, 1, L"NOVA TAA History 0", !upscaling},
        {&taa[1], kHdrFormat, renderSize, 1, L"NOVA TAA History 1", !upscaling},
        {&ssaoRaw, kAoFormat, renderSize, 2, L"NOVA SSAO Raw 1/2"},
        {&ssaoBlur, kAoFormat, renderSize, 1, L"NOVA SSAO"},
        {&bloom[0], kBloomFormat, resolvedSize, 2, L"NOVA Bloom 1/2"},
        {&bloom[1], kBloomFormat, resolvedSize, 4, L"NOVA Bloom 1/4"},
        {&bloom[2], kBloomFormat, resolvedSize, 8, L"NOVA Bloom 1/8"},
        {&bloom[3], kBloomFormat, resolvedSize, 16, L"NOVA Bloom 1/16"},
        {&bloom[4], kBloomFormat, resolvedSize, 32, L"NOVA Bloom 1/32"},
        {&velocity, kVelocityFormat, renderSize, 1, L"NOVA Velocity", upscaling || generating},
        {&upscaled, kHdrFormat, output, 1, L"NOVA DLSS Output", upscaling, TargetUse::Compute},
        {&ui, dx12::SwapChain::kUiFormat, output, 1, L"NOVA User Interface", Layered()},
        {&pictureNoUi, pictureFormat, output, 1, L"NOVA Picture without UI", generating},
    };
    static_assert(kBloomLevels == 5);
    for (PresentSlot& slot : presentSlots) {
        specs.push_back({&slot.drawn, pictureFormat, output, 1, L"NOVA Drawn Frame", generating});
        for (u32 i = 0; i < slot.generated.size(); ++i) {
            specs.push_back({&slot.generated[i], pictureFormat, output, 1, L"NOVA Generated Frame", i < options.generatedFrames, TargetUse::Compute});
        }
    }
    for (const Spec& spec : specs) {
        if (!spec.needed) {
            spec.target->resource.Reset();
            continue;
        }
        // Rounded up, so that every full-resolution pixel is covered at odd sizes too.
        const u32 w = (spec.size.width + spec.divisor - 1) / spec.divisor;
        const u32 h = (spec.size.height + spec.divisor - 1) / spec.divisor;
        if (auto created = CreateTarget(*spec.target, spec.format, w, h, spec.name, spec.use); !created) {
            return created;
        }
    }
    historyValid = false;
    generatedLast = false;
    makeUpscaler = upscaling;
    makeGenerator = generating;
    return {};
}

void Renderer::Impl::StopUsingWindow() {
    if (presenter) {
        presenter->Drain();
    }
    graphicsQueue->Flush();
}

void Renderer::Impl::GiveUpGenerating(const Error& why) {
    NOVA_LOG_WARN("{}; switched off", why.message);
    support.maxGeneratedFrames = 0;
    support.frameGenerationNote = "It stopped working, see nova.log. The next start tries again.";
    reconfigure = true;
}

void Renderer::Impl::ApplyDisplayOptions() {
    reconfigure = false;
    DisplayOptions next = wanted;
    next.dlss = support.dlss ? next.dlss : DlssMode::Off;
    next.generatedFrames = std::min(next.generatedFrames, support.maxGeneratedFrames);
    next.hdr = next.hdr && support.hdr;
    next.renderScale = next.dlss != DlssMode::Off ? 1.0f : std::clamp(next.renderScale, 0.25f, 1.0f);
    DisplayOptions sameLook = next;
    sameLook.paperWhiteNits = options.paperWhiteNits;
    const bool sameTargets = sameLook == options;
    options = next;
    if (sameTargets) {
        return;
    }

    StopUsingWindow();
    if (auto switched = swapChain->SetHdr(options.hdr); !switched) {
        NOVA_LOG_WARN("No HDR: {}", switched.error().message);
        hdrFailed = true;
        support.hdr = options.hdr = false;
        support.hdrNote = "HDR could not be switched on, see nova.log.";
    }
    if (options.dlss == DlssMode::Off) {
        dlss->ReleaseUpscaler();
    }
    if (options.generatedFrames == 0) {
        dlss->ReleaseGenerator();
        presenter.reset();
    } else if (!presenter) {
        auto created = FramePresenter::Create(device->Get(), *graphicsQueue, *swapChain);
        if (created) {
            presenter = std::move(*created);
        } else {
            GiveUpGenerating(created.error());
            options.generatedFrames = 0;
        }
    }
    if (auto made = CreateSizedResources(); !made) {
        Fatal(std::format("Creating the render targets failed: {}", made.error().message));
    }
    NOVA_LOG_INFO("Picture: {}x{} drawn at {}x{}, DLSS {}, {} generated frame(s), {}", swapChain->Width(), swapChain->Height(), renderSize.width,
                  renderSize.height, ToString(options.dlss), options.generatedFrames, options.hdr ? "HDR" : "SDR");
}

void Renderer::Impl::HandleDeviceLost(HRESULT hr, const char* operation) const {
    device->LogDeviceRemovedReason();
    Fatal(std::format("{} failed: {}. Device recovery is not implemented yet.", operation,
                      dx12::HResultToString(hr)));
}

void Renderer::Impl::WriteScreenshot(ID3D12Resource* readback, const D3D12_PLACED_SUBRESOURCE_FOOTPRINT& footprint,
                                     u32 width, u32 height, const std::filesystem::path& path) const {
    void* mapped = nullptr;
    // The buffer ends right after the last row: that row is not padded to the row pitch.
    const D3D12_RANGE readRange{0, static_cast<SIZE_T>(readback->GetDesc().Width)};
    if (FAILED(readback->Map(0, &readRange, &mapped))) {
        NOVA_LOG_ERROR("Screenshot: mapping the readback buffer failed");
        return;
    }
    const auto* pixels = static_cast<const u8*>(mapped);

    // BMP rows are bottom-up, BGR, padded to 4 bytes. The back buffer is RGBA8 holding
    // sRGB-encoded values, which is exactly what image viewers expect. HDR10 is turned back into that: white
    // paper becomes white, and what is brighter is cut off.
    const bool hdr10 = footprint.Footprint.Format == DXGI_FORMAT_R10G10B10A2_UNORM;
    std::vector<f32> nits; // of the 1024 PQ codes
    for (u32 code = 0; hdr10 && code < 1024; ++code) {
        const f64 e = std::pow(code / 1023.0, 1.0 / 78.84375);
        nits.push_back(static_cast<f32>(10'000.0 * std::pow(std::max(e - 0.8359375, 0.0) / (18.8515625 - 18.6875 * e), 1.0 / 0.1593017578)));
    }
    const auto toSrgb = [&](const u8* texel, u8* bgr) {
        const u32 packed = static_cast<u32>(texel[0]) | (static_cast<u32>(texel[1]) << 8) | (static_cast<u32>(texel[2]) << 16) | (static_cast<u32>(texel[3]) << 24);
        const f32 r = nits[packed & 1023], g = nits[(packed >> 10) & 1023], b = nits[(packed >> 20) & 1023];
        const f32 linear[3] = {-0.018151f * r - 0.100579f * g + 1.118730f * b, -0.124550f * r + 1.132900f * g - 0.008349f * b,
                               1.660491f * r - 0.587641f * g - 0.072850f * b}; // blue, green, red of Rec. 709
        for (int i = 0; i < 3; ++i) {
            const f32 v = std::clamp(linear[i] / options.paperWhiteNits, 0.0f, 1.0f);
            bgr[i] = static_cast<u8>(std::lround(255.0f * (v <= 0.0031308f ? v * 12.92f : 1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f)));
        }
    };
    const u32 rowBytes = (width * 3 + 3) & ~3u;
    const u32 imageBytes = rowBytes * height;
    u8 header[54] = {'B', 'M'};
    auto put32 = [&](size_t offset, u32 v) {
        for (int i = 0; i < 4; ++i) header[offset + i] = static_cast<u8>(v >> (8 * i));
    };
    put32(2, 54 + imageBytes);
    put32(10, 54);
    put32(14, 40);
    put32(18, width);
    put32(22, height);
    header[26] = 1;  // planes
    header[28] = 24; // bits per pixel
    put32(34, imageBytes);

    std::vector<u8> row(rowBytes, 0);
    std::ofstream file(path, std::ios::binary);
    file.write(reinterpret_cast<const char*>(header), sizeof(header));
    for (u32 y = 0; y < height; ++y) {
        const u8* src = pixels + static_cast<size_t>(height - 1 - y) * footprint.Footprint.RowPitch;
        for (u32 x = 0; x < width; ++x) {
            if (hdr10) {
                toSrgb(src + static_cast<size_t>(x) * 4, row.data() + static_cast<size_t>(x) * 3);
                continue;
            }
            row[x * 3 + 0] = src[x * 4 + 2];
            row[x * 3 + 1] = src[x * 4 + 1];
            row[x * 3 + 2] = src[x * 4 + 0];
        }
        file.write(reinterpret_cast<const char*>(row.data()), rowBytes);
    }
    const D3D12_RANGE noWrite{0, 0};
    readback->Unmap(0, &noWrite);
    if (file) {
        NOVA_LOG_INFO("Screenshot saved: {} ({}x{})", path.string(), width, height);
    } else {
        NOVA_LOG_ERROR("Screenshot: writing {} failed", path.string());
    }
}

Renderer::Renderer(std::unique_ptr<Impl> impl) : m_impl(std::move(impl)) {}

Renderer::~Renderer() {
    if (m_impl && m_impl->graphicsQueue) {
        m_impl->presenter.reset(); // shows what is on its way
        m_impl->graphicsQueue->Flush();
    }
}

Result<std::unique_ptr<Renderer>> Renderer::Create(const RendererDesc& desc) {
    if (!desc.nativeWindowHandle) {
        return MakeError("Renderer needs a native window handle");
    }

    auto impl = std::make_unique<Impl>();
    impl->vsync = desc.vsync;
    impl->window = static_cast<HWND>(desc.nativeWindowHandle);

    auto device = dx12::Device::Create({.enableDebugLayer = desc.enableDebugLayer,
                                        .enableGpuValidation = desc.enableGpuValidation,
                                        .useWarpAdapter = desc.useWarpAdapter});
    if (!device) {
        return std::unexpected(device.error());
    }
    impl->device = std::move(*device);
    ID3D12Device* d3d = impl->device->Get();

    auto queue = dx12::CommandQueue::Create(d3d, D3D12_COMMAND_LIST_TYPE_DIRECT, L"NOVA Graphics Queue");
    if (!queue) {
        return std::unexpected(queue.error());
    }
    impl->graphicsQueue = std::move(*queue);

    auto rtvHeap = dx12::DescriptorHeap::Create(d3d, D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 48, false, L"NOVA RTV Heap");
    if (!rtvHeap) {
        return std::unexpected(rtvHeap.error());
    }
    impl->rtvHeap = std::move(*rtvHeap);

    auto dsvHeap = dx12::DescriptorHeap::Create(d3d, D3D12_DESCRIPTOR_HEAP_TYPE_DSV, 4, false, L"NOVA DSV Heap");
    if (!dsvHeap) {
        return std::unexpected(dsvHeap.error());
    }
    impl->dsvHeap = std::move(*dsvHeap);

    auto swapChain = dx12::SwapChain::Create(*impl->device, *impl->graphicsQueue, *impl->rtvHeap,
                                             {.hwnd = static_cast<HWND>(desc.nativeWindowHandle),
                                              .width = desc.width,
                                              .height = desc.height,
                                              .bufferCount = kSwapChainBuffers,
                                              .maxFrameLatency = kFramesInFlight});
    if (!swapChain) {
        return std::unexpected(swapChain.error());
    }
    impl->swapChain = std::move(*swapChain);

    auto srvHeap = dx12::DescriptorHeap::Create(d3d, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 256, true, L"NOVA SRV Heap");
    if (!srvHeap) {
        return std::unexpected(srvHeap.error());
    }
    impl->srvHeap = std::move(*srvHeap);

    const auto dsvSlot = impl->dsvHeap->Allocate();
    const auto readOnlyDsvSlot = impl->dsvHeap->Allocate();
    const auto depthSrvSlot = impl->srvHeap->Allocate();
    if (!dsvSlot || !readOnlyDsvSlot || !depthSrvSlot) {
        return MakeError("descriptor heap exhausted (depth buffer)");
    }
    impl->depthDsvSlot = *dsvSlot;
    impl->depthReadOnlyDsvSlot = *readOnlyDsvSlot;
    impl->depthSrvSlot = *depthSrvSlot;
    const auto shadowDsv = impl->dsvHeap->Allocate();
    const auto shadowSrv = impl->srvHeap->Allocate();
    if (!shadowDsv || !shadowSrv) {
        return MakeError("descriptor heap exhausted (shadow map)");
    }
    impl->shadowDsvSlot = *shadowDsv;
    impl->shadowSrvSlot = *shadowSrv;
    if (auto shadow = impl->CreateShadowMap(); !shadow) {
        return std::unexpected(shadow.error());
    }
    impl->dlss = Dlss::Create(d3d, desc.libraryDirectory);
    if (auto targets = impl->CreateSizedResources(); !targets) {
        return std::unexpected(targets.error());
    }

    for (u32 i = 0; i < kFramesInFlight; ++i) {
        NOVA_HR_TRY(d3d->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                IID_PPV_ARGS(&impl->frames[i].allocator)));
        dx12::SetDebugName(impl->frames[i].allocator.Get(), L"NOVA Frame Allocator");
    }
    NOVA_HR_TRY(d3d->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, impl->frames[0].allocator.Get(), nullptr,
                                       IID_PPV_ARGS(&impl->commandList)));
    dx12::SetDebugName(impl->commandList.Get(), L"NOVA Frame CommandList");
    NOVA_HR_TRY(impl->commandList->Close()); // RenderFrame resets it before recording

    auto ring = dx12::UploadRing::Create(d3d, kUploadRingBytes, L"NOVA Upload Ring");
    if (!ring) {
        return std::unexpected(ring.error());
    }
    impl->uploadRing = std::move(*ring);

    // Ray tracing needs DXR tier 1.1 (inline RayQuery) and Shader Model 6.5.
    const dx12::DeviceFeatures& rtFeatures = impl->device->Features();
    const bool rayTracingAvailable = desc.enableRayTracing && rtFeatures.raytracingTier >= D3D12_RAYTRACING_TIER_1_1 &&
                                     rtFeatures.highestShaderModel >= D3D_SHADER_MODEL_6_5;
    auto chunkRenderer =
        ChunkRenderer::Create(d3d, desc.shaderDirectory, kHdrFormat, kDepthFormat, kShadowDepthFormat, kVelocityFormat,
                              rayTracingAvailable);
    if (!chunkRenderer) {
        return std::unexpected(chunkRenderer.error());
    }
    impl->chunkRenderer = std::move(*chunkRenderer);
    if (rayTracingAvailable) {
        auto scene = RayTracingScene::Create(d3d);
        if (!scene) {
            return std::unexpected(scene.error());
        }
        impl->rayTracing = std::move(*scene);
        if (auto set = impl->chunkRenderer->SetRayTracing(*impl->rayTracing, *impl->srvHeap); !set) {
            return std::unexpected(set.error());
        }
        NOVA_HR_TRY(impl->commandList->QueryInterface(IID_PPV_ARGS(&impl->commandList4)));
    } else {
        NOVA_LOG_INFO("Ray tracing: not available ({}); sun shadows use the shadow map",
                      desc.enableRayTracing ? "needs DXR tier 1.1 and Shader Model 6.5" : "disabled by --no-rt");
    }

    auto light = LightVolume::Create(d3d, *impl->srvHeap, desc.shaderDirectory, LightVolume::kFine);
    auto farLight = LightVolume::Create(d3d, *impl->srvHeap, desc.shaderDirectory, LightVolume::kCoarse);
    if (!light || !farLight) {
        return std::unexpected(!light ? light.error() : farLight.error());
    }
    impl->lightVolume = std::move(*light);
    impl->farLightVolume = std::move(*farLight);
    for (u32 i = 0; i < 2; ++i) {
        const auto slot = impl->srvHeap->Allocate();
        if (!slot || (i > 0 && *slot != impl->nullLightTable + 1)) {
            return MakeError("descriptor heap exhausted (light volume)");
        }
        impl->nullLightTable = i == 0 ? *slot : impl->nullLightTable;
        D3D12_SHADER_RESOURCE_VIEW_DESC nullSrv{};
        nullSrv.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        nullSrv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
        nullSrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        nullSrv.Texture3D.MipLevels = 1;
        d3d->CreateShaderResourceView(nullptr, &nullSrv, impl->srvHeap->Cpu(*slot));
    }

    auto overlay = OverlayPass::Create(d3d, desc.shaderDirectory, dx12::SwapChain::kRenderTargetFormat);
    auto uiOverlay = OverlayPass::Create(d3d, desc.shaderDirectory, dx12::SwapChain::kUiFormat);
    if (!overlay || !uiOverlay) {
        return std::unexpected(!overlay ? overlay.error() : uiOverlay.error());
    }
    impl->overlayPass = std::move(*overlay);
    impl->uiOverlayPass = std::move(*uiOverlay);

    auto images = ImagePass::Create(d3d, desc.shaderDirectory, dx12::SwapChain::kUiFormat);
    if (!images) {
        return std::unexpected(images.error());
    }
    impl->imagePass = std::move(*images);

    auto water = WaterRenderer::Create(d3d, desc.shaderDirectory, kHdrFormat, kDepthFormat);
    if (!water) {
        return std::unexpected(water.error());
    }
    impl->waterRenderer = std::move(*water);
    auto river = RiverRenderer::Create(d3d, desc.shaderDirectory, kHdrFormat, kDepthFormat);
    if (!river) {
        return std::unexpected(river.error());
    }
    impl->riverRenderer = std::move(*river);

    auto post = PostProcess::Create(d3d, desc.shaderDirectory,
                                    {.hdr = kHdrFormat,
                                     .backBuffer = dx12::SwapChain::kRenderTargetFormat,
                                     .backBufferRaw = dx12::SwapChain::kBufferFormat,
                                     .backBufferHdr = dx12::SwapChain::kHdrFormat,
                                     .velocity = kVelocityFormat,
                                     .ao = kAoFormat,
                                     .bloom = kBloomFormat,
                                     .depth = kDepthFormat});
    if (!post) {
        return std::unexpected(post.error());
    }
    impl->postProcess = std::move(*post);
    impl->gpuTimer.Initialize(d3d, impl->graphicsQueue->Get(), kFramesInFlight);

    const dx12::AdapterInfo& adapter = impl->device->Adapter();
    const dx12::DeviceFeatures& features = impl->device->Features();
    const int sm = static_cast<int>(features.highestShaderModel);
    impl->gpuInfo = GpuInfo{
        .adapterName = adapter.name,
        .dedicatedVideoMemoryBytes = adapter.dedicatedVideoMemory,
        .featureLevel = std::string(dx12::FeatureLevelToString(features.featureLevel)),
        .shaderModel = std::format("{}.{}", (sm >> 4) & 0xF, sm & 0xF),
        .raytracingSupported = features.raytracingTier != D3D12_RAYTRACING_TIER_NOT_SUPPORTED,
        .meshShadersSupported = features.meshShaderTier != D3D12_MESH_SHADER_TIER_NOT_SUPPORTED,
        .tearingSupported = features.tearingSupported,
        .debugLayerActive = impl->device->DebugLayerEnabled(),
        .software = adapter.isSoftware,
    };

    const Dlss::Support& dlss = impl->dlss->GetSupport();
    impl->support.dlss = dlss.upscaling;
    impl->support.dlssNote = dlss.upscalingNote;
    impl->support.maxGeneratedFrames = std::min(dlss.maxGeneratedFrames, FramePresenter::kMaxGenerated);
    impl->support.frameGenerationNote = dlss.generationNote;

    auto renderer = std::unique_ptr<Renderer>(new Renderer(std::move(impl)));
    renderer->RefreshDisplaySupport();
    return renderer;
}

void Renderer::SetDisplayOptions(const DisplayOptions& options) {
    Impl& s = *m_impl;
    if (options == s.wanted) {
        return;
    }
    s.wanted = options;
    s.reconfigure = true;
}

const DisplaySupport& Renderer::Support() const { return m_impl->support; }

void Renderer::RefreshDisplaySupport() {
    Impl& s = *m_impl;
    const dx12::HdrScreen screen = dx12::QueryHdrScreen(s.window);
    s.support.hdr = screen.active && !s.hdrFailed;
    s.support.peakNits = screen.peakNits >= 200.0f && screen.peakNits <= 10'000.0f ? screen.peakNits : 1'000.0f; // some screens say nothing useful
    if (!s.hdrFailed) {
        s.support.hdrNote = "Switch HDR on in the display settings of Windows first (Win+Alt+B).";
    }
    s.reconfigure = s.reconfigure || (s.wanted.hdr && s.options.hdr != s.support.hdr);
}

void Renderer::Resize(u32 width, u32 height) {
    Impl& s = *m_impl;
    if (width == 0 || height == 0 || (width == s.swapChain->Width() && height == s.swapChain->Height())) {
        return;
    }
    // Back buffers and the depth buffer may still be referenced by queued frames.
    s.StopUsingWindow();
    if (auto resized = s.swapChain->Resize(width, height); !resized) {
        Fatal(std::format("Swap chain resize failed: {}", resized.error().message));
    }
    if (auto targets = s.CreateSizedResources(); !targets) {
        Fatal(std::format("Render target resize failed: {}", targets.error().message));
    }
}

// Everything of a frame that shows the world, up to the crosshair. Leaves the back buffer as a render target, or
// with layers: the scene in the back buffer or in `pictureNoUi`, and `ui` ready for the user interface.
// Returns the milliseconds spent on the ray tracing scene.
f64 Renderer::Impl::DrawScene(ID3D12GraphicsCommandList* cmd, const FrameView& view, u64 releaseFence, u64 completed) {
    Impl& s = *this;
    const Stopwatch sceneClock;

    // Camera jitter for TAA and DLSS: a different sub-pixel offset every frame, more of them the smaller the scene
    // is compared to the picture.
    const u32 width = s.renderSize.width;
    const u32 height = s.renderSize.height;
    const f32 enlarged = static_cast<f32>(s.resolvedSize.width) / static_cast<f32>(width);
    const u32 phases = static_cast<u32>(std::ceil(8.0f * enlarged * enlarged));
    const u32 phase = static_cast<u32>(s.frameCounter % phases) + 1;
    s.jitterX = Halton(phase, 2) - 0.5f;
    s.jitterY = 0.5f - Halton(phase, 3);
    const XMMATRIX viewProjection = XMLoadFloat4x4(&view.viewProjectionCameraRelative);
    XMFLOAT4X4 jitteredViewProjection;
    XMStoreFloat4x4(&jitteredViewProjection, viewProjection * XMMatrixTranslation(s.jitterX * 2.0f / static_cast<f32>(width),
                                                                                  -s.jitterY * 2.0f / static_cast<f32>(height), 0.0f));

    // Ray tracing: build new BLAS, then the TLAS of the world (if it changed) and of what moves.
    D3D12_GPU_VIRTUAL_ADDRESS tlas = 0;
    D3D12_GPU_VIRTUAL_ADDRESS movingTlas = 0;
    if (s.rayTracing) {
        s.rayTracing->RecordBuilds(s.commandList4.Get(), *s.uploadRing, releaseFence);
        const std::array<f64, 3> camera{view.cameraPosition.x, view.cameraPosition.y, view.cameraPosition.z};
        f64 away = 0.0;
        for (size_t i = 0; i < 3; ++i) {
            away = std::max(away, std::abs(camera[i] - s.rtAnchor[i]));
        }
        if (away > 200.0) { // rarely: every instance is placed anew then
            s.rtAnchor = camera;
            s.rtWorld = 0;
        }
    }
    const bool tablesReady = s.chunkRenderer->SyncTables(cmd, *s.uploadRing, s.rtAnchor, releaseFence, completed);
    if (s.rayTracing && view.rayTracedShadows && tablesReady) {
        using Kind = RayTracingScene::TopLevelKind;
        const std::pair revision{s.chunkRenderer->WorldRevision(), s.rayTracing->WorldRevision()};
        if (s.rtWorld == 0 || revision != s.rtWorldRevision) {
            s.rtWorldRevision = revision;
            s.rtWorldInstances = s.chunkRenderer->StaticInstanceCount();
            s.rtWorld = s.rayTracing->RecordTopLevel(s.commandList4.Get(), Kind::World, s.chunkRenderer->StaticInstances(),
                                                     s.rtWorldInstances, releaseFence);
        }
        if (s.rtWorld != 0) {
            s.chunkRenderer->GatherMovingInstances(s.rtAnchor, s.rtInstances);
            s.rtInstanceCount = s.rtWorldInstances + static_cast<u32>(s.rtInstances.size());
            if (s.rtInstances.empty()) {
                s.rtInstances.push_back({}); // an inactive instance: nothing moves, but the shader needs a scene
            }
            const u64 bytes = s.rtInstances.size() * sizeof(s.rtInstances[0]);
            if (const auto moving = s.uploadRing->Allocate(bytes, D3D12_RAYTRACING_INSTANCE_DESCS_BYTE_ALIGNMENT)) {
                std::memcpy(moving->cpu, s.rtInstances.data(), bytes);
                movingTlas = s.rayTracing->RecordTopLevel(s.commandList4.Get(), Kind::Moving, moving->gpu,
                                                          static_cast<u32>(s.rtInstances.size()), releaseFence);
            }
        }
        tlas = movingTlas != 0 ? s.rtWorld : 0;
    }

    s.gpuTimer.Mark(cmd, GpuTimer::Uploads);
    const f64 sceneMs = sceneClock.Elapsed() * 1000.0;

    // Sun shadow map: every chunk mesh (world and debris) rendered depth-only from the sun.
    ID3D12DescriptorHeap* shaderHeaps[] = {s.srvHeap->Get()};
    cmd->SetDescriptorHeaps(1, shaderHeaps);
    ChunkDrawContext drawContext{.viewProjectionCameraRelative = jitteredViewProjection,
                                 .cameraPosition = view.cameraPosition,
                                 .sunDirection = view.sunDirection,
                                 .skyColor = view.skyColor,
                                 .zenithColor = view.zenithColor,
                                 .fogDensity = view.fogDensity,
                                 .timeSeconds = view.timeSeconds,
                                 .sunIntensity = view.sunIntensity,
                                 .sunColor = view.sunColor,
                                 .shadowMapSrv = s.srvHeap->Gpu(s.shadowSrvSlot),
                                 .shadowTexelSize = 1.0f / static_cast<f32>(kShadowMapSize),
                                 .ssaoSrv = s.srvHeap->Gpu(s.ssaoBlur.srv),
                                 .depthSrv = s.srvHeap->Gpu(s.depthSrvSlot),
                                 .width = width,
                                 .height = height,
                                 .rayTracingScene = tlas,
                                 .rayTracingMovingScene = movingTlas,
                                 .cameraFromAnchor = {static_cast<f32>(view.cameraPosition.x - s.rtAnchor[0]),
                                                      static_cast<f32>(view.cameraPosition.y - s.rtAnchor[1]),
                                                      static_cast<f32>(view.cameraPosition.z - s.rtAnchor[2])},
                                 .lightTable = s.srvHeap->Gpu(s.nullLightTable),
                                 .farLightTable = s.srvHeap->Gpu(s.nullLightTable),
                                 .flashes = view.flashes,
                                 .frameIndex = static_cast<u32>(s.frameCounter)};
    XMStoreFloat4x4(&drawContext.shadowViewProjection, ComputeShadowMatrix(view.sunDirection, view.cameraPosition));
    {
        const D3D12_CPU_DESCRIPTOR_HANDLE shadowDsv = s.dsvHeap->Cpu(s.shadowDsvSlot);
        cmd->ClearDepthStencilView(shadowDsv, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);
        cmd->OMSetRenderTargets(0, nullptr, FALSE, &shadowDsv);
        SetViewport(cmd, kShadowMapSize, kShadowMapSize);
        if (tlas == 0) { // ray-traced shadows do not need the map
            ChunkDrawContext shadowContext = drawContext;
            shadowContext.viewProjectionCameraRelative = drawContext.shadowViewProjection;
            shadowContext.pass = ChunkPass::Shadow;
            s.chunkRenderer->Record(cmd, *s.uploadRing, shadowContext);
        }
        const auto toShaderResource = CD3DX12_RESOURCE_BARRIER::Transition(
            s.shadowMap.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        cmd->ResourceBarrier(1, &toShaderResource);
    }
    s.gpuTimer.Mark(cmd, GpuTimer::Shadow);

    if (s.lightVolume && view.indirectLight) {
        LightVolumeView lightView{.cameraPosition = view.cameraPosition,
                                  .center = view.lightCenter.value_or(view.cameraPosition),
                                  .sunIntensity = view.sunIntensity,
                                  .sunColor = view.sunColor,
                                  .horizon = view.skyColor,
                                  .zenith = view.zenithColor};
        XMStoreFloat3(&lightView.sunDirection, XMVector3Normalize(XMLoadFloat3(&view.sunDirection)));
        s.lightVolume->Record(cmd, *s.uploadRing, lightView, static_cast<u32>(s.frameCounter));
        drawContext.lightTable = s.lightVolume->LightTable();
        drawContext.indirectLight = true;
        drawContext.cameraTexel = s.lightVolume->CameraTexel();
        drawContext.lightWindowMin = s.lightVolume->WindowMin();
        s.farLightVolume->Record(cmd, *s.uploadRing, lightView, static_cast<u32>(s.frameCounter));
        drawContext.farLightTable = s.farLightVolume->LightTable();
        drawContext.farCameraTexel = s.farLightVolume->CameraTexel();
        drawContext.farLightWindowMin = s.farLightVolume->WindowMin();
    }
    s.gpuTimer.Mark(cmd, GpuTimer::Light);

    const u32 backBufferIndex = s.BackBufferIndex();
    ID3D12Resource* backBuffer = s.swapChain->BackBuffer(backBufferIndex);
    const D3D12_CPU_DESCRIPTOR_HANDLE rtv = s.swapChain->Rtv(backBufferIndex);
    const D3D12_CPU_DESCRIPTOR_HANDLE dsv = s.dsvHeap->Cpu(s.depthDsvSlot);
    const D3D12_CPU_DESCRIPTOR_HANDLE readOnlyDsv = s.dsvHeap->Cpu(s.depthReadOnlyDsvSlot);
    const D3D12_GPU_DESCRIPTOR_HANDLE depthSrv = s.srvHeap->Gpu(s.depthSrvSlot);

    // Camera data for the screen-space passes.
    PostFrameData post{.viewProjection = jitteredViewProjection,
                       .viewProjectionNoJitter = view.viewProjectionCameraRelative,
                       .prevViewProjectionNoJitter = s.prevViewProjection,
                       .cameraDelta = {view.cameraPosition.x - s.prevCameraPosition.x,
                                       view.cameraPosition.y - s.prevCameraPosition.y,
                                       view.cameraPosition.z - s.prevCameraPosition.z},
                       .frameIndex = static_cast<u32>(s.frameCounter),
                       .width = width,
                       .height = height,
                       .historyValid = s.historyValid,
                       .ssaoRadius = view.ssaoRadius,
                       .ssaoStrength = view.ssaoStrength,
                       .cloudDark = view.cloudDark,
                       .cloudGlow = view.cloudGlow,
                       .clouds = view.clouds,
                       .timeSeconds = view.timeSeconds};
    const bool postReady = s.postProcess->BeginFrame(*s.uploadRing, post);
    const XMVECTOR moved = XMLoadFloat3(&post.cameraDelta);
    s.cut = !s.historyValid || XMVectorGetX(XMVector3Length(moved)) > 10.0f; // meters: jumped somewhere else
    XMStoreFloat4x4(&s.clipToPrevClip, XMMatrixInverse(nullptr, viewProjection) * XMMatrixTranslationFromVector(moved) *
                                           XMLoadFloat4x4(s.cut ? &view.viewProjectionCameraRelative : &s.prevViewProjection));

    // 1. Depth prepass (camera view): the depth SSAO and TAA read, and zero overdraw later.
    cmd->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH, 0.0f, 0, 0, nullptr);
    cmd->OMSetRenderTargets(0, nullptr, FALSE, &dsv);
    SetViewport(cmd, width, height);
    {
        ChunkDrawContext prepass = drawContext;
        prepass.pass = ChunkPass::DepthPrepass;
        s.chunkRenderer->CullFirst(cmd, *s.uploadRing, prepass, width, height,
                                   static_cast<u32>(s.frameCounter % kFramesInFlight), releaseFence, completed);
        s.chunkRenderer->Record(cmd, *s.uploadRing, prepass);
        // What has come into view since the last frame.
        D3D12_RESOURCE_BARRIER depthForCulling = CD3DX12_RESOURCE_BARRIER::Transition(
            s.depthBuffer.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        cmd->ResourceBarrier(1, &depthForCulling);
        s.chunkRenderer->CullSecond(cmd, depthSrv);
        std::swap(depthForCulling.Transition.StateBefore, depthForCulling.Transition.StateAfter);
        cmd->ResourceBarrier(1, &depthForCulling);
        prepass.pass = ChunkPass::DepthRest;
        s.chunkRenderer->Record(cmd, *s.uploadRing, prepass);
    }
    const auto depthToRead = CD3DX12_RESOURCE_BARRIER::Transition(
        s.depthBuffer.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, kDepthRead);
    cmd->ResourceBarrier(1, &depthToRead);
    s.gpuTimer.Mark(cmd, GpuTimer::DepthPrepass);

    // 2. SSAO at half resolution, then a depth-aware blur that upsamples it to full resolution.
    if (view.ssaoStrength <= 0.0f && view.debugView != 1) { // switched off: open everywhere
        s.Transition(cmd, s.ssaoBlur, D3D12_RESOURCE_STATE_RENDER_TARGET);
        constexpr float kOpen[4] = {1.0f, 1.0f, 1.0f, 1.0f};
        cmd->ClearRenderTargetView(s.rtvHeap->Cpu(s.ssaoBlur.rtv), kOpen, 0, nullptr);
        s.Transition(cmd, s.ssaoBlur, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        SetViewport(cmd, width, height);
    } else if (postReady) {
        s.Transition(cmd, s.ssaoRaw, D3D12_RESOURCE_STATE_RENDER_TARGET);
        const D3D12_CPU_DESCRIPTOR_HANDLE rawRtv = s.rtvHeap->Cpu(s.ssaoRaw.rtv);
        cmd->OMSetRenderTargets(1, &rawRtv, FALSE, nullptr);
        SetViewport(cmd, s.ssaoRaw.width, s.ssaoRaw.height);
        s.postProcess->Ssao(cmd, depthSrv);
        s.Transition(cmd, s.ssaoRaw, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        s.Transition(cmd, s.ssaoBlur, D3D12_RESOURCE_STATE_RENDER_TARGET);
        const D3D12_CPU_DESCRIPTOR_HANDLE blurRtv = s.rtvHeap->Cpu(s.ssaoBlur.rtv);
        cmd->OMSetRenderTargets(1, &blurRtv, FALSE, nullptr);
        SetViewport(cmd, width, height);
        s.postProcess->SsaoBlur(cmd, s.srvHeap->Gpu(s.ssaoRaw.srv), depthSrv);
        s.Transition(cmd, s.ssaoBlur, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    }
    s.gpuTimer.Mark(cmd, GpuTimer::Ssao);

    // 3. HDR scene: sky, opaque chunks (depth read-only), water.
    s.Transition(cmd, s.hdr, D3D12_RESOURCE_STATE_RENDER_TARGET);
    const D3D12_CPU_DESCRIPTOR_HANDLE hdrRtv = s.rtvHeap->Cpu(s.hdr.rtv);
    cmd->OMSetRenderTargets(1, &hdrRtv, FALSE, &readOnlyDsv);
    if (postReady) {
        s.postProcess->Sky(cmd, SkyParameters{.viewProjectionCameraRelative = jitteredViewProjection,
                                              .sunDirection = view.sunDirection,
                                              .horizonColor = view.skyColor,
                                              .zenithColor = view.zenithColor,
                                              .sunIntensity = view.sunIntensity,
                                              .sunColor = view.sunColor,
                                              .stars = view.stars});
    } else {
        const float clearColor[4] = {view.skyColor.x, view.skyColor.y, view.skyColor.z, 1.0f};
        cmd->ClearRenderTargetView(hdrRtv, clearColor, 0, nullptr);
    }
    s.chunkRenderer->Record(cmd, *s.uploadRing, drawContext);
    if (view.river) {
        RiverRenderer::View riverView{.viewProjection = jitteredViewProjection,
                                      .prevViewProjection = s.prevViewProjection,
                                      .cameraPosition = view.cameraPosition,
                                      .cameraDelta = post.cameraDelta,
                                      .sunColor = view.sunColor,
                                      .sunIntensity = view.sunIntensity,
                                      .horizon = view.skyColor,
                                      .zenith = view.zenithColor,
                                      .stars = view.stars,
                                      .fogDensity = view.fogDensity,
                                      .cloudDark = view.cloudDark,
                                      .cloudGlow = view.cloudGlow,
                                      .clouds = view.clouds,
                                      .timeSeconds = view.timeSeconds,
                                      .width = width,
                                      .height = height,
                                      .lastFrameValid = s.historyValid,
                                      .lastFrame = s.srvHeap->Gpu(s.options.dlss != DlssMode::Off ? s.upscaled.srv : s.taa[s.taaIndex ^ 1u].srv),
                                      .depth = depthSrv};
        XMStoreFloat3(&riverView.sunDirection, XMVector3Normalize(XMLoadFloat3(&view.sunDirection)));
        s.riverRenderer->Record(cmd, *s.uploadRing, *view.river, riverView);
    }
    if (s.chunkRenderer->QuadIndicesReady()) {
        s.waterRenderer->Record(cmd, *s.uploadRing, drawContext, s.chunkRenderer->QuadIndexBufferView());
    }
    s.Transition(cmd, s.hdr, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    s.gpuTimer.Mark(cmd, GpuTimer::Scene);

    // 4. DLSS needs to know how everything moved on the screen: the still world from its depth, the rest drawn.
    const bool dlssOn = s.options.dlss != DlssMode::Off;
    if (postReady && (dlssOn || s.options.generatedFrames > 0)) {
        s.Transition(cmd, s.velocity, D3D12_RESOURCE_STATE_RENDER_TARGET);
        const D3D12_CPU_DESCRIPTOR_HANDLE velocityRtv = s.rtvHeap->Cpu(s.velocity.rtv);
        cmd->OMSetRenderTargets(1, &velocityRtv, FALSE, nullptr);
        s.postProcess->Velocity(cmd, depthSrv);
        if (!s.cut) {
            cmd->OMSetRenderTargets(1, &velocityRtv, FALSE, &readOnlyDsv);
            s.chunkRenderer->RecordMotion(cmd, *s.uploadRing, {.viewProjection = jitteredViewProjection,
                                                               .viewProjectionNoJitter = view.viewProjectionCameraRelative,
                                                               .prevViewProjectionNoJitter = s.prevViewProjection,
                                                               .cameraPosition = view.cameraPosition,
                                                               .prevCameraPosition = s.prevCameraPosition,
                                                               .width = width,
                                                               .height = height});
        }
        s.Transition(cmd, s.velocity, kReadAnywhere);
        s.chunkRenderer->RememberPoses();
    }

    // 5. TAA: resolve into this frame's history target (ping-pong). Or DLSS, which has a history of its own.
    const bool taaOn = !dlssOn && view.debugView != 3;
    Impl::ScreenTarget* resolvedTarget = taaOn ? &s.taa[s.taaIndex] : &s.hdr;
    bool upscaledNow = false;
    if (dlssOn && postReady) {
        s.Transition(cmd, s.hdr, kReadAnywhere);
        s.Transition(cmd, s.upscaled, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        const auto done = s.dlss->Upscale(cmd, {.color = s.hdr.resource.Get(),
                                                .depth = s.depthBuffer.Get(),
                                                .motion = s.velocity.resource.Get(),
                                                .output = s.upscaled.resource.Get(),
                                                .render = s.renderSize,
                                                .jitterX = s.jitterX,
                                                .jitterY = s.jitterY,
                                                .reset = s.cut});
        cmd->SetDescriptorHeaps(1, shaderHeaps); // it has its own
        s.Transition(cmd, s.upscaled, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        if (done) {
            resolvedTarget = &s.upscaled;
            upscaledNow = true;
        } else { // this frame is shown as it is, the next ones with TAA
            NOVA_LOG_WARN("{}; switched off", done.error().message);
            s.support.dlss = false;
            s.support.dlssNote = "DLSS stopped working, see nova.log. The next start tries again.";
            s.reconfigure = true;
        }
    }
    Impl::ScreenTarget& resolved = *resolvedTarget;
    if (postReady) {
        if (taaOn) {
            const Impl::ScreenTarget& history = s.taa[s.taaIndex ^ 1u];
            s.Transition(cmd, resolved, D3D12_RESOURCE_STATE_RENDER_TARGET);
            const D3D12_CPU_DESCRIPTOR_HANDLE taaRtv = s.rtvHeap->Cpu(resolved.rtv);
            cmd->OMSetRenderTargets(1, &taaRtv, FALSE, nullptr);
            s.postProcess->Taa(cmd, s.srvHeap->Gpu(s.hdr.srv), s.srvHeap->Gpu(history.srv), depthSrv);
            s.Transition(cmd, resolved, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        }
        s.gpuTimer.Mark(cmd, GpuTimer::Taa);

        // 6. Bloom: threshold + downsample chain, then additive upsampling back to the first level.
        u32 srcWidth = resolved.width, srcHeight = resolved.height;
        D3D12_GPU_DESCRIPTOR_HANDLE source = s.srvHeap->Gpu(resolved.srv);
        const bool bloomOn = view.bloomIntensity > 0.0f;
        for (u32 i = 0; bloomOn && i < kBloomLevels; ++i) {
            Impl::ScreenTarget& level = s.bloom[i];
            s.Transition(cmd, level, D3D12_RESOURCE_STATE_RENDER_TARGET);
            const D3D12_CPU_DESCRIPTOR_HANDLE levelRtv = s.rtvHeap->Cpu(level.rtv);
            cmd->OMSetRenderTargets(1, &levelRtv, FALSE, nullptr);
            SetViewport(cmd, level.width, level.height);
            s.postProcess->BloomDownsample(cmd, source, srcWidth, srcHeight, i == 0 ? view.bloomThreshold : 0.0f, 0.5f);
            s.Transition(cmd, level, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            source = s.srvHeap->Gpu(level.srv);
            srcWidth = level.width;
            srcHeight = level.height;
        }
        for (u32 i = kBloomLevels - 1; bloomOn && i > 0; --i) {
            Impl::ScreenTarget& target = s.bloom[i - 1];
            s.Transition(cmd, target, D3D12_RESOURCE_STATE_RENDER_TARGET);
            const D3D12_CPU_DESCRIPTOR_HANDLE targetRtv = s.rtvHeap->Cpu(target.rtv);
            cmd->OMSetRenderTargets(1, &targetRtv, FALSE, nullptr);
            SetViewport(cmd, target.width, target.height);
            s.postProcess->BloomUpsample(cmd, s.srvHeap->Gpu(s.bloom[i].srv), s.bloom[i].width, s.bloom[i].height, 1.0f);
            s.Transition(cmd, target, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        }
    } else {
        s.gpuTimer.Mark(cmd, GpuTimer::Taa);
    }
    s.gpuTimer.Mark(cmd, GpuTimer::Bloom);

    // 7. Tone map into the back buffer, then the overlay on top. With layers the overlay goes into the user
    // interface's own target.
    const u32 outputWidth = s.swapChain->Width(), outputHeight = s.swapChain->Height();
    const bool generating = s.options.generatedFrames > 0; // the presenter fills the back buffers then
    SetViewport(cmd, outputWidth, outputHeight);
    D3D12_CPU_DESCRIPTOR_HANDLE picture = rtv;
    if (generating) {
        s.Transition(cmd, s.pictureNoUi, D3D12_RESOURCE_STATE_RENDER_TARGET);
        picture = s.rtvHeap->Cpu(s.pictureNoUi.rtv);
    } else {
        const auto backBufferToTarget =
            CD3DX12_RESOURCE_BARRIER::Transition(backBuffer, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
        cmd->ResourceBarrier(1, &backBufferToTarget);
    }
    cmd->OMSetRenderTargets(1, &picture, FALSE, nullptr);
    if (postReady) {
        const bool sameSize = resolved.width == outputWidth && resolved.height == outputHeight;
        s.postProcess->Tonemap(cmd, s.srvHeap->Gpu(resolved.srv), s.srvHeap->Gpu(s.bloom[0].srv), s.srvHeap->Gpu(s.ssaoBlur.srv),
                               {.exposure = view.exposure,
                                .bloomIntensity = view.bloomIntensity,
                                .debugView = view.debugView == 3 ? 0u : view.debugView,
                                .sceneWidth = sameSize ? 0 : resolved.width,
                                .sceneHeight = sameSize ? 0 : resolved.height,
                                .hdr = s.options.hdr,
                                .paperWhiteNits = s.options.paperWhiteNits,
                                .peakNits = s.support.peakNits,
                                .raw = generating});
    }
    s.gpuTimer.Mark(cmd, GpuTimer::Tonemap);
    if (s.Layered()) {
        s.Transition(cmd, s.ui, D3D12_RESOURCE_STATE_RENDER_TARGET);
        const D3D12_CPU_DESCRIPTOR_HANDLE uiRtv = s.rtvHeap->Cpu(s.ui.rtv);
        constexpr float kNothing[4] = {};
        cmd->ClearRenderTargetView(uiRtv, kNothing, 0, nullptr);
        cmd->OMSetRenderTargets(1, &uiRtv, FALSE, nullptr);
    }
    if (view.drawCrosshair) {
        (s.Layered() ? s.uiOverlayPass : s.overlayPass)->RecordCrosshair(cmd, outputWidth, outputHeight);
    }
    const auto shadowMapToDepth = CD3DX12_RESOURCE_BARRIER::Transition(s.shadowMap.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                                                                       D3D12_RESOURCE_STATE_DEPTH_WRITE);
    cmd->ResourceBarrier(1, &shadowMapToDepth);

    // Next frame reprojects against this one.
    s.prevViewProjection = view.viewProjectionCameraRelative;
    s.prevCameraPosition = view.cameraPosition;
    s.historyValid = postReady && (taaOn || upscaledNow);
    s.taaIndex ^= 1u;
    return sceneMs;
}

u32 Renderer::Impl::FinishLayers(ID3D12GraphicsCommandList* cmd, const FrameView& view) {
    const bool pictures = !view.images.empty(); // the main menu: there is no scene
    SetViewport(cmd, swapChain->Width(), swapChain->Height()); // ImGui leaves the clipping of its last window
    Transition(cmd, ui, kReadAnywhere);
    constexpr float kBlack[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    if (options.generatedFrames == 0) {
        const D3D12_CPU_DESCRIPTOR_HANDLE target = swapChain->Rtv(BackBufferIndex());
        cmd->OMSetRenderTargets(1, &target, FALSE, nullptr);
        postProcess->Composite(cmd, srvHeap->Gpu(ui.srv), options.hdr, options.paperWhiteNits, pictures);
        return 0;
    }

    PresentSlot& slot = presentSlots[presentSlot];
    if (!pictures) {
        Transition(cmd, pictureNoUi, D3D12_RESOURCE_STATE_COPY_SOURCE);
        Transition(cmd, slot.drawn, D3D12_RESOURCE_STATE_COPY_DEST);
        cmd->CopyResource(slot.drawn.resource.Get(), pictureNoUi.resource.Get());
    }
    Transition(cmd, slot.drawn, D3D12_RESOURCE_STATE_RENDER_TARGET);
    const D3D12_CPU_DESCRIPTOR_HANDLE target = rtvHeap->Cpu(slot.drawn.rtv);
    if (pictures) {
        cmd->ClearRenderTargetView(target, kBlack, 0, nullptr);
    }
    cmd->OMSetRenderTargets(1, &target, FALSE, nullptr);
    postProcess->Composite(cmd, srvHeap->Gpu(ui.srv), options.hdr, options.paperWhiteNits, pictures);

    u32 made = 0;
    const bool generate = !pictures && !view.inMenu && historyValid;
    if (generate) {
        Transition(cmd, slot.drawn, kReadAnywhere);
        Transition(cmd, pictureNoUi, kReadAnywhere);
        Dlss::GenerateInputs in{.picture = slot.drawn.resource.Get(),
                                .pictureNoUi = pictureNoUi.resource.Get(),
                                .ui = options.hdr ? nullptr : ui.resource.Get(), // it has to be in the picture's encoding
                                .depth = depthBuffer.Get(),
                                .motion = velocity.resource.Get(),
                                .count = options.generatedFrames,
                                .hdr = options.hdr,
                                .reset = cut || !generatedLast,
                                .jitterX = jitterX,
                                .jitterY = jitterY,
                                .projection = view.projection,
                                .clipToPrevClip = clipToPrevClip,
                                .cameraPosition = view.cameraPosition,
                                .cameraRight = view.cameraRight,
                                .cameraForward = view.cameraForward,
                                .nearZ = view.cameraNear,
                                .fovY = view.cameraFovY,
                                .aspect = static_cast<f32>(swapChain->Width()) / static_cast<f32>(swapChain->Height())};
        XMStoreFloat3(&in.cameraUp, XMVector3Cross(XMLoadFloat3(&view.cameraForward), XMLoadFloat3(&view.cameraRight)));
        for (; made < options.generatedFrames; ++made) {
            ScreenTarget& output = slot.generated[made];
            Transition(cmd, output, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            in.output = output.resource.Get();
            in.index = made + 1;
            const auto done = dlss->Generate(cmd, in);
            Transition(cmd, output, D3D12_RESOURCE_STATE_COPY_SOURCE);
            if (!done) {
                GiveUpGenerating(done.error());
                break;
            }
        }
        // After a cut there is nothing to go between: the frame before has nothing to do with this one.
        made = in.reset || made < options.generatedFrames ? 0 : made;
        ID3D12DescriptorHeap* heaps[] = {srvHeap->Get()};
        cmd->SetDescriptorHeaps(1, heaps);
    }
    generatedLast = generate && support.maxGeneratedFrames > 0;
    Transition(cmd, slot.drawn, D3D12_RESOURCE_STATE_COPY_SOURCE);
    return made;
}

// A frame of pictures only (the main menu). What was uploaded meanwhile is still prepared, so the world
// appears at once afterwards.
void Renderer::Impl::DrawImages(ID3D12GraphicsCommandList* cmd, const FrameView& view, u64 releaseFence, u64 completed) {
    imagePass->RecordUploads(cmd, *uploadRing); // first: the loading world must not take its room
    if (rayTracing) {
        rayTracing->RecordBuilds(commandList4.Get(), *uploadRing, releaseFence);
    }
    static_cast<void>(chunkRenderer->SyncTables(cmd, *uploadRing, rtAnchor, releaseFence, completed)); // only a world being drawn needs to know
    for (u32 pass = GpuTimer::Uploads; pass < GpuTimer::Overlay; ++pass) {
        gpuTimer.Mark(cmd, static_cast<GpuTimer::Pass>(pass)); // every mark is read back
    }
    const u32 index = BackBufferIndex();
    if (options.generatedFrames == 0) {
        const auto toTarget = CD3DX12_RESOURCE_BARRIER::Transition(swapChain->BackBuffer(index), D3D12_RESOURCE_STATE_PRESENT,
                                                                   D3D12_RESOURCE_STATE_RENDER_TARGET);
        cmd->ResourceBarrier(1, &toTarget);
    }
    if (Layered()) {
        Transition(cmd, ui, D3D12_RESOURCE_STATE_RENDER_TARGET);
    }
    const D3D12_CPU_DESCRIPTOR_HANDLE target = Layered() ? rtvHeap->Cpu(ui.rtv) : swapChain->UiRtv(index);
    constexpr float kBlack[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    cmd->ClearRenderTargetView(target, kBlack, 0, nullptr);
    cmd->OMSetRenderTargets(1, &target, FALSE, nullptr);
    SetViewport(cmd, swapChain->Width(), swapChain->Height());
    ID3D12DescriptorHeap* heaps[] = {srvHeap->Get()};
    cmd->SetDescriptorHeaps(1, heaps);
    imagePass->Record(cmd, *srvHeap, view.images, swapChain->Width(), swapChain->Height());
    historyValid = false; // the next frame of the world has nothing to blend with
}

void Renderer::RenderFrame(const FrameView& view) {
    Impl& s = *m_impl;
    NOVA_PROFILE_ZONE("Renderer::RenderFrame");

    if (s.reconfigure) {
        s.ApplyDisplayOptions();
    }
    Stopwatch waitClock;
    if (s.presenter) {
        s.presentSlot = s.presenter->WaitForRoom();
        if (FAILED(s.presenter->Status())) {
            s.HandleDeviceLost(s.presenter->Status(), "IDXGISwapChain::Present");
        }
    } else {
        s.swapChain->WaitForNextFrame();
    }

    Impl::FrameContext& frame = s.frames[s.frameCounter % kFramesInFlight];
    s.graphicsQueue->WaitForFence(frame.fenceValue); // GPU is done with this allocator
    const f64 waitMs = waitClock.Elapsed() * 1000.0;
    Stopwatch recordClock;
    NOVA_HR_VERIFY(frame.allocator->Reset());

    // Reclaim upload space and buffers the GPU has finished with.
    const u64 completed = s.graphicsQueue->CompletedValue();
    s.uploadRing->Retire(completed);
    s.chunkRenderer->ReleaseCompleted(completed);
    if (s.rayTracing) {
        s.rayTracing->ReleaseCompleted(completed);
    }
    s.waterRenderer->ReleaseCompleted(completed);

    ID3D12GraphicsCommandList* cmd = s.commandList.Get();
    NOVA_HR_VERIFY(cmd->Reset(frame.allocator.Get(), nullptr));
    s.gpuTimer.BeginFrame(cmd, static_cast<u32>(s.frameCounter % kFramesInFlight));

    // New sizes: DLSS prepares itself on the GPU. A failure shows when it is used.
    if (std::exchange(s.makeUpscaler, false)) {
        if (const auto made = s.dlss->CreateUpscaler(cmd, s.options.dlss, s.renderSize, s.resolvedSize); !made) {
            NOVA_LOG_WARN("{}", made.error().message);
        }
    }
    if (std::exchange(s.makeGenerator, false)) {
        const Extent2D output{s.swapChain->Width(), s.swapChain->Height()};
        if (const auto made = s.dlss->CreateGenerator(cmd, s.swapChain->BufferFormat(), s.renderSize, output); !made) {
            NOVA_LOG_WARN("{}", made.error().message);
        }
    }

    // Copies first: meshes uploaded this frame are drawn this frame.
    const u64 releaseFence = s.graphicsQueue->NextFenceValue();
    s.chunkRenderer->ProcessUploads(cmd, *s.uploadRing, kUploadBudgetBytesPerFrame, releaseFence);
    s.waterRenderer->ProcessUploads(cmd, *s.uploadRing, kUploadBudgetBytesPerFrame / 2, releaseFence);

    const f64 uploadMs = recordClock.Elapsed() * 1000.0;

    f64 sceneMs = 0.0;
    if (view.images.empty()) {
        sceneMs = s.DrawScene(cmd, view, releaseFence, completed);
    } else {
        s.DrawImages(cmd, view, releaseFence, completed);
    }
    const u32 backBufferIndex = s.BackBufferIndex();
    if (s.uiCallback && view.images.empty()) {
        const D3D12_CPU_DESCRIPTOR_HANDLE uiRtv = s.Layered() ? s.rtvHeap->Cpu(s.ui.rtv) : s.swapChain->UiRtv(backBufferIndex);
        cmd->OMSetRenderTargets(1, &uiRtv, FALSE, nullptr);
        SetViewport(cmd, s.swapChain->Width(), s.swapChain->Height());
        s.uiCallback(cmd);
    }
    const u32 generated = s.Layered() ? s.FinishLayers(cmd, view) : 0;
    if (view.images.empty()) { // DLSS was the last to read it
        const auto depthToWrite = CD3DX12_RESOURCE_BARRIER::Transition(s.depthBuffer.Get(), kDepthRead, D3D12_RESOURCE_STATE_DEPTH_WRITE);
        cmd->ResourceBarrier(1, &depthToWrite);
    }
    // Where the finished picture is.
    ID3D12Resource* backBuffer = s.presenter ? s.presentSlots[s.presentSlot].drawn.resource.Get() : s.swapChain->BackBuffer(backBufferIndex);
    const D3D12_RESOURCE_STATES finishedState = s.presenter ? D3D12_RESOURCE_STATE_COPY_SOURCE : D3D12_RESOURCE_STATE_RENDER_TARGET;
    s.gpuTimer.Mark(cmd, GpuTimer::Overlay);
    s.gpuTimer.EndFrame(cmd);

    // Optional screenshot: copy the finished back buffer into a readback buffer.
    dx12::ComPtr<ID3D12Resource> screenshotBuffer;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT screenshotFootprint{};
    const u32 shotWidth = s.swapChain->Width();
    const u32 shotHeight = s.swapChain->Height();
    D3D12_RESOURCE_STATES backBufferState = finishedState;
    if (s.screenshotPath) {
        const D3D12_RESOURCE_DESC bbDesc = backBuffer->GetDesc();
        UINT64 totalBytes = 0;
        s.device->Get()->GetCopyableFootprints(&bbDesc, 0, 1, 0, &screenshotFootprint, nullptr, nullptr, &totalBytes);
        const CD3DX12_HEAP_PROPERTIES readbackHeap(D3D12_HEAP_TYPE_READBACK);
        const CD3DX12_RESOURCE_DESC bufferDesc = CD3DX12_RESOURCE_DESC::Buffer(totalBytes);
        NOVA_HR_VERIFY(s.device->Get()->CreateCommittedResource(&readbackHeap, D3D12_HEAP_FLAG_NONE, &bufferDesc,
                                                                D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                                IID_PPV_ARGS(&screenshotBuffer)));
        if (backBufferState != D3D12_RESOURCE_STATE_COPY_SOURCE) {
            const auto toCopySource = CD3DX12_RESOURCE_BARRIER::Transition(backBuffer, backBufferState, D3D12_RESOURCE_STATE_COPY_SOURCE);
            cmd->ResourceBarrier(1, &toCopySource);
        }
        const CD3DX12_TEXTURE_COPY_LOCATION dst(screenshotBuffer.Get(), screenshotFootprint);
        const CD3DX12_TEXTURE_COPY_LOCATION src(backBuffer, 0);
        cmd->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
        backBufferState = D3D12_RESOURCE_STATE_COPY_SOURCE;
    }

    if (!s.presenter) {
        const auto toPresent = CD3DX12_RESOURCE_BARRIER::Transition(backBuffer, backBufferState, D3D12_RESOURCE_STATE_PRESENT);
        cmd->ResourceBarrier(1, &toPresent);
    }
    NOVA_HR_VERIFY(cmd->Close());

    ID3D12CommandList* lists[] = {cmd};
    s.graphicsQueue->Execute(lists);
    const f64 recordMs = recordClock.Elapsed() * 1000.0;

    const HRESULT presentResult = s.presenter ? S_OK : s.swapChain->Present(s.vsync);
    if (presentResult == DXGI_ERROR_DEVICE_REMOVED || presentResult == DXGI_ERROR_DEVICE_RESET) {
        s.HandleDeviceLost(presentResult, "IDXGISwapChain::Present");
    }
    if (FAILED(presentResult)) {
        NOVA_LOG_ERROR("Present failed: {}", dx12::HResultToString(presentResult));
    }

    frame.fenceValue = s.graphicsQueue->Signal();
    NOVA_ASSERT(frame.fenceValue >= releaseFence);
    if (s.presenter) {
        const Impl::PresentSlot& slot = s.presentSlots[s.presentSlot];
        FramePresenter::Frame pictures{.generatedCount = generated, .drawn = slot.drawn.resource.Get(), .fence = frame.fenceValue, .vsync = s.vsync};
        for (u32 i = 0; i < generated; ++i) {
            pictures.generated[i] = slot.generated[i].resource.Get();
        }
        s.presenter->Show(pictures);
    }
    s.uploadRing->FinishFrame(frame.fenceValue);
    ++s.frameCounter;

    if (screenshotBuffer) {
        s.graphicsQueue->WaitForFence(frame.fenceValue);
        s.WriteScreenshot(screenshotBuffer.Get(), screenshotFootprint, shotWidth, shotHeight, *s.screenshotPath);
        s.screenshotPath.reset();
    }

    const ChunkRenderStats& chunkStats = s.chunkRenderer->Stats();
    s.stats = RenderStats{.chunksResident = chunkStats.chunksResident,
                          .chunksDrawn = chunkStats.chunksDrawn,
                          .chunksCulled = chunkStats.chunksCulled,
                          .chunksHidden = chunkStats.chunksHidden,
                          .trianglesDrawn = chunkStats.trianglesDrawn,
                          .chunkMeshBytes = chunkStats.meshBytes,
                          .chunkMeshBytesReserved = chunkStats.meshBytesReserved,
                          .pendingUploads = chunkStats.pendingUploads,
                          .bytesUploaded = chunkStats.bytesUploadedThisFrame,
                          .waterChunksDrawn = s.waterRenderer->Stats().chunksDrawn,
                          .waterQuadsDrawn = s.waterRenderer->Stats().quadsDrawn};
    if (s.rayTracing) {
        const RayTracingStats& rt = s.rayTracing->Stats();
        s.stats.rtBlasCount = rt.blasCount;
        s.stats.rtInstances = view.rayTracedShadows ? s.rtInstanceCount : 0;
        s.stats.rtBlasBytes = rt.blasBytes;
        s.stats.rtBlasReserved = rt.blasReserved;
        s.stats.rtBlasReservedPeak = rt.blasReservedPeak;
        s.stats.rtPendingBuilds = rt.pendingBuilds;
        s.stats.rtCompactions = rt.compactions;
        s.stats.rtBytesSavedByCompaction = rt.bytesSavedByCompaction;
    }
    s.stats.generatedFrames = generated;
    s.stats.renderSize = s.renderSize;
    s.stats.cpuWaitMs = static_cast<f32>(waitMs);
    s.stats.cpuRecordMs = static_cast<f32>(recordMs);
    s.stats.cpuUploadMs = static_cast<f32>(uploadMs);
    s.stats.cpuSceneMs = static_cast<f32>(sceneMs);
    s.stats.cpuDrawMs = static_cast<f32>(recordMs - uploadMs - sceneMs);
    if (s.gpuTimer.Valid()) {
        s.stats.gpuFrameMs = s.gpuTimer.FrameMs();
        for (u32 p = 0; p < GpuTimer::kPassCount; ++p) {
            s.stats.gpuPassMs[p] = s.gpuTimer.PassMs(static_cast<GpuTimer::Pass>(p));
        }
    }
}

const char* Renderer::GpuPassName(u32 pass) {
    return pass < GpuTimer::kPassCount ? GpuTimer::PassName(static_cast<GpuTimer::Pass>(pass)) : "?";
}

void Renderer::SetMaterials(const voxel::MaterialRegistry& materials) {
    m_impl->chunkRenderer->SetMaterials(materials.All());
}

void Renderer::UploadChunkMesh(voxel::ChunkCoord coord, voxel::ChunkMeshData&& mesh) {
    m_impl->chunkRenderer->QueueUpload(MeshKey{kWorldObject, coord}, std::move(mesh));
}

void Renderer::RemoveChunkMesh(voxel::ChunkCoord coord) {
    m_impl->chunkRenderer->Remove(MeshKey{kWorldObject, coord}, m_impl->graphicsQueue->NextFenceValue());
}

void Renderer::SetChunkLightCells(voxel::ChunkCoord coord, std::shared_ptr<const voxel::ChunkLightCells> cells) {
    if (m_impl->lightVolume) {
        m_impl->lightVolume->SetChunk(coord, cells);
        m_impl->farLightVolume->SetChunk(coord, std::move(cells));
    }
}

void Renderer::UploadObjectMesh(RenderObjectId object, voxel::ChunkCoord localChunk, voxel::ChunkMeshData&& mesh) {
    NOVA_ASSERT(object != kWorldObject);
    m_impl->chunkRenderer->QueueUpload(MeshKey{object, localChunk}, std::move(mesh));
}

void Renderer::SetObjectTransform(RenderObjectId object, const ObjectTransform& transform) {
    m_impl->chunkRenderer->SetObjectTransform(object, transform);
}

void Renderer::SetRubble(std::span<const RubbleInstance> grains) {
    if (auto set = m_impl->chunkRenderer->SetRubble(grains); !set) {
        NOVA_LOG_WARN("Cannot show rubble: {}", set.error().message);
    }
}

void Renderer::SetRubbleBlend(f32 blend) { m_impl->chunkRenderer->SetRubbleBlend(blend); }

void Renderer::SetParticles(std::span<const RubbleInstance> particles) {
    if (auto set = m_impl->chunkRenderer->SetParticles(particles); !set) {
        NOVA_LOG_WARN("Cannot show fire and smoke: {}", set.error().message);
    }
}

void Renderer::RemoveObjectMesh(RenderObjectId object, voxel::ChunkCoord localChunk) {
    m_impl->chunkRenderer->RemoveObjectMesh(object, localChunk, m_impl->graphicsQueue->NextFenceValue());
}

void Renderer::RemoveObject(RenderObjectId object) {
    m_impl->chunkRenderer->RemoveObject(object, m_impl->graphicsQueue->NextFenceValue());
}

bool Renderer::HasPendingUploads(RenderObjectId from, RenderObjectId to) const {
    return m_impl->chunkRenderer->HasPending(from, to);
}

void Renderer::UploadWaterMesh(voxel::ChunkCoord coord, water::WaterMeshData&& mesh) {
    m_impl->waterRenderer->QueueUpload(coord, std::move(mesh));
}

void Renderer::RemoveWaterMesh(voxel::ChunkCoord coord) {
    m_impl->waterRenderer->Remove(coord, m_impl->graphicsQueue->NextFenceValue());
}

const RenderStats& Renderer::LastFrameStats() const {
    return m_impl->stats;
}

Result<u32> Renderer::CreateImage(u32 width, u32 height, std::span<const u8> rgba) {
    return m_impl->imagePass->Add(m_impl->device->Get(), *m_impl->graphicsQueue, *m_impl->srvHeap, width, height, rgba);
}

Result<u32> Renderer::CreateVideo(u32 width, u32 height, bool bt709, bool fullRange) {
    return m_impl->imagePass->AddVideo(m_impl->device->Get(), *m_impl->srvHeap, width, height, ColorsOf(bt709, fullRange));
}

void Renderer::SetVideoFrame(u32 image, std::vector<u8> nv12) {
    m_impl->imagePass->SetVideoFrame(image, std::move(nv12));
}

void Renderer::RequestScreenshot(std::filesystem::path path) {
    m_impl->screenshotPath = std::move(path);
}

bool Renderer::ScreenshotPending() const {
    return m_impl->screenshotPath.has_value();
}

void Renderer::SetVSync(bool enabled) {
    m_impl->vsync = enabled;
}

bool Renderer::VSync() const {
    return m_impl->vsync;
}

UiBackendInfo Renderer::GetUiBackendInfo() const {
    return {.device = m_impl->device->Get(),
            .queue = m_impl->graphicsQueue->Get(),
            .shaderHeap = m_impl->srvHeap->Get(),
            .backBufferFormat = static_cast<u32>(dx12::SwapChain::kUiFormat),
            .framesInFlight = kFramesInFlight};
}

bool Renderer::AllocateShaderDescriptor(u64& cpuHandle, u64& gpuHandle) {
    const auto slot = m_impl->srvHeap->Allocate();
    if (!slot) {
        return false;
    }
    cpuHandle = m_impl->srvHeap->Cpu(*slot).ptr;
    gpuHandle = m_impl->srvHeap->Gpu(*slot).ptr;
    return true;
}

void Renderer::FreeShaderDescriptor(u64 cpuHandle) {
    m_impl->srvHeap->Free(m_impl->srvHeap->IndexOf(D3D12_CPU_DESCRIPTOR_HANDLE{static_cast<SIZE_T>(cpuHandle)}));
}

void Renderer::SetUiCallback(std::function<void(ID3D12GraphicsCommandList*)> callback) {
    m_impl->uiCallback = std::move(callback);
}

void Renderer::WaitForGpu() { m_impl->StopUsingWindow(); }

bool Renderer::RayTracingAvailable() const {
    return m_impl->rayTracing != nullptr && m_impl->chunkRenderer->HasRayTracedPipeline();
}

const GpuInfo& Renderer::GetGpuInfo() const {
    return m_impl->gpuInfo;
}

u64 Renderer::FramesRendered() const {
    return m_impl->frameCounter;
}

} // namespace nova
