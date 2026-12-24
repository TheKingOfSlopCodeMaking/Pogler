#include "Renderer/DX12/DescriptorHeap.h"

namespace nova::dx12 {

Result<std::unique_ptr<DescriptorHeap>> DescriptorHeap::Create(ID3D12Device* device, D3D12_DESCRIPTOR_HEAP_TYPE type,
                                                               u32 capacity, bool shaderVisible,
                                                               std::wstring_view debugName) {
    NOVA_ASSERT(device);
    if (capacity == 0) {
        return MakeError("DescriptorHeap capacity must be greater than zero");
    }
    if (shaderVisible && (type == D3D12_DESCRIPTOR_HEAP_TYPE_RTV || type == D3D12_DESCRIPTOR_HEAP_TYPE_DSV)) {
        return MakeError("RTV and DSV descriptor heaps cannot be shader visible");
    }

    auto heap = std::unique_ptr<DescriptorHeap>(new DescriptorHeap());
    D3D12_DESCRIPTOR_HEAP_DESC desc{};
    desc.Type = type;
    desc.NumDescriptors = capacity;
    desc.Flags = shaderVisible ? D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE : D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
    NOVA_HR_TRY(device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&heap->m_heap)));
    SetDebugName(heap->m_heap.Get(), debugName);

    heap->m_capacity = capacity;
    heap->m_shaderVisible = shaderVisible;
    heap->m_increment = device->GetDescriptorHandleIncrementSize(type);
    heap->m_cpuStart = heap->m_heap->GetCPUDescriptorHandleForHeapStart();
    if (shaderVisible) {
        heap->m_gpuStart = heap->m_heap->GetGPUDescriptorHandleForHeapStart();
    }

    heap->m_allocated.assign(capacity, false);
    heap->m_freeList.reserve(capacity);
    for (u32 i = capacity; i-- > 0;) {
        heap->m_freeList.push_back(i); // lowest index handed out first
    }
    return heap;
}

std::optional<u32> DescriptorHeap::Allocate() {
    if (m_freeList.empty()) {
        return std::nullopt;
    }
    const u32 index = m_freeList.back();
    m_freeList.pop_back();
    m_allocated[index] = true;
    return index;
}

void DescriptorHeap::Free(u32 index) {
    NOVA_ASSERT_MSG(index < m_capacity, "descriptor index out of range");
    NOVA_ASSERT_MSG(m_allocated[index], "descriptor freed twice");
    m_allocated[index] = false;
    m_freeList.push_back(index);
}

D3D12_CPU_DESCRIPTOR_HANDLE DescriptorHeap::Cpu(u32 index) const {
    NOVA_ASSERT(index < m_capacity);
    return {m_cpuStart.ptr + static_cast<SIZE_T>(index) * m_increment};
}

D3D12_GPU_DESCRIPTOR_HANDLE DescriptorHeap::Gpu(u32 index) const {
    NOVA_ASSERT_MSG(m_shaderVisible, "GPU handles exist only for shader-visible heaps");
    NOVA_ASSERT(index < m_capacity);
    return {m_gpuStart.ptr + static_cast<UINT64>(index) * m_increment};
}

} // namespace nova::dx12
