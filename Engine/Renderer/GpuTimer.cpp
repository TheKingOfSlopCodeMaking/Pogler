#include "Renderer/GpuTimer.h"

namespace nova {

void GpuTimer::Initialize(ID3D12Device* device, ID3D12CommandQueue* queue, u32 framesInFlight) {
    NOVA_ASSERT(framesInFlight <= m_slotWritten.size());
    m_framesInFlight = framesInFlight;
    UINT64 frequency = 0;
    if (FAILED(queue->GetTimestampFrequency(&frequency)) || frequency == 0) {
        return; // timing stays unavailable; rendering is unaffected
    }
    m_frequency = frequency;

    D3D12_QUERY_HEAP_DESC heapDesc{};
    heapDesc.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
    heapDesc.Count = kMarks * framesInFlight;
    if (FAILED(device->CreateQueryHeap(&heapDesc, IID_PPV_ARGS(&m_heap)))) {
        return;
    }
    const CD3DX12_HEAP_PROPERTIES readbackHeap(D3D12_HEAP_TYPE_READBACK);
    const CD3DX12_RESOURCE_DESC bufferDesc = CD3DX12_RESOURCE_DESC::Buffer(sizeof(u64) * heapDesc.Count);
    if (FAILED(device->CreateCommittedResource(&readbackHeap, D3D12_HEAP_FLAG_NONE, &bufferDesc,
                                               D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&m_readback)))) {
        m_heap.Reset();
        return;
    }
    m_heap->SetName(L"GpuTimer queries");
    m_readback->SetName(L"GpuTimer readback");
}

void GpuTimer::BeginFrame(ID3D12GraphicsCommandList* cmd, u32 frameSlot) {
    if (!m_heap) {
        return;
    }
    m_slot = frameSlot % m_framesInFlight;
    if (m_slotWritten[m_slot]) {
        // The caller waited for this slot's fence: its previous timestamps are resolved.
        const D3D12_RANGE readRange{sizeof(u64) * kMarks * m_slot, sizeof(u64) * kMarks * (m_slot + 1)};
        void* mapped = nullptr;
        if (SUCCEEDED(m_readback->Map(0, &readRange, &mapped))) {
            const u64* ticks = static_cast<const u64*>(mapped) + kMarks * m_slot;
            const f64 toMs = 1000.0 / static_cast<f64>(m_frequency);
            for (u32 p = 0; p < kPassCount; ++p) {
                const u64 begin = ticks[p];
                const u64 end = ticks[p + 1];
                m_passMs[p] = end >= begin ? static_cast<f32>(static_cast<f64>(end - begin) * toMs) : 0.0f;
            }
            m_frameMs = ticks[kPassCount] >= ticks[0]
                            ? static_cast<f32>(static_cast<f64>(ticks[kPassCount] - ticks[0]) * toMs)
                            : 0.0f;
            const D3D12_RANGE nothingWritten{0, 0};
            m_readback->Unmap(0, &nothingWritten);
            m_valid = true;
        }
    }
    cmd->EndQuery(m_heap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, kMarks * m_slot);
}

void GpuTimer::Mark(ID3D12GraphicsCommandList* cmd, Pass pass) {
    if (m_heap) {
        cmd->EndQuery(m_heap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, kMarks * m_slot + pass + 1);
    }
}

void GpuTimer::EndFrame(ID3D12GraphicsCommandList* cmd) {
    if (!m_heap) {
        return;
    }
    cmd->ResolveQueryData(m_heap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, kMarks * m_slot, kMarks, m_readback.Get(),
                          sizeof(u64) * kMarks * m_slot);
    m_slotWritten[m_slot] = true;
}

const char* GpuTimer::PassName(Pass pass) {
    switch (pass) {
    case Uploads: return "uploads + BVH";
    case Shadow: return "shadow map";
    case Light: return "indirect light";
    case DepthPrepass: return "depth prepass";
    case Ssao: return "SSAO";
    case Scene: return "scene";
    case Taa: return "TAA";
    case Bloom: return "bloom";
    case Tonemap: return "tonemap";
    case Overlay: return "overlay + UI";
    case kPassCount: break;
    }
    return "?";
}

} // namespace nova
