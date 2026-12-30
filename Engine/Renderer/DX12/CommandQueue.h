#pragma once

#include <memory>
#include <span>
#include <string_view>

#include "Core/Types.h"
#include "Renderer/DX12/D3D12Common.h"

namespace nova::dx12 {

// A command queue plus the fence that tracks its progress.
//
// Fence values increase monotonically. Signal() returns the value the GPU will reach once
// everything submitted so far has finished; WaitForFence(v) blocks the CPU until then.
// Submission is single-threaded (the render thread); see Docs/Architecture.md. FramePresenter has a queue of its own.
class CommandQueue {
public:
    static Result<std::unique_ptr<CommandQueue>> Create(ID3D12Device* device, D3D12_COMMAND_LIST_TYPE type,
                                                        std::wstring_view debugName);
    ~CommandQueue(); // waits for the GPU to drain the queue

    CommandQueue(const CommandQueue&) = delete;
    CommandQueue& operator=(const CommandQueue&) = delete;

    void Execute(std::span<ID3D12CommandList* const> lists);
    [[nodiscard]] u64 Signal();
    [[nodiscard]] bool IsFenceComplete(u64 value) const;
    [[nodiscard]] u64 CompletedValue() const;
    // The value the next Signal() will use. Work recorded now completes no earlier than this,
    // so resources retired now may be released once CompletedValue() >= NextFenceValue().
    [[nodiscard]] u64 NextFenceValue() const { return m_nextFenceValue; }
    void WaitForFence(u64 value);
    // Blocks until all submitted work has completed.
    void Flush();

    [[nodiscard]] ID3D12CommandQueue* Get() const { return m_queue.Get(); }
    // For waiting on another thread, with an event of its own.
    [[nodiscard]] ID3D12Fence* Fence() const { return m_fence.Get(); }
    [[nodiscard]] D3D12_COMMAND_LIST_TYPE Type() const { return m_type; }

private:
    CommandQueue() = default;

    ComPtr<ID3D12CommandQueue> m_queue;
    ComPtr<ID3D12Fence> m_fence;
    HANDLE m_fenceEvent = nullptr;
    u64 m_nextFenceValue = 1;
    D3D12_COMMAND_LIST_TYPE m_type = D3D12_COMMAND_LIST_TYPE_DIRECT;
};

} // namespace nova::dx12
