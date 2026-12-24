#pragma once

#include <array>
#include <filesystem>
#include <memory>
#include <optional>
#include <vector>

#include <DirectXMath.h>

#include "Core/Error.h"
#include "Core/Types.h"
#include "Renderer/DX12/D3D12Common.h"

namespace nova {

namespace dx12 {
class UploadRing;
}

// A river or lake to draw: a flat rectangle at a fixed height (world meters).
struct RiverLook {
    f32 minX = 0.0f, minZ = 0.0f, maxX = 0.0f, maxZ = 0.0f;
    f32 level = 0.0f;
    // Keeps the water out of a boat: world space (relative to the camera) -> the hull's box, x -1..1
    // across, y 0..1 from keel to rim, z -1..1 from stern to bow. Row-vector convention.
    std::optional<DirectX::XMFLOAT4X4> toHull;
    // Foam behind the boat, newest first: x, z (world, meters), age 0..1, strength 0..1.
    std::vector<DirectX::XMFLOAT4> trail;
};

// Draws the river after the opaque voxels: animated waves, the mirrored screen and sky (River.hlsl).
class RiverRenderer {
public:
    static constexpr u32 kTrailPoints = 48; // TRAIL_POINTS in River.hlsl

    struct View {
        DirectX::XMFLOAT4X4 viewProjection{};     // camera-relative, jittered
        DirectX::XMFLOAT4X4 prevViewProjection{}; // last frame's, relative to its camera
        DirectX::XMFLOAT3 cameraPosition{};
        DirectX::XMFLOAT3 cameraDelta{};
        DirectX::XMFLOAT3 sunDirection{}; // normalized, light travel
        DirectX::XMFLOAT3 sunColor{};
        f32 sunIntensity = 0.0f;
        DirectX::XMFLOAT3 horizon{};
        DirectX::XMFLOAT3 zenith{};
        f32 stars = 0.0f;
        f32 fogDensity = 0.0f;
        DirectX::XMFLOAT3 cloudDark{};
        DirectX::XMFLOAT3 cloudGlow{};
        f32 clouds = 0.0f;
        f32 timeSeconds = 0.0f;
        u32 width = 0, height = 0;
        bool lastFrameValid = false;
        D3D12_GPU_DESCRIPTOR_HANDLE lastFrame{}; // the last finished HDR frame
        D3D12_GPU_DESCRIPTOR_HANDLE depth{};     // of the opaque scene
    };

    static Result<std::unique_ptr<RiverRenderer>> Create(ID3D12Device* device, const std::filesystem::path& shaderDirectory,
                                                         DXGI_FORMAT renderTargetFormat, DXGI_FORMAT depthFormat);
    void Record(ID3D12GraphicsCommandList* cmd, dx12::UploadRing& ring, const RiverLook& river, const View& view) const;

private:
    RiverRenderer() = default;
    dx12::ComPtr<ID3D12RootSignature> m_rootSignature;
    dx12::ComPtr<ID3D12PipelineState> m_pipeline;
};

} // namespace nova
