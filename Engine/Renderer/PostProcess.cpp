#include "Renderer/PostProcess.h"

#include <algorithm>
#include <cstring>

#include "Core/Log.h"
#include "Renderer/DX12/ShaderBytecode.h"
#include "Renderer/DX12/UploadRing.h"

using namespace DirectX;

namespace nova {
namespace {

constexpr UINT kRootConstants = 0; // 32 root constants, b0
constexpr UINT kRootFrameData = 1; // CBV b1
constexpr UINT kRootInput0 = 2;    // descriptor tables t0..t3

struct FrameDataGpu {
    XMFLOAT4X4 viewProjection;
    XMFLOAT4X4 invViewProjection;
    XMFLOAT4X4 viewProjectionNoJitter;
    XMFLOAT4X4 prevViewProjectionNoJitter;
    XMFLOAT3 cameraDelta;
    f32 frameIndex;
    XMFLOAT4 screenSize;
    XMFLOAT4 frameParams;
    XMFLOAT4 cloudDark;
    XMFLOAT4 cloudGlow;
};

XMFLOAT4X4 Transposed(const XMFLOAT4X4& m) {
    XMFLOAT4X4 out;
    XMStoreFloat4x4(&out, XMMatrixTranspose(XMLoadFloat4x4(&m)));
    return out;
}

} // namespace

Result<std::unique_ptr<PostProcess>> PostProcess::Create(ID3D12Device* device, const std::filesystem::path& shaderDirectory,
                                                          const Formats& formats) {
    auto vs = dx12::ShaderBytecode::LoadFromFile(shaderDirectory / "Post.vs.cso");
    if (!vs) {
        return std::unexpected(vs.error());
    }
    auto pass = std::unique_ptr<PostProcess>(new PostProcess());
    NOVA_HR_TRY(device->CreateRootSignature(0, vs->Data(), vs->Size(), IID_PPV_ARGS(&pass->m_rootSignature)));
    dx12::SetDebugName(pass->m_rootSignature.Get(), L"Post RootSignature");

    D3D12_GRAPHICS_PIPELINE_STATE_DESC base{};
    base.pRootSignature = pass->m_rootSignature.Get();
    base.VS = vs->Get();
    base.BlendState = CD3DX12_BLEND_DESC(D3D12_DEFAULT);
    base.SampleMask = UINT_MAX;
    base.RasterizerState = CD3DX12_RASTERIZER_DESC(D3D12_DEFAULT);
    base.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    base.DepthStencilState = CD3DX12_DEPTH_STENCIL_DESC(D3D12_DEFAULT);
    base.DepthStencilState.DepthEnable = FALSE;
    base.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    base.NumRenderTargets = 1;
    base.DSVFormat = DXGI_FORMAT_UNKNOWN; // no depth buffer bound, except for the sky
    base.SampleDesc = {1, 0};

    struct PsoSpec {
        const char* file;
        DXGI_FORMAT format;
        D3D12_BLEND over; // what is there already is multiplied with it, and the pass added; ZERO = replaced
        bool withDepth;
        dx12::ComPtr<ID3D12PipelineState>* out;
        const wchar_t* name;
    };
    const PsoSpec specs[] = {
        {"PostSky.ps.cso", formats.hdr, D3D12_BLEND_ZERO, true, &pass->m_sky, L"Sky PSO"},
        {"PostSsao.ps.cso", formats.ao, D3D12_BLEND_ZERO, false, &pass->m_ssao, L"SSAO PSO"},
        {"PostSsaoBlur.ps.cso", formats.ao, D3D12_BLEND_ZERO, false, &pass->m_ssaoBlur, L"SSAO Blur PSO"},
        {"PostTaa.ps.cso", formats.hdr, D3D12_BLEND_ZERO, false, &pass->m_taa, L"TAA PSO"},
        {"PostBloomDown.ps.cso", formats.bloom, D3D12_BLEND_ZERO, false, &pass->m_bloomDown, L"Bloom Downsample PSO"},
        {"PostBloomUp.ps.cso", formats.bloom, D3D12_BLEND_ONE, false, &pass->m_bloomUp, L"Bloom Upsample PSO"},
        {"PostVelocity.ps.cso", formats.velocity, D3D12_BLEND_ZERO, false, &pass->m_velocity, L"Velocity PSO"},
        // Both kinds of screen from the start, so that switching HDR has nothing to compile.
        {"PostTonemap.ps.cso", formats.backBuffer, D3D12_BLEND_ZERO, false, &pass->m_tonemap, L"Tonemap PSO"},
        {"PostTonemap.ps.cso", formats.backBufferRaw, D3D12_BLEND_ZERO, false, &pass->m_tonemapRaw, L"Tonemap Raw PSO"},
        {"PostTonemapHdr.ps.cso", formats.backBufferHdr, D3D12_BLEND_ZERO, false, &pass->m_tonemapHdr, L"Tonemap HDR PSO"},
        {"PostComposite.ps.cso", formats.backBufferRaw, D3D12_BLEND_INV_SRC_ALPHA, false, &pass->m_composite, L"Composite PSO"},
        {"PostComposite.ps.cso", formats.backBufferHdr, D3D12_BLEND_INV_SRC_ALPHA, false, &pass->m_compositeHdr, L"Composite HDR PSO"},
    };
    for (const PsoSpec& spec : specs) {
        auto ps = dx12::ShaderBytecode::LoadFromFile(shaderDirectory / spec.file);
        if (!ps) {
            return std::unexpected(ps.error());
        }
        D3D12_GRAPHICS_PIPELINE_STATE_DESC pso = base;
        pso.PS = ps->Get();
        pso.RTVFormats[0] = spec.format;
        pso.DSVFormat = spec.withDepth ? formats.depth : DXGI_FORMAT_UNKNOWN;
        if (spec.over != D3D12_BLEND_ZERO) {
            D3D12_RENDER_TARGET_BLEND_DESC& blend = pso.BlendState.RenderTarget[0];
            blend.BlendEnable = TRUE;
            blend.SrcBlend = D3D12_BLEND_ONE;
            blend.DestBlend = spec.over;
            blend.BlendOp = D3D12_BLEND_OP_ADD;
        }
        NOVA_HR_TRY(device->CreateGraphicsPipelineState(&pso, IID_PPV_ARGS(spec.out->GetAddressOf())));
        dx12::SetDebugName(spec.out->Get(), spec.name);
    }
    return pass;
}

bool PostProcess::BeginFrame(dx12::UploadRing& ring, const PostFrameData& frame) {
    const auto alloc = ring.Allocate(sizeof(FrameDataGpu), D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT);
    if (!alloc) {
        NOVA_LOG_WARN("Upload ring exhausted; post-processing skipped this frame");
        m_frameData = 0;
        return false;
    }
    FrameDataGpu gpu{};
    const XMMATRIX vp = XMLoadFloat4x4(&frame.viewProjection);
    XMFLOAT4X4 inverse;
    XMStoreFloat4x4(&inverse, XMMatrixInverse(nullptr, vp));
    gpu.viewProjection = Transposed(frame.viewProjection);
    gpu.invViewProjection = Transposed(inverse);
    gpu.viewProjectionNoJitter = Transposed(frame.viewProjectionNoJitter);
    gpu.prevViewProjectionNoJitter = Transposed(frame.prevViewProjectionNoJitter);
    gpu.cameraDelta = frame.cameraDelta;
    gpu.frameIndex = static_cast<f32>(frame.frameIndex % 1024);
    gpu.screenSize = {static_cast<f32>(frame.width), static_cast<f32>(frame.height), 1.0f / static_cast<f32>(frame.width),
                      1.0f / static_cast<f32>(frame.height)};
    gpu.frameParams = {frame.historyValid ? 1.0f : 0.0f, frame.ssaoRadius, frame.ssaoStrength, 0.0f};
    gpu.cloudDark = {frame.cloudDark.x, frame.cloudDark.y, frame.cloudDark.z, frame.clouds};
    gpu.cloudGlow = {frame.cloudGlow.x, frame.cloudGlow.y, frame.cloudGlow.z, frame.timeSeconds};
    std::memcpy(alloc->cpu, &gpu, sizeof(gpu));
    m_frameData = alloc->gpu;
    return true;
}

void PostProcess::Draw(ID3D12GraphicsCommandList* cmd, ID3D12PipelineState* pso, const PassConstants& constants,
                       std::array<D3D12_GPU_DESCRIPTOR_HANDLE, 4> inputs) const {
    // Every table gets a valid descriptor, even the ones a pass does not read.
    for (auto& input : inputs) {
        if (input.ptr == 0) {
            input = inputs[0];
        }
    }
    cmd->SetGraphicsRootSignature(m_rootSignature.Get());
    cmd->SetPipelineState(pso);
    cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    static_assert(sizeof(PassConstants) == 32 * sizeof(u32), "must match POST_ROOT_SIGNATURE");
    cmd->SetGraphicsRoot32BitConstants(kRootConstants, sizeof(constants) / sizeof(u32), &constants, 0);
    cmd->SetGraphicsRootConstantBufferView(kRootFrameData, m_frameData);
    for (UINT i = 0; i < 4; ++i) {
        if (inputs[i].ptr != 0) {
            cmd->SetGraphicsRootDescriptorTable(kRootInput0 + i, inputs[i]);
        }
    }
    cmd->DrawInstanced(3, 1, 0, 0);
}

void PostProcess::Sky(ID3D12GraphicsCommandList* cmd, const SkyParameters& sky) const {
    PassConstants c{};
    const XMMATRIX inverse = XMMatrixInverse(nullptr, XMLoadFloat4x4(&sky.viewProjectionCameraRelative));
    XMStoreFloat4x4(&c.matrix, XMMatrixTranspose(inverse));
    XMFLOAT3 sun;
    XMStoreFloat3(&sun, XMVector3Normalize(XMLoadFloat3(&sky.sunDirection)));
    c.params0 = {sun.x, sun.y, sun.z, 0.0f};
    c.params1 = {sky.horizonColor.x, sky.horizonColor.y, sky.horizonColor.z, sky.sunIntensity};
    c.params2 = {sky.zenithColor.x, sky.zenithColor.y, sky.zenithColor.z, sky.stars};
    c.params3 = {sky.sunColor.x, sky.sunColor.y, sky.sunColor.z, 0.0f};
    Draw(cmd, m_sky.Get(), c, {});
}

void PostProcess::Ssao(ID3D12GraphicsCommandList* cmd, D3D12_GPU_DESCRIPTOR_HANDLE depth) const {
    Draw(cmd, m_ssao.Get(), PassConstants{}, {depth});
}

void PostProcess::SsaoBlur(ID3D12GraphicsCommandList* cmd, D3D12_GPU_DESCRIPTOR_HANDLE rawAo,
                           D3D12_GPU_DESCRIPTOR_HANDLE depth) const {
    Draw(cmd, m_ssaoBlur.Get(), PassConstants{}, {rawAo, depth});
}

void PostProcess::Taa(ID3D12GraphicsCommandList* cmd, D3D12_GPU_DESCRIPTOR_HANDLE current,
                      D3D12_GPU_DESCRIPTOR_HANDLE history, D3D12_GPU_DESCRIPTOR_HANDLE depth) const {
    Draw(cmd, m_taa.Get(), PassConstants{}, {current, history, depth});
}

void PostProcess::BloomDownsample(ID3D12GraphicsCommandList* cmd, D3D12_GPU_DESCRIPTOR_HANDLE source, u32 sourceWidth,
                                  u32 sourceHeight, f32 threshold, f32 knee) const {
    PassConstants c{};
    c.params0 = {1.0f / static_cast<f32>(sourceWidth), 1.0f / static_cast<f32>(sourceHeight), threshold, knee};
    Draw(cmd, m_bloomDown.Get(), c, {source});
}

void PostProcess::BloomUpsample(ID3D12GraphicsCommandList* cmd, D3D12_GPU_DESCRIPTOR_HANDLE source, u32 sourceWidth,
                                u32 sourceHeight, f32 radius) const {
    PassConstants c{};
    c.params0 = {1.0f / static_cast<f32>(sourceWidth), 1.0f / static_cast<f32>(sourceHeight), radius, 0.0f};
    Draw(cmd, m_bloomUp.Get(), c, {source});
}

void PostProcess::Tonemap(ID3D12GraphicsCommandList* cmd, D3D12_GPU_DESCRIPTOR_HANDLE scene,
                          D3D12_GPU_DESCRIPTOR_HANDLE bloom, D3D12_GPU_DESCRIPTOR_HANDLE ssao,
                          const TonemapParameters& p) const {
    PassConstants c{};
    c.params0 = {p.exposure, p.bloomIntensity, static_cast<f32>(p.debugView), p.raw ? 1.0f : 0.0f};
    c.params1 = {static_cast<f32>(p.sceneWidth), static_cast<f32>(p.sceneHeight), p.paperWhiteNits, std::max(p.peakNits, p.paperWhiteNits * 1.5f)};
    Draw(cmd, p.hdr ? m_tonemapHdr.Get() : p.raw ? m_tonemapRaw.Get() : m_tonemap.Get(), c, {scene, bloom, ssao});
}

void PostProcess::Velocity(ID3D12GraphicsCommandList* cmd, D3D12_GPU_DESCRIPTOR_HANDLE depth) const {
    Draw(cmd, m_velocity.Get(), PassConstants{}, {depth});
}

void PostProcess::Composite(ID3D12GraphicsCommandList* cmd, D3D12_GPU_DESCRIPTOR_HANDLE picture, bool hdr, f32 paperWhiteNits,
                            bool opaque) const {
    PassConstants c{};
    c.params0 = {hdr ? 1.0f : 0.0f, paperWhiteNits, opaque ? 1.0f : 0.0f, 0.0f};
    Draw(cmd, hdr ? m_compositeHdr.Get() : m_composite.Get(), c, {picture});
}

} // namespace nova
