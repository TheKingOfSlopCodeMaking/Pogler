#include "Renderer/ChunkCuller.h"

#include <algorithm>
#include <cstring>

#include "Core/Log.h"
#include "Renderer/DX12/ShaderBytecode.h"
#include "Renderer/DX12/UploadRing.h"
#include "Voxel/VoxelConstants.h"

using namespace DirectX;

namespace nova {
namespace {

// Root parameter slots; match CULL_ROOT_SIGNATURE in ChunkCull.hlsl.
constexpr UINT kRootConstants = 0;
constexpr UINT kRootPyramid = 1;
constexpr UINT kRootMeshes = 2;
constexpr UINT kRootObjects = 3;
constexpr UINT kRootDepth = 4;
constexpr UINT kRootVisible = 5;
constexpr UINT kRootPyramidData = 6;
constexpr UINT kRootCounts = 7;
constexpr UINT kRootCommandsA = 8;
constexpr UINT kRootCommandsB = 9;

struct CullConstantsGpu {
    XMFLOAT4X4 viewProjection; // transposed for HLSL column-major packing
    f32 voxelSize;
    u32 meshCount;
    u32 maxCommands;
    u32 levelCount;
    f32 screenSize[2];
    f32 padding[2];
    std::array<std::array<u32, 4>, 14> levels;
};
static_assert(sizeof(CullConstantsGpu) == 96 + 14 * 16);

} // namespace

Result<std::unique_ptr<ChunkCuller>> ChunkCuller::Create(ID3D12Device* device, const std::filesystem::path& shaderDirectory) {
    auto first = dx12::ShaderBytecode::LoadFromFile(shaderDirectory / "ChunkCullFirst.cs.cso");
    auto second = dx12::ShaderBytecode::LoadFromFile(shaderDirectory / "ChunkCullSecond.cs.cso");
    auto pyramid = dx12::ShaderBytecode::LoadFromFile(shaderDirectory / "ChunkCullPyramid.cs.cso");
    for (const auto* shader : {&first, &second, &pyramid}) {
        if (!*shader) {
            return std::unexpected(shader->error());
        }
    }
    auto culler = std::unique_ptr<ChunkCuller>(new ChunkCuller());
    culler->m_device = device;
    NOVA_HR_TRY(device->CreateRootSignature(0, first->Data(), first->Size(), IID_PPV_ARGS(&culler->m_rootSignature)));
    D3D12_COMPUTE_PIPELINE_STATE_DESC pso{};
    pso.pRootSignature = culler->m_rootSignature.Get();
    pso.CS = first->Get();
    NOVA_HR_TRY(device->CreateComputePipelineState(&pso, IID_PPV_ARGS(&culler->m_firstPipeline)));
    pso.CS = second->Get();
    NOVA_HR_TRY(device->CreateComputePipelineState(&pso, IID_PPV_ARGS(&culler->m_secondPipeline)));
    pso.CS = pyramid->Get();
    NOVA_HR_TRY(device->CreateComputePipelineState(&pso, IID_PPV_ARGS(&culler->m_pyramidPipeline)));

    const CD3DX12_HEAP_PROPERTIES defaultHeap(D3D12_HEAP_TYPE_DEFAULT);
    const CD3DX12_RESOURCE_DESC counts =
        CD3DX12_RESOURCE_DESC::Buffer(kCountWords * sizeof(u32), D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    NOVA_HR_TRY(device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &counts, D3D12_RESOURCE_STATE_COMMON, nullptr,
                                                IID_PPV_ARGS(&culler->m_counts)));
    dx12::SetDebugName(culler->m_counts.Get(), L"Cull Counts");
    const CD3DX12_HEAP_PROPERTIES readbackHeap(D3D12_HEAP_TYPE_READBACK);
    const CD3DX12_RESOURCE_DESC readback = CD3DX12_RESOURCE_DESC::Buffer(u64{kFrames} * kCountWords * sizeof(u32));
    NOVA_HR_TRY(device->CreateCommittedResource(&readbackHeap, D3D12_HEAP_FLAG_NONE, &readback, D3D12_RESOURCE_STATE_COPY_DEST,
                                                nullptr, IID_PPV_ARGS(&culler->m_readback)));
    dx12::SetDebugName(culler->m_readback.Get(), L"Cull Counts Readback");
    return culler;
}

Result<void> ChunkCuller::Reserve(const Input& input) {
    std::erase_if(m_retired, [&](const auto& old) { return old.first <= input.completedFence; });
    const auto create = [&](dx12::ComPtr<ID3D12Resource>& out, u64 bytes, const wchar_t* name) -> Result<void> {
        if (out) {
            m_retired.emplace_back(input.releaseFence, std::move(out));
        }
        const CD3DX12_HEAP_PROPERTIES heap(D3D12_HEAP_TYPE_DEFAULT);
        const CD3DX12_RESOURCE_DESC desc = CD3DX12_RESOURCE_DESC::Buffer(bytes, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        // New buffers are zero: nothing was visible yet.
        NOVA_HR_TRY(m_device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COMMON, nullptr,
                                                      IID_PPV_ARGS(&out)));
        dx12::SetDebugName(out.Get(), name);
        return {};
    };
    if (m_meshCapacity < input.meshCount) {
        const u32 capacity = std::max(32'768u, input.meshCount + input.meshCount / 2);
        m_meshCapacity = 0;
        for (const auto& [buffer, name] : {std::pair{std::ref(m_first), L"Cull Commands First"}, std::pair{std::ref(m_all), L"Cull Commands All"},
                                           std::pair{std::ref(m_rest), L"Cull Commands Rest"}}) {
            if (auto made = create(buffer, u64{capacity} * kMaxCommandsPerMesh * kCommandBytes, name); !made) {
                return made;
            }
        }
        if (auto made = create(m_visible, u64{capacity} * sizeof(u32), L"Cull Visible"); !made) {
            return made;
        }
        m_meshCapacity = capacity;
        m_maxCommands = capacity * kMaxCommandsPerMesh;
    }
    if (m_width != input.width || m_height != input.height) {
        m_width = m_height = 0;
        m_levelCount = 0;
        u32 offset = 0;
        // Level n holds, for pixel p, the farthest depth of its block at p >> n: sizes are rounded up.
        for (u32 w = input.width, h = input.height; m_levelCount < kMaxLevels && (w > 1 || h > 1);) {
            w = (w + 1) / 2;
            h = (h + 1) / 2;
            m_levels[m_levelCount++] = {offset, w, h, 0};
            offset += w * h;
        }
        if (auto made = create(m_pyramid, u64{std::max(offset, 1u)} * sizeof(f32), L"Cull Depth Pyramid"); !made) {
            return made;
        }
        m_width = input.width;
        m_height = input.height;
    }
    return {};
}

void ChunkCuller::Bind(ID3D12GraphicsCommandList* cmd, ID3D12Resource* commandsA, ID3D12Resource* commandsB) {
    cmd->SetComputeRootSignature(m_rootSignature.Get());
    cmd->SetComputeRootConstantBufferView(kRootConstants, m_constants);
    cmd->SetComputeRootShaderResourceView(kRootMeshes, m_input.meshes);
    cmd->SetComputeRootShaderResourceView(kRootObjects, m_input.objects);
    cmd->SetComputeRootUnorderedAccessView(kRootVisible, m_visible->GetGPUVirtualAddress());
    cmd->SetComputeRootUnorderedAccessView(kRootPyramidData, m_pyramid->GetGPUVirtualAddress());
    cmd->SetComputeRootUnorderedAccessView(kRootCounts, m_counts->GetGPUVirtualAddress());
    cmd->SetComputeRootUnorderedAccessView(kRootCommandsA, commandsA->GetGPUVirtualAddress());
    cmd->SetComputeRootUnorderedAccessView(kRootCommandsB, commandsB->GetGPUVirtualAddress());
}

bool ChunkCuller::RecordFirst(ID3D12GraphicsCommandList* cmd, dx12::UploadRing& ring, const Input& input) {
    if (auto reserved = Reserve(input); !reserved) {
        NOVA_LOG_WARN("Cannot cull chunks: {}", reserved.error().message);
        return false;
    }
    m_input = input;
    const u32 slot = input.frameSlot % kFrames;
    if (m_written[slot]) {
        const D3D12_RANGE range{slot * kCountWords * sizeof(u32), (slot + 1) * kCountWords * sizeof(u32)};
        void* data = nullptr;
        if (SUCCEEDED(m_readback->Map(0, &range, &data))) {
            const u32* words = static_cast<const u32*>(data) + slot * kCountWords;
            m_stats = {words[3], words[4], words[5], words[6]};
            const D3D12_RANGE nothing{0, 0};
            m_readback->Unmap(0, &nothing);
        }
        m_written[slot] = false;
    }

    const auto constants = ring.Allocate(sizeof(CullConstantsGpu), D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT);
    const auto zeros = ring.Allocate(kCountWords * sizeof(u32), 16);
    if (!constants || !zeros) {
        NOVA_LOG_WARN("Upload ring exhausted; skipping chunk drawing this frame");
        return false;
    }
    CullConstantsGpu c{};
    XMStoreFloat4x4(&c.viewProjection, XMMatrixTranspose(XMLoadFloat4x4(&input.viewProjection)));
    c.voxelSize = voxel::kDefaultVoxelSize;
    c.meshCount = input.meshCount;
    c.maxCommands = m_maxCommands;
    c.levelCount = m_levelCount;
    c.screenSize[0] = static_cast<f32>(input.width);
    c.screenSize[1] = static_cast<f32>(input.height);
    c.levels = m_levels;
    std::memcpy(constants->cpu, &c, sizeof(c));
    m_constants = constants->gpu;
    std::memset(zeros->cpu, 0, kCountWords * sizeof(u32));

    // All buffers are in COMMON here (they decay at the end of a submission) and are promoted by use.
    cmd->CopyBufferRegion(m_counts.Get(), 0, zeros->resource, zeros->offset, kCountWords * sizeof(u32));
    const auto toWrite = CD3DX12_RESOURCE_BARRIER::Transition(m_counts.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
                                                              D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    cmd->ResourceBarrier(1, &toWrite);
    Bind(cmd, m_first.Get(), m_rest.Get());
    cmd->SetPipelineState(m_firstPipeline.Get());
    cmd->Dispatch((input.meshCount + 63) / 64, 1, 1);
    const D3D12_RESOURCE_BARRIER toDraw[] = {
        CD3DX12_RESOURCE_BARRIER::Transition(m_first.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                             D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT),
        CD3DX12_RESOURCE_BARRIER::Transition(m_counts.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                             D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT)};
    cmd->ResourceBarrier(static_cast<UINT>(std::size(toDraw)), toDraw);
    return true;
}

void ChunkCuller::RecordSecond(ID3D12GraphicsCommandList* cmd, D3D12_GPU_DESCRIPTOR_HANDLE depthSrv) {
    const D3D12_RESOURCE_BARRIER toWrite[] = {
        CD3DX12_RESOURCE_BARRIER::Transition(m_counts.Get(), D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT,
                                             D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
        CD3DX12_RESOURCE_BARRIER::UAV(m_visible.Get())};
    cmd->ResourceBarrier(static_cast<UINT>(std::size(toWrite)), toWrite);
    Bind(cmd, m_all.Get(), m_rest.Get());
    cmd->SetComputeRootDescriptorTable(kRootDepth, depthSrv);

    cmd->SetPipelineState(m_pyramidPipeline.Get());
    const auto pyramidDone = CD3DX12_RESOURCE_BARRIER::UAV(m_pyramid.Get());
    for (u32 i = 0; i < m_levelCount; ++i) {
        const std::array<u32, 4> source = i == 0 ? std::array<u32, 4>{0, m_width, m_height, 1} : m_levels[i - 1];
        const std::array<u32, 4>& target = m_levels[i];
        const std::array<u32, 8> words{source[0], source[1], source[2], source[3], target[0], target[1], target[2], 0};
        cmd->SetComputeRoot32BitConstants(kRootPyramid, static_cast<UINT>(words.size()), words.data(), 0);
        cmd->Dispatch((target[1] + 7) / 8, (target[2] + 7) / 8, 1);
        cmd->ResourceBarrier(1, &pyramidDone);
    }

    cmd->SetPipelineState(m_secondPipeline.Get());
    cmd->Dispatch((m_input.meshCount + 63) / 64, 1, 1);
    constexpr D3D12_RESOURCE_STATES kUse = D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT;
    const D3D12_RESOURCE_BARRIER toDraw[] = {
        CD3DX12_RESOURCE_BARRIER::Transition(m_all.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, kUse),
        CD3DX12_RESOURCE_BARRIER::Transition(m_rest.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, kUse),
        CD3DX12_RESOURCE_BARRIER::Transition(m_counts.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                             kUse | D3D12_RESOURCE_STATE_COPY_SOURCE)};
    cmd->ResourceBarrier(static_cast<UINT>(std::size(toDraw)), toDraw);
    const u32 slot = m_input.frameSlot % kFrames;
    cmd->CopyBufferRegion(m_readback.Get(), slot * kCountWords * sizeof(u32), m_counts.Get(), 0, kCountWords * sizeof(u32));
    m_written[slot] = true;
}

} // namespace nova
