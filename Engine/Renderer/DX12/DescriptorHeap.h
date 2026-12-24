#pragma once

#include <memory>
#include <optional>
#include <string_view>
#include <vector>

#include "Core/Types.h"
#include "Renderer/DX12/D3D12Common.h"

namespace nova::dx12 {

// Fixed-capacity descriptor heap with a free list of slot indices.
//
// Used for long-lived descriptors (render targets, depth buffers, and later persistent
// SRVs). Per-frame transient descriptors will get a separate linear allocator when the
// renderer starts binding resources through tables (Phase 2+).
class DescriptorHeap {
public:
    static Result<std::unique_ptr<DescriptorHeap>> Create(ID3D12Device* device, D3D12_DESCRIPTOR_HEAP_TYPE type,
                                                          u32 capacity, bool shaderVisible,
                                                          std::wstring_view debugName);

    DescriptorHeap(const DescriptorHeap&) = delete;
    DescriptorHeap& operator=(const DescriptorHeap&) = delete;

    // Returns a slot index, or nullopt when the heap is full.
    [[nodiscard]] std::optional<u32> Allocate();
    void Free(u32 index);

    [[nodiscard]] D3D12_CPU_DESCRIPTOR_HANDLE Cpu(u32 index) const;
    // Slot index of a handle from Cpu().
    [[nodiscard]] u32 IndexOf(D3D12_CPU_DESCRIPTOR_HANDLE handle) const {
        return static_cast<u32>((handle.ptr - m_cpuStart.ptr) / m_increment);
    }
    // Only valid for shader-visible heaps.
    [[nodiscard]] D3D12_GPU_DESCRIPTOR_HANDLE Gpu(u32 index) const;

    [[nodiscard]] u32 Capacity() const { return m_capacity; }
    [[nodiscard]] u32 AllocatedCount() const { return m_capacity - static_cast<u32>(m_freeList.size()); }
    [[nodiscard]] ID3D12DescriptorHeap* Get() const { return m_heap.Get(); }

private:
    DescriptorHeap() = default;

    ComPtr<ID3D12DescriptorHeap> m_heap;
    D3D12_CPU_DESCRIPTOR_HANDLE m_cpuStart{};
    D3D12_GPU_DESCRIPTOR_HANDLE m_gpuStart{};
    u32 m_increment = 0;
    u32 m_capacity = 0;
    bool m_shaderVisible = false;
    std::vector<u32> m_freeList;  // stack; back() is the next slot handed out
    std::vector<bool> m_allocated; // double-free detection
};

} // namespace nova::dx12
