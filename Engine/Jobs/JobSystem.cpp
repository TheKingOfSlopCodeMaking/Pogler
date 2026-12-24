#include "Jobs/JobSystem.h"

#include <algorithm>
#include <exception>
#include <format>
#include <string>

#include "Core/Assert.h"
#include "Core/Log.h"

#if defined(_WIN32)
#include <Windows.h>
#endif

namespace nova::jobs {
namespace detail {

struct Job {
    JobFunction function;
    JobPriority priority = JobPriority::Normal;
    // Unfinished dependencies, plus one "submission guard" released at the end of Submit().
    std::atomic<u32> pendingDependencies{1};
    std::atomic<bool> done{false};

    std::mutex mutex; // guards finished + dependents
    bool finished = false;
    std::vector<std::shared_ptr<Job>> dependents;
};

} // namespace detail

UrgentWork::UrgentWork() {
#if defined(_WIN32)
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_NORMAL);
#endif
}

UrgentWork::~UrgentWork() {
#if defined(_WIN32)
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#endif
}

bool JobHandle::IsComplete() const {
    return !m_job || m_job->done.load(std::memory_order_acquire);
}

u32 JobSystem::DefaultWorkerCount() {
    const u32 hardware = std::thread::hardware_concurrency();
    return std::max(1u, hardware > 1 ? hardware - 1 : 1u);
}

JobSystem::JobSystem(u32 workerCount) {
    const u32 count = workerCount == 0 ? DefaultWorkerCount() : workerCount;
    m_workers.reserve(count);
    for (u32 i = 0; i < count; ++i) {
        m_workers.emplace_back([this, i] { WorkerMain(i); });
    }
    NOVA_LOG_INFO("Job system: {} worker threads", count);
}

JobSystem::~JobSystem() {
    WaitIdle();
    {
        std::lock_guard lock(m_mutex);
        m_stopping = true;
    }
    m_workAvailable.notify_all();
    m_workers.clear(); // jthread joins
}

JobHandle JobSystem::Submit(JobFunction function, std::span<const JobHandle> dependencies, JobPriority priority) {
    NOVA_ASSERT(function);
    auto job = std::make_shared<detail::Job>();
    job->function = std::move(function);
    job->priority = priority;
    m_outstanding.fetch_add(1, std::memory_order_relaxed);

    for (const JobHandle& dependency : dependencies) {
        if (!dependency.m_job) {
            continue;
        }
        detail::Job& dep = *dependency.m_job;
        std::lock_guard lock(dep.mutex);
        if (!dep.finished) {
            job->pendingDependencies.fetch_add(1, std::memory_order_relaxed);
            dep.dependents.push_back(job);
        }
    }

    // Release the submission guard; if every dependency was already done, the job is ready.
    if (job->pendingDependencies.fetch_sub(1, std::memory_order_acq_rel) == 1) {
        Enqueue(job);
    }
    return JobHandle(std::move(job));
}

void JobSystem::Wait(const JobHandle& handle) {
    while (!handle.IsComplete()) {
        if (!TryRunOne()) {
            // Nothing runnable here: the job (or one it depends on) is on a worker.
            handle.m_job->done.wait(false, std::memory_order_acquire);
        }
    }
}

void JobSystem::WaitIdle() {
    while (m_outstanding.load(std::memory_order_acquire) != 0) {
        if (!TryRunOne()) {
            std::unique_lock lock(m_mutex);
            m_idle.wait(lock, [this] {
                return m_outstanding.load(std::memory_order_acquire) == 0 || !m_highQueue.empty() ||
                       !m_normalQueue.empty();
            });
        }
    }
}

void JobSystem::WorkerMain(u32 index) {
#if defined(_WIN32)
    const std::wstring name = std::format(L"NOVA Worker {}", index);
    SetThreadDescription(GetCurrentThread(), name.c_str());
    // There are as many workers as the processor runs threads: when all are busy, the frame and the
    // physics steps, which something waits for, go first.
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#else
    (void)index;
#endif
    for (;;) {
        std::shared_ptr<detail::Job> job;
        {
            std::unique_lock lock(m_mutex);
            m_workAvailable.wait(lock, [this] { return m_stopping || !m_highQueue.empty() || !m_normalQueue.empty(); });
            if (m_highQueue.empty() && m_normalQueue.empty()) {
                return; // stopping and drained
            }
            auto& queue = m_highQueue.empty() ? m_normalQueue : m_highQueue;
            job = std::move(queue.front());
            queue.pop_front();
        }
        Run(job);
    }
}

bool JobSystem::TryRunOne() {
    std::shared_ptr<detail::Job> job;
    {
        std::lock_guard lock(m_mutex);
        auto& queue = m_highQueue.empty() ? m_normalQueue : m_highQueue;
        if (queue.empty()) {
            return false;
        }
        job = std::move(queue.front());
        queue.pop_front();
    }
    Run(job);
    return true;
}

void JobSystem::Run(const std::shared_ptr<detail::Job>& job) {
    try {
        job->function();
    } catch (const std::exception& ex) {
        Fatal(std::format("Job threw an exception: {}", ex.what()));
    } catch (...) {
        Fatal("Job threw a non-standard exception");
    }
    Finish(*job);
}

void JobSystem::Enqueue(std::shared_ptr<detail::Job> job) {
    {
        std::lock_guard lock(m_mutex);
        (job->priority == JobPriority::High ? m_highQueue : m_normalQueue).push_back(std::move(job));
    }
    m_workAvailable.notify_one();
    m_idle.notify_all(); // a helping waiter may pick it up
}

void JobSystem::Finish(detail::Job& job) {
    job.function = nullptr; // release captured state before anyone observes completion

    std::vector<std::shared_ptr<detail::Job>> dependents;
    {
        std::lock_guard lock(job.mutex);
        job.finished = true;
        dependents.swap(job.dependents);
    }
    job.done.store(true, std::memory_order_release);
    job.done.notify_all();

    for (auto& dependent : dependents) {
        if (dependent->pendingDependencies.fetch_sub(1, std::memory_order_acq_rel) == 1) {
            Enqueue(std::move(dependent));
        }
    }

    m_completed.fetch_add(1, std::memory_order_relaxed);
    if (m_outstanding.fetch_sub(1, std::memory_order_acq_rel) == 1) {
        std::lock_guard lock(m_mutex); // pairs with the predicate check in WaitIdle
        m_idle.notify_all();
    }
}

} // namespace nova::jobs
