#pragma once

#include <filesystem>
#include <memory>

#include "Core/Error.h"
#include "Core/Types.h"
#include "Renderer/DX12/D3D12Common.h"

namespace nova {

// Screen-space overlay drawn after the scene: currently the aiming crosshair.
// (The in-engine editor UI arrives with Dear ImGui in Phase 8.)
class OverlayPass {
public:
    static Result<std::unique_ptr<OverlayPass>> Create(ID3D12Device* device, const std::filesystem::path& shaderDirectory,
                                                       DXGI_FORMAT renderTargetFormat, DXGI_FORMAT depthFormat);

    void RecordCrosshair(ID3D12GraphicsCommandList* cmd, u32 viewportWidth, u32 viewportHeight) const;

private:
    OverlayPass() = default;

    dx12::ComPtr<ID3D12RootSignature> m_rootSignature;
    dx12::ComPtr<ID3D12PipelineState> m_pipeline;
};

} // namespace nova
