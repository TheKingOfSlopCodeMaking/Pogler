#include "Renderer/WaterRenderer.h"

#include <algorithm>
#include <cstring>

#include "Core/Log.h"
#include "Graphics/Frustum.h"
#include "Renderer/DX12/ShaderBytecode.h"
#include "Renderer/DX12/UploadRing.h"
#include "Voxel/VoxelConstants.h"

using namespace DirectX;

namespace nova {
namespace {

constexpr UINT kRootFrameConstants = 0; // CBV b0
constexpr UINT kRootChunkConstants = 1; // 8 root constants, b1
constexpr u64 kPoolPageBytes = 8ull * 1024 * 1024;

// Matches FrameConstants in Water.hlsl.
struct FrameConstantsGpu {
    XMFLOAT4X4 viewProjection;
    XMFLOAT3 sunDirection;
    f32 timeSeconds;
    XMFLOAT3 skyColor;
    f32 fogDensity;
    f32 voxelSize;
    XMFLOAT3 sunLight; // color * brightness
};

struct WaterChunkConstantsGpu {
    XMFLOAT3 offset;
    f32 padding;
    i32 originVoxels[3];
    i32 padding2;
};
static_assert(sizeof(WaterChunkConstantsGpu) == 8 * sizeof(u32));

} // namespace

Result<std::unique_ptr<WaterRenderer>> WaterRenderer::Create(ID3D12Device* device,
                                                              const std::filesystem::path& shaderDirectory,
                                                              DXGI_FORMAT renderTargetFormat, DXGI_FORMAT depthFormat) {
    auto vs = dx12::ShaderBytecode::LoadFromFile(shaderDirectory / "Water.vs.cso");
    if (!vs) {
        return std::unexpected(vs.error());
    }
    auto ps = dx12::ShaderBytecode::LoadFromFile(shaderDirectory / "Water.ps.cso");
    if (!ps) {
        return std::unexpected(ps.error());
    }
    auto renderer = std::unique_ptr<WaterRenderer>(new WaterRenderer());
    NOVA_HR_TRY(device->CreateRootSignature(0, vs->Data(), vs->Size(), IID_PPV_ARGS(&renderer->m_rootSignature)));
    dx12::SetDebugName(renderer->m_rootSignature.Get(), L"Water RootSignature");

    const D3D12_INPUT_ELEMENT_DESC inputLayout[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
        {"FACE", 0, DXGI_FORMAT_R32_UINT, 0, 12, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
    };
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
    pso.InputLayout = {inputLayout, static_cast<UINT>(std::size(inputLayout))};
    pso.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    pso.NumRenderTargets = 1;
    pso.RTVFormats[0] = renderTargetFormat;
    pso.DSVFormat = depthFormat;
    pso.SampleDesc = {1, 0};
    NOVA_HR_TRY(device->CreateGraphicsPipelineState(&pso, IID_PPV_ARGS(&renderer->m_pipeline)));
    dx12::SetDebugName(renderer->m_pipeline.Get(), L"Water PSO");

    auto pool = GpuMeshPool::Create(device, kPoolPageBytes);
    if (!pool) {
        return std::unexpected(pool.error());
    }
    renderer->m_pool = std::move(*pool);
    return renderer;
}

void WaterRenderer::QueueUpload(voxel::ChunkCoord coord, water::WaterMeshData&& mesh) {
    const auto [it, inserted] = m_pending.insert_or_assign(coord, std::move(mesh));
    if (inserted) {
        m_pendingOrder.push_back(coord);
    }
}

void WaterRenderer::Remove(voxel::ChunkCoord coord, u64 releaseFence) {
    m_pending.erase(coord);
    if (const auto it = m_meshes.find(coord); it != m_meshes.end()) {
        m_pool->FreeDeferred(it->second.allocation, releaseFence);
        m_meshes.erase(it);
    }
}

void WaterRenderer::ReleaseCompleted(u64 completedFenceValue) {
    m_pool->ReleaseCompleted(completedFenceValue);
}

void WaterRenderer::ProcessUploads(ID3D12GraphicsCommandList* cmd, dx12::UploadRing& ring, u64 byteBudget,
                                   u64 releaseFence) {
    u64 uploaded = 0;
    std::vector<u32> touchedPages;
    while (!m_pendingOrder.empty()) {
        const voxel::ChunkCoord coord = m_pendingOrder.front();
        const auto pendingIt = m_pending.find(coord);
        if (pendingIt == m_pending.end()) {
            m_pendingOrder.pop_front();
            continue;
        }
        const water::WaterMeshData& mesh = pendingIt->second;
        const u64 bytes = mesh.vertices.size() * sizeof(water::WaterVertex);
        if (bytes == 0) {
            Remove(coord, releaseFence);
            m_pendingOrder.pop_front();
            continue;
        }
        if (uploaded > 0 && uploaded + bytes > byteBudget) {
            break;
        }
        const auto staging = ring.AllocateBulk(bytes, 16);
        if (!staging) {
            break;
        }
        const auto allocation = m_pool->Allocate(bytes);
        NOVA_VERIFY(allocation.has_value(), "water mesh larger than a pool page");
        std::memcpy(staging->cpu, mesh.vertices.data(), bytes);
        cmd->CopyBufferRegion(m_pool->Page(allocation->page), allocation->offset, staging->resource, staging->offset, bytes);
        if (std::find(touchedPages.begin(), touchedPages.end(), allocation->page) == touchedPages.end()) {
            touchedPages.push_back(allocation->page);
        }
        if (const auto existing = m_meshes.find(coord); existing != m_meshes.end()) {
            m_pool->FreeDeferred(existing->second.allocation, releaseFence);
        }
        m_meshes.insert_or_assign(coord, GpuMesh{*allocation, mesh.QuadCount(), mesh.boundsMin, mesh.boundsMax});
        uploaded += bytes;
        m_pending.erase(pendingIt);
        m_pendingOrder.pop_front();
    }
    std::vector<D3D12_RESOURCE_BARRIER> barriers;
    for (const u32 page : touchedPages) {
        barriers.push_back(CD3DX12_RESOURCE_BARRIER::Transition(m_pool->Page(page), D3D12_RESOURCE_STATE_COPY_DEST,
                                                                D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER));
    }
    if (!barriers.empty()) {
        cmd->ResourceBarrier(static_cast<UINT>(barriers.size()), barriers.data());
    }
    m_stats.chunksResident = static_cast<u32>(m_meshes.size());
}

void WaterRenderer::Record(ID3D12GraphicsCommandList* cmd, dx12::UploadRing& ring, const ChunkDrawContext& context,
                           const D3D12_INDEX_BUFFER_VIEW& quadIndices) {
    m_stats.chunksDrawn = 0;
    m_stats.quadsDrawn = 0;
    if (m_meshes.empty()) {
        return;
    }
    const auto frameAlloc = ring.Allocate(sizeof(FrameConstantsGpu), D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT);
    if (!frameAlloc) {
        return;
    }
    FrameConstantsGpu frame{};
    XMStoreFloat4x4(&frame.viewProjection, XMMatrixTranspose(XMLoadFloat4x4(&context.viewProjectionCameraRelative)));
    XMStoreFloat3(&frame.sunDirection, XMVector3Normalize(XMLoadFloat3(&context.sunDirection)));
    frame.timeSeconds = context.timeSeconds;
    frame.skyColor = context.skyColor;
    frame.fogDensity = context.fogDensity;
    frame.voxelSize = voxel::kDefaultVoxelSize;
    XMStoreFloat3(&frame.sunLight, XMVectorScale(XMLoadFloat3(&context.sunColor), context.sunIntensity));
    std::memcpy(frameAlloc->cpu, &frame, sizeof(frame));

    const Frustum frustum = Frustum::FromViewProjection(XMLoadFloat4x4(&context.viewProjectionCameraRelative));
    const f64 vs = static_cast<f64>(voxel::kDefaultVoxelSize);
    struct Visible {
        const GpuMesh* mesh;
        voxel::ChunkCoord coord;
        XMFLOAT3 offset;
        f32 distanceSq;
    };
    std::vector<Visible> visible;
    for (const auto& [coord, mesh] : m_meshes) {
        const voxel::VoxelCoord o = voxel::ChunkOrigin(coord);
        const XMFLOAT3 offset{static_cast<f32>(o.x * vs - context.cameraPosition.x),
                              static_cast<f32>(o.y * vs - context.cameraPosition.y),
                              static_cast<f32>(o.z * vs - context.cameraPosition.z)};
        const f32 s = voxel::kDefaultVoxelSize;
        const Aabb box{{offset.x + mesh.boundsMin[0] * s, offset.y + mesh.boundsMin[1] * s, offset.z + mesh.boundsMin[2] * s},
                       {offset.x + mesh.boundsMax[0] * s, offset.y + mesh.boundsMax[1] * s, offset.z + mesh.boundsMax[2] * s}};
        if (!frustum.Intersects(box)) {
            continue;
        }
        const f32 cx = (box.min.x + box.max.x) * 0.5f, cy = (box.min.y + box.max.y) * 0.5f,
                  cz = (box.min.z + box.max.z) * 0.5f;
        visible.push_back({&mesh, coord, offset, cx * cx + cy * cy + cz * cz});
    }
    // Back to front, so overlapping transparent surfaces blend correctly.
    std::sort(visible.begin(), visible.end(), [](const Visible& a, const Visible& b) { return a.distanceSq > b.distanceSq; });

    cmd->SetGraphicsRootSignature(m_rootSignature.Get());
    cmd->SetPipelineState(m_pipeline.Get());
    cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    cmd->SetGraphicsRootConstantBufferView(kRootFrameConstants, frameAlloc->gpu);
    cmd->IASetIndexBuffer(&quadIndices);
    for (const Visible& v : visible) {
        const voxel::VoxelCoord o = voxel::ChunkOrigin(v.coord);
        const WaterChunkConstantsGpu constants{v.offset, 0.0f, {o.x, o.y, o.z}, 0};
        cmd->SetGraphicsRoot32BitConstants(kRootChunkConstants, 8, &constants, 0);
        const D3D12_VERTEX_BUFFER_VIEW vbv{m_pool->Address(v.mesh->allocation), static_cast<UINT>(v.mesh->allocation.size),
                                           sizeof(water::WaterVertex)};
        cmd->IASetVertexBuffers(0, 1, &vbv);
        cmd->DrawIndexedInstanced(v.mesh->quadCount * 6, 1, 0, 0, 0);
        ++m_stats.chunksDrawn;
        m_stats.quadsDrawn += v.mesh->quadCount;
    }
}

} // namespace nova
