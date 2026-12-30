#pragma once

#include <array>
#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>

#include "Core/Types.h"
#include "Renderer/DX12/CommandQueue.h"
#include "Renderer/DX12/D3D12Common.h"
#include "Renderer/DX12/SwapChain.h"

namespace nova {

// Shows generated frames (DLSS 3) evenly between the drawn ones. The render thread hands over the finished
// pictures of a frame and goes on with the next one; a thread of its own copies them to the back buffers and
// presents them, first the generated ones, then the drawn one, spread over the time a frame takes. So neither
// the game nor the input waits for the pacing.
//
// It copies and presents through a queue of its own with high priority: on the render thread's queue the copies
// would wait until the GPU is done with the next frame, which it has usually begun by then.
//
// While it exists it is the only one that presents, and the back buffers are its own. Pictures are handed over in
// the state COPY_SOURCE and must not be written before WaitForRoom() says so. Create and destroy it only while the
// GPU does not use the swap chain.
class FramePresenter {
public:
    static constexpr u32 kMaxGenerated = 3;
    // How many frames can be on their way: one being shown and one being drawn. More would only add delay.
    static constexpr u32 kSlots = 2;

    struct Frame {
        std::array<ID3D12Resource*, kMaxGenerated> generated{};
        u32 generatedCount = 0;
        ID3D12Resource* drawn = nullptr;
        u64 fence = 0; // of the command queue, when the pictures are finished
        bool vsync = false;
    };

    static Result<std::unique_ptr<FramePresenter>> Create(ID3D12Device* device, dx12::CommandQueue& queue, dx12::SwapChain& swapChain);
    ~FramePresenter(); // shows what is left

    FramePresenter(const FramePresenter&) = delete;
    FramePresenter& operator=(const FramePresenter&) = delete;

    // The slot for the pictures of the next frame; blocks until its last ones are on the screen.
    [[nodiscard]] u32 WaitForRoom();
    void Show(const Frame& frame);
    // Blocks until everything handed over was presented. The swap chain may be changed afterwards.
    void Drain();

    // Set by a failed Present; the caller handles a lost device.
    [[nodiscard]] HRESULT Status() const { return m_status; }
    [[nodiscard]] u64 Presented() const { return m_presented; } // pictures on the screen so far

private:
    FramePresenter(dx12::CommandQueue& renderQueue, dx12::SwapChain& swapChain) : m_renderQueue(renderQueue), m_swapChain(swapChain) {}
    void Run(const std::stop_token& stop);
    // Returns the value of m_fence when the picture was read.
    u64 Present(ID3D12Resource* picture, bool vsync);

    struct Copy {
        dx12::ComPtr<ID3D12CommandAllocator> allocator;
        u64 done = 0; // value of m_fence
    };
    dx12::CommandQueue& m_renderQueue;
    dx12::ComPtr<ID3D12CommandQueue> m_queue;
    dx12::SwapChain& m_swapChain;
    std::array<Copy, 6> m_copies;
    u32 m_nextCopy = 0;
    dx12::ComPtr<ID3D12GraphicsCommandList> m_list;
    dx12::ComPtr<ID3D12Fence> m_fence;
    u64 m_fenceValue = 0;
    HANDLE m_event = nullptr;
    HANDLE m_drainEvent = nullptr; // the render thread's
    HANDLE m_timer = nullptr; // null: Sleep has to do

    std::mutex m_mutex;
    std::condition_variable_any m_changed;
    std::array<std::optional<Frame>, kSlots> m_frames; // by slot, until they were shown
    u64 m_handedOver = 0, m_shown = 0;                 // frames
    std::atomic<HRESULT> m_status = S_OK;
    std::atomic<u64> m_presented = 0;
    std::jthread m_thread; // last: it uses the others
};

} // namespace nova
