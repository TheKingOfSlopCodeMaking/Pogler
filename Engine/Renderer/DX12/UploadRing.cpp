#include "Renderer/DX12/UploadRing.h"

namespace nova::dx12 {
namespace {

constexpr u64 kGranularity = 64 * 1024;

constexpr u64 AlignUp(u64 value, u64 alignment) {
    return (value + alignment - 1) & ~(alignment - 1);
}

} // namespace

Result<std::unique_ptr<UploadRing>> UploadRing::Create(ID3D12Device* device, u64 capacity, std::wstring_view name) {
    NOVA_ASSERT(device);
    if (capacity == 0) {
        return MakeError("UploadRing capacity must be greater than zero");
    }
    auto ring = std::unique_ptr<UploadRing>(new UploadRing());
    ring->m_capacity = AlignUp(capacity, kGranularity);

    const CD3DX12_HEAP_PROPERTIES heap(D3D12_HEAP_TYPE_UPLOAD);
    const CD3DX12_RESOURCE_DESC desc = CD3DX12_RESOURCE_DESC::Buffer(ring->m_capacity);
    NOVA_HR_TRY(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_GENERIC_READ,
                                                nullptr, IID_PPV_ARGS(&ring->m_buffer)));
    SetDebugName(ring->m_buffer.Get(), name);

    // Upload heaps stay mapped for their whole lifetime; the CPU never reads them.
    const D3D12_RANGE noRead{0, 0};
    void* mapped = nullptr;
    NOVA_HR_TRY(ring->m_buffer->Map(0, &noRead, &mapped));
    ring->m_cpuBase = static_cast<u8*>(mapped);
    ring->m_gpuBase = ring->m_buffer->GetGPUVirtualAddress();
    return ring;
}

UploadRing::~UploadRing() {
    if (m_buffer && m_cpuBase) {
        m_buffer->Unmap(0, nullptr);
    }
}

std::optional<UploadRing::Allocation> UploadRing::Allocate(u64 size, u64 alignment) {
    NOVA_ASSERT(alignment != 0 && (alignment & (alignment - 1)) == 0 && alignment <= kGranularity);
    if (size == 0 || size > m_capacity) {
        return std::nullopt;
    }

    u64 start = AlignUp(m_head, alignment);
    // Never wrap inside an allocation: skip to the next lap if it would cross the end.
    if ((start % m_capacity) + size > m_capacity) {
        start = (start / m_capacity + 1) * m_capacity; // capacity need not be a power of two
    }
    if (start + size - m_tail > m_capacity) {
        return std::nullopt; // would overwrite data the GPU may still read
    }

    m_head = start + size;
    const u64 offset = start % m_capacity;
    return Allocation{m_cpuBase + offset, m_gpuBase + offset, m_buffer.Get(), offset, size};
}

std::optional<UploadRing::Allocation> UploadRing::AllocateBulk(u64 size, u64 alignment) {
    const u64 inUse = m_head - m_tail;
    const u64 toEnd = m_capacity - m_head % m_capacity;
    const u64 skipped = size + alignment > toEnd ? toEnd : 0; // it does not straddle the end
    if (inUse + skipped + size + alignment > m_capacity - m_capacity / 4) {
        return std::nullopt;
    }
    return Allocate(size, alignment);
}

void UploadRing::FinishFrame(u64 fenceValue) {
    m_frames.push_back({fenceValue, m_head});
}

void UploadRing::Retire(u64 completedFenceValue) {
    while (!m_frames.empty() && m_frames.front().fenceValue <= completedFenceValue) {
        m_tail = m_frames.front().head;
        m_frames.pop_front();
    }
}

} // namespace nova::dx12
