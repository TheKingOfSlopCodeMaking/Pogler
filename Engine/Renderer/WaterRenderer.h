#pragma once

#include <deque>
#include <filesystem>
#include <memory>
#include <unordered_map>
#include <vector>

#include "Core/Error.h"
#include "Core/Types.h"
#include "Renderer/ChunkRenderer.h"
#include "Renderer/DX12/D3D12Common.h"
#include "Renderer/GpuMeshPool.h"
#include "Voxel/Coordinates.h"
#include "Water/WaterMesher.h"

namespace nova {

namespace dx12 {
class UploadRing;
}

struct WaterRenderStats {
    u32 chunksResident = 0;
    u32 chunksDrawn = 0;
    u64 quadsDrawn = 0;
};

// Draws water surfaces: transparent, after the opaque voxels, sorted back to front, with depth
// testing against the scene but no depth writes. Meshes live in their own GpuMeshPool and use
// the chunk renderer's shared quad index buffer.
class WaterRenderer {
public:
    static Result<std::unique_ptr<WaterRenderer>> Create(ID3D12Device* device, const std::filesystem::path& shaderDirectory,
                                                         DXGI_FORMAT renderTargetFormat, DXGI_FORMAT depthFormat);

    void QueueUpload(voxel::ChunkCoord coord, water::WaterMeshData&& mesh);
    void Remove(voxel::ChunkCoord coord, u64 releaseFence);
    void ReleaseCompleted(u64 completedFenceValue);
    void ProcessUploads(ID3D12GraphicsCommandList* cmd, dx12::UploadRing& ring, u64 byteBudget, u64 releaseFence);
    void Record(ID3D12GraphicsCommandList* cmd, dx12::UploadRing& ring, const ChunkDrawContext& context,
                const D3D12_INDEX_BUFFER_VIEW& quadIndices);

    [[nodiscard]] const WaterRenderStats& Stats() const { return m_stats; }

private:
    struct GpuMesh {
        GpuMeshPool::Allocation allocation;
        u32 quadCount = 0;
        std::array<f32, 3> boundsMin{};
        std::array<f32, 3> boundsMax{};
    };

    WaterRenderer() = default;

    dx12::ComPtr<ID3D12RootSignature> m_rootSignature;
    dx12::ComPtr<ID3D12PipelineState> m_pipeline;
    std::unique_ptr<GpuMeshPool> m_pool;
    std::unordered_map<voxel::ChunkCoord, GpuMesh, voxel::ChunkCoordHash> m_meshes;
    std::unordered_map<voxel::ChunkCoord, water::WaterMeshData, voxel::ChunkCoordHash> m_pending;
    std::deque<voxel::ChunkCoord> m_pendingOrder;
    WaterRenderStats m_stats;
};

} // namespace nova
