#include "Renderer/DX12/SwapChain.h"

#include "Core/Log.h"
#include "Renderer/DX12/CommandQueue.h"
#include "Renderer/DX12/DescriptorHeap.h"
#include "Renderer/DX12/Device.h"

namespace nova::dx12 {

Result<std::unique_ptr<SwapChain>> SwapChain::Create(const Device& device, const CommandQueue& queue,
                                                     DescriptorHeap& rtvHeap, const SwapChainDesc& desc) {
    if (!desc.hwnd) {
        return MakeError("SwapChain needs a window handle");
    }
    if (desc.bufferCount < 2 || desc.bufferCount > kMaxBuffers) {
        return MakeError("SwapChain buffer count must be between 2 and {}", kMaxBuffers);
    }

    auto swapChain = std::unique_ptr<SwapChain>(new SwapChain(device.Get(), rtvHeap));
    swapChain->m_bufferCount = desc.bufferCount;
    swapChain->m_width = desc.width > 0 ? desc.width : 1;
    swapChain->m_height = desc.height > 0 ? desc.height : 1;
    swapChain->m_tearingSupported = device.Features().tearingSupported;
    swapChain->m_flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
    if (swapChain->m_tearingSupported) {
        swapChain->m_flags |= DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;
    }

    DXGI_SWAP_CHAIN_DESC1 scDesc{};
    scDesc.Width = swapChain->m_width;
    scDesc.Height = swapChain->m_height;
    scDesc.Format = kBufferFormat;
    scDesc.SampleDesc = {1, 0};
    scDesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scDesc.BufferCount = desc.bufferCount;
    scDesc.Scaling = DXGI_SCALING_STRETCH;
    scDesc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    scDesc.AlphaMode = DXGI_ALPHA_MODE_UNSPECIFIED;
    scDesc.Flags = swapChain->m_flags;

    ComPtr<IDXGISwapChain1> swapChain1;
    NOVA_HR_TRY(device.Factory()->CreateSwapChainForHwnd(queue.Get(), desc.hwnd, &scDesc, nullptr, nullptr,
                                                         &swapChain1));
    // SDL owns fullscreen handling; stop DXGI from reacting to Alt+Enter on its own.
    NOVA_HR_TRY(device.Factory()->MakeWindowAssociation(desc.hwnd, DXGI_MWA_NO_ALT_ENTER));
    NOVA_HR_TRY(swapChain1.As(&swapChain->m_swapChain));

    NOVA_HR_TRY(swapChain->m_swapChain->SetMaximumFrameLatency(desc.maxFrameLatency));
    swapChain->m_frameLatencyEvent = swapChain->m_swapChain->GetFrameLatencyWaitableObject();

    for (u32 i = 0; i < desc.bufferCount; ++i) {
        const auto slot = rtvHeap.Allocate();
        const auto uiSlot = rtvHeap.Allocate();
        if (!slot || !uiSlot) {
            return MakeError("RTV heap exhausted while creating swap chain views");
        }
        swapChain->m_rtvSlots[i] = *slot;
        swapChain->m_uiRtvSlots[i] = *uiSlot;
    }

    if (auto acquired = swapChain->AcquireBuffers(); !acquired) {
        return std::unexpected(acquired.error());
    }

    NOVA_LOG_INFO("Swap chain: {}x{}, {} buffers, flip-discard, tearing {}", swapChain->m_width, swapChain->m_height,
                  desc.bufferCount, swapChain->m_tearingSupported ? "available" : "unavailable");
    return swapChain;
}

SwapChain::~SwapChain() {
    ReleaseBuffers();
    for (u32 i = 0; i < m_bufferCount; ++i) {
        m_rtvHeap.Free(m_rtvSlots[i]);
        m_rtvHeap.Free(m_uiRtvSlots[i]);
    }
    if (m_frameLatencyEvent) {
        CloseHandle(m_frameLatencyEvent);
    }
}

void SwapChain::WaitForNextFrame() const {
    if (m_frameLatencyEvent) {
        // Bounded wait: a stalled compositor must not hang the engine forever.
        WaitForSingleObjectEx(m_frameLatencyEvent, 1000, TRUE);
    }
}

Result<void> SwapChain::Resize(u32 width, u32 height) {
    if (width == 0 || height == 0) {
        return {}; // minimized: keep the current buffers
    }
    if (width == m_width && height == m_height) {
        return {};
    }

    ReleaseBuffers();
    NOVA_HR_TRY(m_swapChain->ResizeBuffers(m_bufferCount, width, height, DXGI_FORMAT_UNKNOWN, m_flags));
    m_width = width;
    m_height = height;
    NOVA_LOG_DEBUG("Swap chain resized to {}x{}", width, height);
    return AcquireBuffers();
}

HRESULT SwapChain::Present(bool vsync) {
    // Tearing is only legal for sync interval 0 in windowed mode.
    const UINT flags = (!vsync && m_tearingSupported) ? DXGI_PRESENT_ALLOW_TEARING : 0;
    return m_swapChain->Present(vsync ? 1 : 0, flags);
}

D3D12_CPU_DESCRIPTOR_HANDLE SwapChain::Rtv(u32 index) const {
    NOVA_ASSERT(index < m_bufferCount);
    return m_rtvHeap.Cpu(m_rtvSlots[index]);
}

D3D12_CPU_DESCRIPTOR_HANDLE SwapChain::UiRtv(u32 index) const {
    NOVA_ASSERT(index < m_bufferCount);
    return m_rtvHeap.Cpu(m_uiRtvSlots[index]);
}

Result<void> SwapChain::AcquireBuffers() {
    D3D12_RENDER_TARGET_VIEW_DESC rtvDesc{};
    rtvDesc.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;

    for (u32 i = 0; i < m_bufferCount; ++i) {
        NOVA_HR_TRY(m_swapChain->GetBuffer(i, IID_PPV_ARGS(&m_buffers[i])));
        SetDebugName(m_buffers[i].Get(), L"NOVA Back Buffer");
        rtvDesc.Format = kRenderTargetFormat;
        m_device->CreateRenderTargetView(m_buffers[i].Get(), &rtvDesc, m_rtvHeap.Cpu(m_rtvSlots[i]));
        rtvDesc.Format = kUiFormat;
        m_device->CreateRenderTargetView(m_buffers[i].Get(), &rtvDesc, m_rtvHeap.Cpu(m_uiRtvSlots[i]));
    }
    return {};
}

void SwapChain::ReleaseBuffers() {
    for (auto& buffer : m_buffers) {
        buffer.Reset();
    }
}

} // namespace nova::dx12
