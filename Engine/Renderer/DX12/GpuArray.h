#pragma once

#include <algorithm>
#include <cstring>
#include <deque>
#include <span>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "Core/Log.h"
#include "Core/Types.h"
#include "Renderer/DX12/D3D12Common.h"
#include "Renderer/DX12/UploadRing.h"

namespace nova::dx12 {

// An array that stays on the GPU (default heap) with a copy on the CPU. Flush() copies only the entries
// changed since the last one, so tens of thousands of entries cost nothing while they stay the same.
//
// The buffer decays to COMMON at the end of every submission; Flush() leaves it readable by shaders.
template <typename T>
class GpuArray {
    static_assert(std::is_trivially_copyable_v<T>);

public:
    void Init(ID3D12Device* device, std::wstring name, u32 capacity) {
        m_device = device;
        m_name = std::move(name);
        m_wantedCapacity = capacity;
    }

    [[nodiscard]] u32 Size() const { return static_cast<u32>(m_values.size()); }
    [[nodiscard]] u32 Capacity() const { return m_capacity; }
    [[nodiscard]] const T& operator[](u32 index) const { return m_values[index]; }
    [[nodiscard]] D3D12_GPU_VIRTUAL_ADDRESS Address() const { return m_buffer ? m_buffer->GetGPUVirtualAddress() : 0; }

    // Entries past the end are not read by anyone, so shrinking copies nothing.
    void Resize(u32 size) {
        m_values.resize(size);
        m_isDirty.resize(size, false);
    }
    void Set(u32 index, const T& value) {
        m_values[index] = value;
        if (!m_isDirty[index]) {
            m_isDirty[index] = true;
            m_dirty.push_back(index);
        }
    }

    // Returns false if nothing could be copied; the GPU's copy is out of date then.
    [[nodiscard]] bool Flush(ID3D12GraphicsCommandList* cmd, UploadRing& ring, u64 releaseFence, u64 completedFence) {
        while (!m_retired.empty() && m_retired.front().first <= completedFence) {
            m_retired.pop_front();
        }
        if (!m_buffer || m_capacity < Size()) {
            m_wantedCapacity = std::max(m_wantedCapacity, Size() + Size() / 2);
            const CD3DX12_HEAP_PROPERTIES heap(D3D12_HEAP_TYPE_DEFAULT);
            const CD3DX12_RESOURCE_DESC desc = CD3DX12_RESOURCE_DESC::Buffer(u64{m_wantedCapacity} * sizeof(T));
            ComPtr<ID3D12Resource> buffer;
            if (FAILED(m_device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COMMON, nullptr,
                                                         IID_PPV_ARGS(&buffer)))) {
                NOVA_LOG_WARN("No video memory for a table of {} entries", m_wantedCapacity);
                return false;
            }
            SetDebugName(buffer.Get(), m_name);
            if (m_buffer) {
                m_retired.emplace_back(releaseFence, std::move(m_buffer));
            }
            m_buffer = std::move(buffer);
            m_capacity = m_wantedCapacity;
            m_dirty.clear();
            for (u32 i = 0; i < Size(); ++i) {
                m_dirty.push_back(i);
            }
        }
        std::erase_if(m_dirty, [&](u32 i) { return i >= Size(); });
        if (m_dirty.empty()) {
            return true;
        }
        std::sort(m_dirty.begin(), m_dirty.end());
        // Runs of entries; a small gap is cheaper than another copy command.
        constexpr u32 kGap = 16;
        m_runs.clear();
        u64 count = 0;
        for (const u32 i : m_dirty) {
            if (!m_runs.empty() && i < m_runs.back().second + kGap) {
                count += i + 1 - std::min(i + 1, m_runs.back().second);
                m_runs.back().second = std::max(m_runs.back().second, i + 1);
            } else {
                m_runs.emplace_back(i, i + 1);
                ++count;
            }
        }
        const auto staging = ring.Allocate(count * sizeof(T), 256);
        if (!staging) {
            return false;
        }
        u64 at = 0;
        for (const auto& [first, end] : m_runs) {
            const u64 bytes = u64{end - first} * sizeof(T);
            std::memcpy(static_cast<u8*>(staging->cpu) + at, m_values.data() + first, bytes);
            cmd->CopyBufferRegion(m_buffer.Get(), u64{first} * sizeof(T), staging->resource, staging->offset + at, bytes);
            at += bytes;
        }
        const auto readable = CD3DX12_RESOURCE_BARRIER::Transition(
            m_buffer.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        cmd->ResourceBarrier(1, &readable);
        m_dirty.clear();
        std::fill(m_isDirty.begin(), m_isDirty.end(), false);
        return true;
    }

private:
    ID3D12Device* m_device = nullptr;
    std::wstring m_name;
    std::vector<T> m_values;
    std::vector<bool> m_isDirty;
    std::vector<u32> m_dirty;
    std::vector<std::pair<u32, u32>> m_runs; // scratch
    ComPtr<ID3D12Resource> m_buffer;
    u32 m_capacity = 0;
    u32 m_wantedCapacity = 0;
    std::deque<std::pair<u64, ComPtr<ID3D12Resource>>> m_retired; // outgrown, by fence
};

} // namespace nova::dx12
