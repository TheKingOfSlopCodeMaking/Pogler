#pragma once

#include <array>
#include <memory>

#include "Core/Types.h"
#include "Renderer/DX12/D3D12Common.h"

namespace nova::dx12 {

class CommandQueue;
class DescriptorHeap;
class Device;

struct SwapChainDesc {
    HWND hwnd = nullptr;
    u32 width = 0;
    u32 height = 0;
    u32 bufferCount = 3;
    u32 maxFrameLatency = 2;
};

// What the screen a window is on does right now.
struct HdrScreen {
    bool active = false;  // Windows shows HDR on it
    f32 peakNits = 0.0f;  // of a small bright spot
};
HdrScreen QueryHdrScreen(HWND window);

// Flip-model swap chain. The buffers are R8G8B8A8_UNORM; render target views are created as
// _SRGB so shaders write linear color and the hardware encodes to sRGB on store. In HDR mode they are
// R10G10B10A2_UNORM with the HDR10 color space, and shaders write PQ-encoded Rec. 2020 colors.
class SwapChain {
public:
    static constexpr u32 kMaxBuffers = 4;
    static constexpr DXGI_FORMAT kBufferFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
    static constexpr DXGI_FORMAT kRenderTargetFormat = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    // The user interface works with colors that are encoded already.
    static constexpr DXGI_FORMAT kUiFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
    static constexpr DXGI_FORMAT kHdrFormat = DXGI_FORMAT_R10G10B10A2_UNORM;

    static Result<std::unique_ptr<SwapChain>> Create(const Device& device, const CommandQueue& queue,
                                                     DescriptorHeap& rtvHeap, const SwapChainDesc& desc);
    ~SwapChain();

    SwapChain(const SwapChain&) = delete;
    SwapChain& operator=(const SwapChain&) = delete;

    // Blocks until DXGI is ready to accept a new frame (frame-latency waitable object).
    // Calling this at the start of a frame keeps input-to-display latency low.
    void WaitForNextFrame() const;

    // The caller must guarantee the GPU no longer uses any back buffer (flush the queue).
    Result<void> Resize(u32 width, u32 height);
    // The same: no back buffer may be in use. On failure the swap chain stays as it was.
    Result<void> SetHdr(bool hdr);
    [[nodiscard]] bool Hdr() const { return m_hdr; }
    // The same once more: from now on Present() goes through this queue, and only it may use the back buffers;
    // nullptr = the queue the swap chain was made for.
    Result<void> SetPresentQueue(ID3D12CommandQueue* queue);
    [[nodiscard]] DXGI_FORMAT BufferFormat() const { return m_hdr ? kHdrFormat : kBufferFormat; }

    // Returns the HRESULT from IDXGISwapChain::Present (success codes such as
    // DXGI_STATUS_OCCLUDED included); the caller handles device removal.
    HRESULT Present(bool vsync);

    [[nodiscard]] u32 CurrentBackBufferIndex() const { return m_swapChain->GetCurrentBackBufferIndex(); }
    [[nodiscard]] ID3D12Resource* BackBuffer(u32 index) const { return m_buffers[index].Get(); }
    [[nodiscard]] D3D12_CPU_DESCRIPTOR_HANDLE Rtv(u32 index) const;
    [[nodiscard]] D3D12_CPU_DESCRIPTOR_HANDLE UiRtv(u32 index) const;
    [[nodiscard]] u32 Width() const { return m_width; }
    [[nodiscard]] u32 Height() const { return m_height; }
    [[nodiscard]] u32 BufferCount() const { return m_bufferCount; }

private:
    SwapChain(ID3D12Device* device, DescriptorHeap& rtvHeap) : m_device(device), m_rtvHeap(rtvHeap) {}
    Result<void> AcquireBuffers();
    HRESULT ResizeBuffers(u32 width, u32 height, DXGI_FORMAT format);
    void ReleaseBuffers();

    ID3D12Device* m_device;
    DescriptorHeap& m_rtvHeap;
    ComPtr<IDXGISwapChain3> m_swapChain;
    ComPtr<ID3D12CommandQueue> m_queue;        // it was made for
    ComPtr<ID3D12CommandQueue> m_presentQueue; // it presents through
    bool m_queueChanged = false;
    std::array<ComPtr<ID3D12Resource>, kMaxBuffers> m_buffers{};
    std::array<u32, kMaxBuffers> m_rtvSlots{};
    std::array<u32, kMaxBuffers> m_uiRtvSlots{};
    HANDLE m_frameLatencyEvent = nullptr;
    UINT m_flags = 0;
    u32 m_bufferCount = 0;
    u32 m_width = 0;
    u32 m_height = 0;
    bool m_tearingSupported = false;
    bool m_hdr = false;
};

} // namespace nova::dx12
