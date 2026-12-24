#include "Renderer/RiverRenderer.h"

#include <algorithm>
#include <cstring>

#include "Core/Log.h"
#include "Renderer/DX12/ShaderBytecode.h"
#include "Renderer/DX12/UploadRing.h"

using namespace DirectX;

namespace nova {
namespace {

// Matches RiverConstants in River.hlsl.
struct ConstantsGpu {
    XMFLOAT4X4 viewProjection;
    XMFLOAT4X4 prevViewProjection;
    XMFLOAT4X4 toHull;
    XMFLOAT4 rect;
    XMFLOAT3 cameraDelta;
    f32 level;
    XMFLOAT3 cameraPosition;
    f32 time;
    XMFLOAT4 sunDirection;
    XMFLOAT4 sunColor;
    XMFLOAT4 horizon;
    XMFLOAT4 zenith;
    XMFLOAT4 cloudDark;
    XMFLOAT4 cloudGlow;
    XMFLOAT4 screen;
    XMFLOAT4 trailBounds;
    std::array<XMFLOAT4, RiverRenderer::kTrailPoints> trail;
};

XMFLOAT4X4 Transposed(const XMFLOAT4X4& m) {
    XMFLOAT4X4 out;
    XMStoreFloat4x4(&out, XMMatrixTranspose(XMLoadFloat4x4(&m)));
    return out;
}

XMFLOAT4 With(const XMFLOAT3& v, f32 w) { return {v.x, v.y, v.z, w}; }

} // namespace

Result<std::unique_ptr<RiverRenderer>> RiverRenderer::Create(ID3D12Device* device, const std::filesystem::path& shaderDirectory,
                                                             DXGI_FORMAT renderTargetFormat, DXGI_FORMAT depthFormat) {
    auto vs = dx12::ShaderBytecode::LoadFromFile(shaderDirectory / "River.vs.cso");
    if (!vs) {
        return std::unexpected(vs.error());
    }
    auto ps = dx12::ShaderBytecode::LoadFromFile(shaderDirectory / "River.ps.cso");
    if (!ps) {
        return std::unexpected(ps.error());
    }
    auto renderer = std::unique_ptr<RiverRenderer>(new RiverRenderer());
    NOVA_HR_TRY(device->CreateRootSignature(0, vs->Data(), vs->Size(), IID_PPV_ARGS(&renderer->m_rootSignature)));
    dx12::SetDebugName(renderer->m_rootSignature.Get(), L"River RootSignature");

    D3D12_GRAPHICS_PIPELINE_STATE_DESC pso{};
    pso.pRootSignature = renderer->m_rootSignature.Get();
    pso.VS = vs->Get();
    pso.PS = ps->Get();
    pso.BlendState = CD3DX12_BLEND_DESC(D3D12_DEFAULT);
    D3D12_RENDER_TARGET_BLEND_DESC& blend = pso.BlendState.RenderTarget[0];
    blend.BlendEnable = TRUE;
    blend.SrcBlend = D3D12_BLEND_SRC_ALPHA;
    blend.DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
    blend.BlendOp = D3D12_BLEND_OP_ADD;
    pso.SampleMask = UINT_MAX;
    pso.RasterizerState = CD3DX12_RASTERIZER_DESC(D3D12_DEFAULT);
    pso.RasterizerState.CullMode = D3D12_CULL_MODE_NONE; // seen from above and from underwater
    pso.DepthStencilState = CD3DX12_DEPTH_STENCIL_DESC(D3D12_DEFAULT);
    pso.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_GREATER; // reversed-Z
    pso.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
    pso.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    pso.NumRenderTargets = 1;
    pso.RTVFormats[0] = renderTargetFormat;
    pso.DSVFormat = depthFormat;
    pso.SampleDesc = {1, 0};
    NOVA_HR_TRY(device->CreateGraphicsPipelineState(&pso, IID_PPV_ARGS(&renderer->m_pipeline)));
    dx12::SetDebugName(renderer->m_pipeline.Get(), L"River PSO");
    return renderer;
}

void RiverRenderer::Record(ID3D12GraphicsCommandList* cmd, dx12::UploadRing& ring, const RiverLook& river, const View& view) const {
    const auto alloc = ring.Allocate(sizeof(ConstantsGpu), D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT);
    if (!alloc) {
        return;
    }
    const XMFLOAT3& eye = view.cameraPosition;
    ConstantsGpu c{};
    c.viewProjection = Transposed(view.viewProjection);
    c.prevViewProjection = Transposed(view.prevViewProjection);
    if (river.toHull) {
        c.toHull = Transposed(*river.toHull);
    }
    c.rect = {river.minX - eye.x, river.minZ - eye.z, river.maxX - eye.x, river.maxZ - eye.z};
    c.cameraDelta = view.cameraDelta;
    c.level = river.level - eye.y;
    c.cameraPosition = eye;
    c.time = view.timeSeconds;
    c.sunDirection = With(view.sunDirection, view.lastFrameValid ? 1.0f : 0.0f);
    c.sunColor = With(view.sunColor, view.sunIntensity);
    c.horizon = With(view.horizon, view.fogDensity);
    c.zenith = With(view.zenith, view.stars);
    c.cloudDark = With(view.cloudDark, view.clouds);
    c.cloudGlow = With(view.cloudGlow, river.toHull ? 1.0f : 0.0f);
    c.screen = {static_cast<f32>(view.width), static_cast<f32>(view.height), 1.0f / static_cast<f32>(view.width),
                1.0f / static_cast<f32>(view.height)};
    c.trailBounds = {1e9f, 1e9f, -1e9f, -1e9f};
    constexpr f32 kReach = 5.5f; // the widest wake
    for (size_t i = 0; i < std::min<size_t>(river.trail.size(), kTrailPoints); ++i) {
        const XMFLOAT4& p = river.trail[i];
        c.trail[i] = {p.x - eye.x, p.y - eye.z, p.z, p.w};
        XMFLOAT4& b = c.trailBounds;
        b = {std::min(b.x, c.trail[i].x - kReach), std::min(b.y, c.trail[i].y - kReach), std::max(b.z, c.trail[i].x + kReach),
             std::max(b.w, c.trail[i].y + kReach)};
    }
    std::memcpy(alloc->cpu, &c, sizeof(c));

    cmd->SetGraphicsRootSignature(m_rootSignature.Get());
    cmd->SetPipelineState(m_pipeline.Get());
    cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    cmd->SetGraphicsRootConstantBufferView(0, alloc->gpu);
    cmd->SetGraphicsRootDescriptorTable(1, view.lastFrame);
    cmd->SetGraphicsRootDescriptorTable(2, view.depth);
    cmd->DrawInstanced(6, 1, 0, 0);
}

} // namespace nova
