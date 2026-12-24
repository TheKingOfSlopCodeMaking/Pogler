#pragma once

#include <array>
#include <deque>
#include <future>
#include <memory>
#include <optional>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

#include "Core/Error.h"
#include "Core/RangeAllocator.h"
#include "Core/Types.h"
#include "Renderer/DX12/D3D12Common.h"
#include "Renderer/ObjectTransform.h"
#include "Voxel/ChunkMesher.h"

namespace nova {

namespace dx12 {
class UploadRing;
}

struct RayTracingStats {
    u32 blasCount = 0;
    u32 pendingBuilds = 0;
    u32 buildsThisFrame = 0;
    u64 blasBytes = 0;     // acceleration structure memory in use
    u64 blasReserved = 0;  // pool pages
    u64 blasReservedPeak = 0;
    u64 compactions = 0;      // BLAS compacted so far
    u64 bytesSavedByCompaction = 0;
};

// DXR acceleration structures for the voxel scene (inline ray tracing from pixel shaders).
//
// - One bottom-level structure (BLAS) per chunk mesh (world chunks and debris pieces), built from
//   the mesh's quads: positions are unpacked on the CPU into half floats in the upload ring (exact:
//   corners are integers 0..32), indices come from a quad index buffer in an upload heap. BLAS
//   memory is suballocated from 8 MiB pages (empty ones are released); scratch memory is bumped per frame, which limits the
//   builds per frame (the rest wait). Replaced or removed structures are freed after the GPU
//   passes the release fence.
// - Compaction: BLAS are built with ALLOW_COMPACTION and report their compacted size (post-build
//   info, copied to a readback buffer). Once the build's frame has finished on the GPU, the BLAS
//   is copied into a right-sized allocation (COMPACT mode) and the original freed: typically
//   about half the memory.
// - Two top-level structures (TLAS), both relative to an anchor point: one over the world's chunks,
//   rebuilt only when one of them changes, and a small one over everything that moves, rebuilt every
//   frame. Each is double-buffered: a structure is overwritten two rebuilds later at the earliest,
//   when the frames that traced it have finished.
class RayTracingScene {
public:
    // Creating a page takes the driver milliseconds, so the next one is made ahead, on another thread.
    void PrepareSparePage();
    std::future<dx12::ComPtr<ID3D12Resource>> m_sparePage;

    static constexpr u32 kFramesInFlight = 2;

    static Result<std::unique_ptr<RayTracingScene>> Create(ID3D12Device* device);

    // Queues (or re-queues) a BLAS build for a mesh.
    void QueueBuild(MeshKey key, std::vector<voxel::ChunkVertex>&& vertices);
    void Remove(MeshKey key, u64 releaseFence);
    void ReleaseCompleted(u64 completedFenceValue);

    // Records queued BLAS builds within this frame's scratch budget. Structures they replace are
    // freed once the GPU passes `releaseFence` (this frame's fence).
    void RecordBuilds(ID3D12GraphicsCommandList4* cmd, dx12::UploadRing& ring, u64 releaseFence);
    [[nodiscard]] D3D12_GPU_VIRTUAL_ADDRESS BlasAddress(MeshKey key) const;

    // Changes whenever a BLAS of the world is built, moved or removed.
    [[nodiscard]] u64 WorldRevision() const { return m_worldRevision; }
    // Meshes whose BlasAddress() changed since the last call.
    [[nodiscard]] std::vector<MeshKey> TakeChanged() { return std::exchange(m_changed, {}); }

    enum class TopLevelKind : u8 { World, Moving };
    // Records a TLAS build over the instance descriptions at `instances` (on the GPU, readable by
    // shaders); returns its address (0 on failure). At most once per frame and kind.
    D3D12_GPU_VIRTUAL_ADDRESS RecordTopLevel(ID3D12GraphicsCommandList4* cmd, TopLevelKind kind,
                                             D3D12_GPU_VIRTUAL_ADDRESS instances, u32 count, u64 releaseFence);

    [[nodiscard]] const RayTracingStats& Stats() const { return m_stats; }

private:
    struct Blas {
        u32 page = 0;
        u64 offset = 0;
        u64 size = 0;
        D3D12_GPU_VIRTUAL_ADDRESS address = 0;
    };
    struct Page {
        dx12::ComPtr<ID3D12Resource> buffer; // null: released, the slot can be reused
        RangeAllocator ranges;
    };
    struct PendingFree {
        u64 fence;
        Blas blas;
    };
    // One frame's builds waiting for their compacted sizes.
    struct CompactionBatch {
        u64 fence = 0;
        u32 region = 0; // slot range in the post-build / readback buffers
        std::vector<std::pair<MeshKey, Blas>> builds;
    };
    struct CompactionRequest {
        MeshKey key;
        Blas source;
        u64 compactedSize = 0;
    };
    struct TopLevel {
        dx12::ComPtr<ID3D12Resource> result;
        dx12::ComPtr<ID3D12Resource> scratch;
        u64 resultSize = 0;
        u64 scratchSize = 0;
    };

    RayTracingScene() = default;
    std::optional<Blas> AllocateBlas(u64 size);
    void FreeBlas(const Blas& blas, u64 fence);
    void ReleaseEmptyPages();
    Result<dx12::ComPtr<ID3D12Resource>> CreateBuffer(u64 size, D3D12_HEAP_TYPE heap, D3D12_RESOURCE_STATES state,
                                                      D3D12_RESOURCE_FLAGS flags, const wchar_t* name) const;

    dx12::ComPtr<ID3D12Device5> m_device;
    dx12::ComPtr<ID3D12Resource> m_quadIndices; // upload heap, GENERIC_READ
    dx12::ComPtr<ID3D12Resource> m_scratch;     // per-frame bump allocation for BLAS builds
    std::vector<Page> m_pages;
    std::unordered_map<MeshKey, Blas, MeshKeyHash> m_blas;
    std::unordered_map<MeshKey, std::vector<voxel::ChunkVertex>, MeshKeyHash> m_pending;
    std::deque<MeshKey> m_pendingOrder;
    std::deque<PendingFree> m_pendingFrees;
    std::array<std::array<TopLevel, kFramesInFlight>, 2> m_topLevel; // per kind
    std::array<u32, 2> m_topLevelBuilds{};
    u64 m_worldRevision = 0;
    std::vector<MeshKey> m_changed;
    std::deque<std::pair<u64, dx12::ComPtr<ID3D12Resource>>> m_retiredBuffers; // grown TLAS buffers
    RayTracingStats m_stats;
    dx12::ComPtr<ID3D12Resource> m_postbuild; // default heap, UNORDERED_ACCESS: compacted sizes
    dx12::ComPtr<ID3D12Resource> m_postbuildReadback;
    std::deque<CompactionBatch> m_batches;
    u32 m_nextRegion = 0;
    std::deque<CompactionRequest> m_compactions;
};

} // namespace nova
