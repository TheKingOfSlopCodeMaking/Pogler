#pragma once

#include <array>

#include "Core/Types.h"
#include "Renderer/DX12/D3D12Common.h"

namespace nova {

// GPU time of each render pass, from timestamp queries written between the passes.
//
// Each in-flight frame owns a slice of one timestamp query heap and of one readback buffer. The
// frame resolves its timestamps at the end of its command list; when the same frame slot comes
// round again (the CPU has waited for its fence), the previous values are read back, so results
// lag kFramesInFlight frames behind and never stall the GPU.
class GpuTimer {
public:
    // Passes in frame order. Each is timed from the previous mark to its own.
    enum Pass : u32 { Uploads, Shadow, Light, DepthPrepass, Ssao, Scene, Taa, Bloom, Tonemap, Overlay, kPassCount };

    // queue: the queue the command lists run on (for its timestamp frequency).
    void Initialize(ID3D12Device* device, ID3D12CommandQueue* queue, u32 framesInFlight);

    // Start of a frame's command list: reads the slot's previous results, writes the start mark.
    void BeginFrame(ID3D12GraphicsCommandList* cmd, u32 frameSlot);
    // End of `pass`.
    void Mark(ID3D12GraphicsCommandList* cmd, Pass pass);
    // End of the frame's work: resolves the slot's timestamps into the readback buffer.
    void EndFrame(ID3D12GraphicsCommandList* cmd);

    [[nodiscard]] bool Valid() const { return m_valid; }
    [[nodiscard]] f32 PassMs(Pass pass) const { return m_passMs[pass]; }
    [[nodiscard]] f32 FrameMs() const { return m_frameMs; }
    [[nodiscard]] static const char* PassName(Pass pass);

private:
    static constexpr u32 kMarks = kPassCount + 1; // start + one per pass

    dx12::ComPtr<ID3D12QueryHeap> m_heap;
    dx12::ComPtr<ID3D12Resource> m_readback;
    u64 m_frequency = 0;
    u32 m_framesInFlight = 0;
    u32 m_slot = 0;
    std::array<bool, 8> m_slotWritten{};
    bool m_valid = false;
    std::array<f32, kPassCount> m_passMs{};
    f32 m_frameMs = 0.0f;
};

} // namespace nova
