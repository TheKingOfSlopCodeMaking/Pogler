#pragma once

#include <deque>
#include <memory>
#include <optional>
#include <vector>

#include "Core/RangeAllocator.h"
#include "Core/Types.h"
#include "Renderer/DX12/D3D12Common.h"

namespace nova {

// Suballocates mesh data from large DEFAULT-heap buffers ("pages") instead of creating one
// committed resource per mesh. Committed buffers occupy at least 64 KiB each, which wasted
// ~90% of VRAM for small chunk meshes; pages pack meshes tightly.
//
// Freed ranges may still be read by frames in flight, so Free() is always deferred until the
// GPU passes the given fence value (ReleaseCompleted).
//
// Resource states: pages are buffers, so they decay to COMMON after every ExecuteCommandLists.
// A copy implicitly promotes a page to COPY_DEST; the caller then transitions it explicitly
// to VERTEX_AND_CONSTANT_BUFFER before drawing (see ChunkRenderer::ProcessUploads).
class GpuMeshPool {
public:
    struct Allocation {
        u32 page = 0;
        u64 offset = 0;
        u64 size = 0;
    };

    static constexpr u64 kAlignment = 16;

    static Result<std::unique_ptr<GpuMeshPool>> Create(ID3D12Device* device, u64 pageSize);

    // Returns nullopt only if size exceeds the page size; creating a new page on demand is
    // fatal on failure (out of video memory).
    [[nodiscard]] std::optional<Allocation> Allocate(u64 size);
    void FreeDeferred(const Allocation& allocation, u64 fenceValue);
    void ReleaseCompleted(u64 completedFenceValue);

    [[nodiscard]] ID3D12Resource* Page(u32 index) const { return m_pages[index].buffer.Get(); }
    [[nodiscard]] D3D12_GPU_VIRTUAL_ADDRESS Address(const Allocation& allocation) const {
        return m_pages[allocation.page].buffer->GetGPUVirtualAddress() + allocation.offset;
    }

    [[nodiscard]] u32 PageCount() const { return static_cast<u32>(m_pages.size()); }
    [[nodiscard]] u64 PageSize() const { return m_pageSize; }
    [[nodiscard]] u64 BytesAllocated() const;
    [[nodiscard]] u64 BytesReserved() const { return m_pageSize * m_pages.size(); }

private:
    GpuMeshPool(ID3D12Device* device, u64 pageSize) : m_device(device), m_pageSize(pageSize) {}
    void AddPage();

    struct PageEntry {
        dx12::ComPtr<ID3D12Resource> buffer;
        RangeAllocator ranges;
    };
    struct PendingFree {
        u64 fenceValue;
        Allocation allocation;
    };

    ID3D12Device* m_device;
    u64 m_pageSize;
    std::vector<PageEntry> m_pages;
    std::deque<PendingFree> m_pendingFrees;
};

} // namespace nova
