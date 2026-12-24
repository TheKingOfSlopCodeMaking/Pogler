#include "Renderer/DX12/CommandQueue.h"

namespace nova::dx12 {

Result<std::unique_ptr<CommandQueue>> CommandQueue::Create(ID3D12Device* device, D3D12_COMMAND_LIST_TYPE type,
                                                           std::wstring_view debugName) {
    NOVA_ASSERT(device);
    auto queue = std::unique_ptr<CommandQueue>(new CommandQueue());
    queue->m_type = type;

    D3D12_COMMAND_QUEUE_DESC desc{};
    desc.Type = type;
    desc.Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
    desc.Flags = D3D12_COMMAND_QUEUE_FLAG_NONE;
    NOVA_HR_TRY(device->CreateCommandQueue(&desc, IID_PPV_ARGS(&queue->m_queue)));
    SetDebugName(queue->m_queue.Get(), debugName);

    NOVA_HR_TRY(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&queue->m_fence)));
    SetDebugName(queue->m_fence.Get(), L"NOVA Queue Fence");

    queue->m_fenceEvent = CreateEventExW(nullptr, nullptr, 0, EVENT_ALL_ACCESS);
    if (!queue->m_fenceEvent) {
        return MakeError("CreateEventExW failed: {}", HResultToString(HRESULT_FROM_WIN32(GetLastError())));
    }
    return queue;
}

CommandQueue::~CommandQueue() {
    if (m_queue && m_fence) {
        Flush();
    }
    if (m_fenceEvent) {
        CloseHandle(m_fenceEvent);
    }
}

void CommandQueue::Execute(std::span<ID3D12CommandList* const> lists) {
    if (!lists.empty()) {
        m_queue->ExecuteCommandLists(static_cast<UINT>(lists.size()), lists.data());
    }
}

u64 CommandQueue::Signal() {
    const u64 value = m_nextFenceValue++;
    NOVA_HR_VERIFY(m_queue->Signal(m_fence.Get(), value));
    return value;
}

bool CommandQueue::IsFenceComplete(u64 value) const {
    return m_fence->GetCompletedValue() >= value;
}

u64 CommandQueue::CompletedValue() const {
    return m_fence->GetCompletedValue();
}

void CommandQueue::WaitForFence(u64 value) {
    if (IsFenceComplete(value)) {
        return;
    }
    NOVA_HR_VERIFY(m_fence->SetEventOnCompletion(value, m_fenceEvent));
    WaitForSingleObject(m_fenceEvent, INFINITE);
}

void CommandQueue::Flush() {
    WaitForFence(Signal());
}

} // namespace nova::dx12
