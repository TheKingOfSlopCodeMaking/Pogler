#include "Renderer/FramePresenter.h"

#include <algorithm>
#include <chrono>

#include "Core/Log.h"

namespace nova {
namespace {

using Clock = std::chrono::steady_clock;
using Seconds = std::chrono::duration<f64>;

// Waits on the CPU for a fence, with an event of its own (the queue's belongs to the render thread).
void WaitFor(ID3D12Fence* fence, u64 value, HANDLE event) {
    if (fence->GetCompletedValue() < value) {
        NOVA_HR_VERIFY(fence->SetEventOnCompletion(value, event));
        WaitForSingleObject(event, INFINITE);
    }
}

// The scheduler is a millisecond late at times: the last bit is waited for awake.
void SleepUntil(Clock::time_point moment, HANDLE timer) {
    constexpr f64 kAwake = 0.0004;
    const f64 left = Seconds(moment - Clock::now()).count() - kAwake;
    if (left > 0.0) {
        LARGE_INTEGER due{};
        due.QuadPart = -static_cast<LONGLONG>(left * 1e7); // 100 ns; negative = from now on
        if (timer && SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) {
            WaitForSingleObject(timer, 100);
        } else {
            Sleep(static_cast<DWORD>(left * 1000.0));
        }
    }
    while (Clock::now() < moment) {
        YieldProcessor();
    }
}

} // namespace

Result<std::unique_ptr<FramePresenter>> FramePresenter::Create(ID3D12Device* device, dx12::CommandQueue& queue, dx12::SwapChain& swapChain) {
    auto presenter = std::unique_ptr<FramePresenter>(new FramePresenter(queue, swapChain));
    D3D12_COMMAND_QUEUE_DESC desc{};
    desc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT; // a swap chain takes no other
    desc.Priority = D3D12_COMMAND_QUEUE_PRIORITY_HIGH;
    NOVA_HR_TRY(device->CreateCommandQueue(&desc, IID_PPV_ARGS(&presenter->m_queue)));
    dx12::SetDebugName(presenter->m_queue.Get(), L"NOVA Presenter Queue");
    for (Copy& copy : presenter->m_copies) {
        NOVA_HR_TRY(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&copy.allocator)));
        dx12::SetDebugName(copy.allocator.Get(), L"NOVA Presenter Allocator");
    }
    NOVA_HR_TRY(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, presenter->m_copies[0].allocator.Get(), nullptr,
                                          IID_PPV_ARGS(&presenter->m_list)));
    dx12::SetDebugName(presenter->m_list.Get(), L"NOVA Presenter CommandList");
    NOVA_HR_TRY(presenter->m_list->Close());
    NOVA_HR_TRY(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&presenter->m_fence)));
    presenter->m_event = CreateEventExW(nullptr, nullptr, 0, EVENT_ALL_ACCESS);
    presenter->m_drainEvent = CreateEventExW(nullptr, nullptr, 0, EVENT_ALL_ACCESS);
    if (!presenter->m_event || !presenter->m_drainEvent) {
        return MakeError("CreateEventExW failed: {}", dx12::HResultToString(HRESULT_FROM_WIN32(GetLastError())));
    }
#ifdef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
    presenter->m_timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
#endif
    if (auto taken = swapChain.SetPresentQueue(presenter->m_queue.Get()); !taken) {
        return std::unexpected(taken.error());
    }
    presenter->m_thread = std::jthread([p = presenter.get()](const std::stop_token& stop) { p->Run(stop); });
    return presenter;
}

FramePresenter::~FramePresenter() {
    if (m_thread.joinable()) {
        Drain();
        m_thread.request_stop();
        m_thread.join();
        if (auto given = m_swapChain.SetPresentQueue(nullptr); !given) {
            NOVA_LOG_WARN("{}", given.error().message);
        }
    }
    if (m_event) {
        CloseHandle(m_event);
    }
    if (m_drainEvent) {
        CloseHandle(m_drainEvent);
    }
    if (m_timer) {
        CloseHandle(m_timer);
    }
}

u32 FramePresenter::WaitForRoom() {
    std::unique_lock lock(m_mutex);
    const u32 slot = static_cast<u32>(m_handedOver % kSlots);
    m_changed.wait(lock, [&] { return !m_frames[slot]; });
    return slot;
}

void FramePresenter::Show(const Frame& frame) {
    {
        const std::scoped_lock lock(m_mutex);
        m_frames[m_handedOver % kSlots] = frame;
        ++m_handedOver;
    }
    m_changed.notify_all();
}

void FramePresenter::Drain() {
    std::unique_lock lock(m_mutex);
    m_changed.wait(lock, [&] { return m_shown == m_handedOver; });
    if (SUCCEEDED(m_status)) {
        WaitFor(m_fence.Get(), m_fenceValue, m_drainEvent); // the thread is idle now; the GPU may still present
    }
}

void FramePresenter::Run(const std::stop_token& stop) {
    SetThreadDescription(GetCurrentThread(), L"NOVA Presenter");
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST); // it sleeps nearly all the time
    std::optional<Clock::time_point> last; // when the last frame was finished
    f64 frameSeconds = 0.0;                // how long one takes, smoothed
    while (true) {
        Frame frame;
        {
            std::unique_lock lock(m_mutex);
            if (!m_changed.wait(lock, stop, [&] { return m_shown < m_handedOver; })) {
                return;
            }
            frame = *m_frames[m_shown % kSlots];
        }
        WaitFor(m_renderQueue.Fence(), frame.fence, m_event);
        const Clock::time_point finished = Clock::now();
        if (last) {
            // A single stall says little about the next frame, so it counts as twice the usual time at most; a new
            // pace is taken over within a few frames.
            const f64 took = Seconds(finished - *last).count();
            frameSeconds = frameSeconds == 0.0 ? took : frameSeconds + (std::min(took, frameSeconds * 2.0) - frameSeconds) * 0.2;
        }
        last = finished;

        const f64 step = frameSeconds / (frame.generatedCount + 1);
        Clock::time_point begun;
        for (u32 i = 0; i < frame.generatedCount; ++i) {
            Present(frame.generated[i], frame.vsync);
            if (i == 0) {
                begun = Clock::now(); // not `finished`: if it had to wait for a free buffer, the others follow at the same distance
            }
            if (!frame.vsync) { // with it, the screen sets the pace
                SleepUntil(begun + std::chrono::duration_cast<Clock::duration>(Seconds(step * (i + 1))), m_timer);
            }
        }
        if (const u64 read = Present(frame.drawn, frame.vsync); SUCCEEDED(m_status)) {
            WaitFor(m_fence.Get(), read, m_event); // the pictures may be written again
        }
        {
            const std::scoped_lock lock(m_mutex);
            m_frames[m_shown % kSlots].reset();
            ++m_shown;
        }
        m_changed.notify_all();
    }
}

u64 FramePresenter::Present(ID3D12Resource* picture, bool vsync) {
    if (FAILED(m_status)) {
        return 0; // the device is lost, the render thread will notice
    }
    m_swapChain.WaitForNextFrame();
    Copy& copy = m_copies[m_nextCopy++ % m_copies.size()];
    WaitFor(m_fence.Get(), copy.done, m_event);
    NOVA_HR_VERIFY(copy.allocator->Reset());
    NOVA_HR_VERIFY(m_list->Reset(copy.allocator.Get(), nullptr));
    ID3D12Resource* target = m_swapChain.BackBuffer(m_swapChain.CurrentBackBufferIndex());
    const auto toCopy = CD3DX12_RESOURCE_BARRIER::Transition(target, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_DEST);
    const auto toPresent = CD3DX12_RESOURCE_BARRIER::Transition(target, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PRESENT);
    m_list->ResourceBarrier(1, &toCopy);
    m_list->CopyResource(target, picture);
    m_list->ResourceBarrier(1, &toPresent);
    NOVA_HR_VERIFY(m_list->Close());
    ID3D12CommandList* lists[] = {m_list.Get()};
    m_queue->ExecuteCommandLists(1, lists);
    const u64 read = ++m_fenceValue;
    const HRESULT copied = m_queue->Signal(m_fence.Get(), read);
    const HRESULT shown = m_swapChain.Present(vsync);
    copy.done = ++m_fenceValue;
    const HRESULT signalled = m_queue->Signal(m_fence.Get(), copy.done);
    for (const HRESULT result : {copied, shown, signalled}) {
        if (FAILED(result)) {
            m_status = result;
            return 0;
        }
    }
    ++m_presented;
    return read;
}

} // namespace nova
