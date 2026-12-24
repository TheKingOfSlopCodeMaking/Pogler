#include "Renderer/OverlayPass.h"

#include <algorithm>

#include "Renderer/DX12/ShaderBytecode.h"

namespace nova {
namespace {

struct OverlayConstants {
    f32 invViewport[2];
    f32 armLength;
    f32 thickness;
    f32 color[4];
};
static_assert(sizeof(OverlayConstants) == 8 * sizeof(u32), "must match OVERLAY_ROOT_SIGNATURE");

} // namespace

Result<std::unique_ptr<OverlayPass>> OverlayPass::Create(ID3D12Device* device,
                                                          const std::filesystem::path& shaderDirectory,
                                                          DXGI_FORMAT renderTargetFormat, DXGI_FORMAT depthFormat) {
    auto vs = dx12::ShaderBytecode::LoadFromFile(shaderDirectory / "Overlay.vs.cso");
    if (!vs) {
        return std::unexpected(vs.error());
    }
    auto ps = dx12::ShaderBytecode::LoadFromFile(shaderDirectory / "Overlay.ps.cso");
    if (!ps) {
        return std::unexpected(ps.error());
    }

    auto pass = std::unique_ptr<OverlayPass>(new OverlayPass());
    NOVA_HR_TRY(device->CreateRootSignature(0, vs->Data(), vs->Size(), IID_PPV_ARGS(&pass->m_rootSignature)));
    dx12::SetDebugName(pass->m_rootSignature.Get(), L"Overlay RootSignature");

    D3D12_GRAPHICS_PIPELINE_STATE_DESC pso{};
    pso.pRootSignature = pass->m_rootSignature.Get();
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
    pso.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    pso.DepthStencilState = CD3DX12_DEPTH_STENCIL_DESC(D3D12_DEFAULT);
    pso.DepthStencilState.DepthEnable = FALSE;
    pso.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    pso.NumRenderTargets = 1;
    pso.RTVFormats[0] = renderTargetFormat;
    pso.DSVFormat = depthFormat; // depth stays bound but unused
    pso.SampleDesc = {1, 0};
    NOVA_HR_TRY(device->CreateGraphicsPipelineState(&pso, IID_PPV_ARGS(&pass->m_pipeline)));
    dx12::SetDebugName(pass->m_pipeline.Get(), L"Overlay PSO");
    return pass;
}

void OverlayPass::RecordCrosshair(ID3D12GraphicsCommandList* cmd, u32 viewportWidth, u32 viewportHeight) const {
    if (viewportWidth == 0 || viewportHeight == 0) {
        return;
    }
    // Scale with resolution: 1080p -> 9 px arms, 2 px thick.
    const f32 scale = std::max(1.0f, static_cast<f32>(viewportHeight) / 1080.0f);
    const OverlayConstants constants{{1.0f / static_cast<f32>(viewportWidth), 1.0f / static_cast<f32>(viewportHeight)},
                                     9.0f * scale,
                                     2.0f * scale,
                                     {1.0f, 1.0f, 1.0f, 0.85f}};
    cmd->SetGraphicsRootSignature(m_rootSignature.Get());
    cmd->SetPipelineState(m_pipeline.Get());
    cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    cmd->SetGraphicsRoot32BitConstants(0, sizeof(constants) / sizeof(u32), &constants, 0);
    cmd->DrawInstanced(12, 1, 0, 0);
}

} // namespace nova
