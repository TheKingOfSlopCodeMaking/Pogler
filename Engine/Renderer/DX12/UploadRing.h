#pragma once

#include <deque>
#include <memory>
#include <optional>
#include <string_view>

#include "Core/Types.h"
#include "Renderer/DX12/D3D12Common.h"

namespace nova::dx12 {

// A persistently mapped UPLOAD-heap buffer used as a ring for per-frame CPU -> GPU data:
// constant buffers, small structured buffers and staging copies for default-heap resources.
//
// Offsets are tracked as monotonically increasing virtual positions (physical = virtual mod
// capacity). Everything allocated between two FinishFrame() calls belongs to that frame's
// fence value; Retire() frees it once the GPU has passed that value. An allocation never
// straddles the end of the buffer: it skips to the start instead.
class UploadRing {
public:
    struct Allocation {
        void* cpu = nullptr;
        D3D12_GPU_VIRTUAL_ADDRESS gpu = 0;
        ID3D12Resource* resource = nullptr;
        u64 offset = 0; // within `resource`
        u64 size = 0;
    };

    // Capacity is rounded up to 64 KiB.
    static Result<std::unique_ptr<UploadRing>> Create(ID3D12Device* device, u64 capacity, std::wstring_view name);
    ~UploadRing();

    UploadRing(const UploadRing&) = delete;
    UploadRing& operator=(const UploadRing&) = delete;

    // alignment must be a power of two no larger than 64 KiB. Returns nullopt when the ring
    // lacks space (the caller should defer the upload to a later frame).
    [[nodiscard]] std::optional<Allocation> Allocate(u64 size, u64 alignment);
    // For data that can wait (meshes and what is built from them): fails already when less than a
    // quarter of the ring would be left, so that the frame itself can always be drawn.
    [[nodiscard]] std::optional<Allocation> AllocateBulk(u64 size, u64 alignment);

    // Assigns all allocations made since the previous call to `fenceValue`.
    void FinishFrame(u64 fenceValue);
    // Frees allocations of every frame whose fence value is <= completedFenceValue.
    void Retire(u64 completedFenceValue);

    [[nodiscard]] u64 Capacity() const { return m_capacity; }
    [[nodiscard]] u64 BytesInUse() const { return m_head - m_tail; }

private:
    UploadRing() = default;

    struct FrameEnd { // (not "FrameMark": Tracy defines that as a macro)
        u64 fenceValue;
        u64 head;
    };

    ComPtr<ID3D12Resource> m_buffer;
    u8* m_cpuBase = nullptr;
    D3D12_GPU_VIRTUAL_ADDRESS m_gpuBase = 0;
    u64 m_capacity = 0;
    u64 m_head = 0; // virtual position of the next allocation
    u64 m_tail = 0; // virtual position of the oldest live allocation
    std::deque<FrameEnd> m_frames;
};

} // namespace nova::dx12
