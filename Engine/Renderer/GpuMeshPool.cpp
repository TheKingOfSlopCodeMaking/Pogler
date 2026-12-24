#include "Renderer/GpuMeshPool.h"

#include <format>

#include "Core/Log.h"

namespace nova {

Result<std::unique_ptr<GpuMeshPool>> GpuMeshPool::Create(ID3D12Device* device, u64 pageSize) {
    NOVA_ASSERT(device);
    if (pageSize < 64 * 1024) {
        return MakeError("GpuMeshPool page size must be at least 64 KiB");
    }
    return std::unique_ptr<GpuMeshPool>(new GpuMeshPool(device, pageSize));
}

void GpuMeshPool::AddPage() {
    PageEntry page{nullptr, RangeAllocator(m_pageSize)};
    const CD3DX12_HEAP_PROPERTIES heap(D3D12_HEAP_TYPE_DEFAULT);
    const CD3DX12_RESOURCE_DESC desc = CD3DX12_RESOURCE_DESC::Buffer(m_pageSize);
    NOVA_HR_VERIFY(m_device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COMMON,
                                                     nullptr, IID_PPV_ARGS(&page.buffer)));
    dx12::SetDebugName(page.buffer.Get(), std::format(L"Mesh Pool Page {}", m_pages.size()));
    m_pages.push_back(std::move(page));
    NOVA_LOG_DEBUG("Mesh pool: page {} created ({} MiB)", m_pages.size() - 1, m_pageSize / (1024 * 1024));
}

std::optional<GpuMeshPool::Allocation> GpuMeshPool::Allocate(u64 size) {
    if (size == 0 || size > m_pageSize) {
        return std::nullopt;
    }
    for (u32 i = 0; i < m_pages.size(); ++i) {
        if (const auto offset = m_pages[i].ranges.Allocate(size, kAlignment)) {
            return Allocation{i, *offset, size};
        }
    }
    AddPage();
    const u32 index = static_cast<u32>(m_pages.size() - 1);
    const auto offset = m_pages[index].ranges.Allocate(size, kAlignment);
    NOVA_VERIFY(offset.has_value(), "a fresh mesh pool page must fit any allocation up to the page size");
    return Allocation{index, *offset, size};
}

void GpuMeshPool::FreeDeferred(const Allocation& allocation, u64 fenceValue) {
    NOVA_ASSERT(allocation.page < m_pages.size());
    m_pendingFrees.push_back({fenceValue, allocation});
}

void GpuMeshPool::ReleaseCompleted(u64 completedFenceValue) {
    while (!m_pendingFrees.empty() && m_pendingFrees.front().fenceValue <= completedFenceValue) {
        const Allocation& a = m_pendingFrees.front().allocation;
        m_pages[a.page].ranges.Free(a.offset, a.size);
        m_pendingFrees.pop_front();
    }
}

u64 GpuMeshPool::BytesAllocated() const {
    u64 total = 0;
    for (const PageEntry& page : m_pages) {
        total += page.ranges.BytesAllocated();
    }
    return total;
}

} // namespace nova
