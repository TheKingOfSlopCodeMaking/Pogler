#pragma once

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <thread>
#include <vector>

#include "Core/Types.h"

namespace nova::jobs {

enum class JobPriority : u8 {
    High,   // latency-sensitive work (e.g. re-meshing after an edit)
    Normal, // bulk work (e.g. background generation)
};

using JobFunction = std::move_only_function<void()>;

namespace detail {
struct Job;
}

// Refers to a submitted job. Copyable; a default-constructed handle counts as complete.
// While it exists, the current worker thread runs at the main thread's priority: for work the main
// thread is waiting for right now. Workers otherwise give way to it. Only for worker threads.
class UrgentWork {
public:
    UrgentWork();
    ~UrgentWork();
    UrgentWork(const UrgentWork&) = delete;
    UrgentWork& operator=(const UrgentWork&) = delete;
};

class JobHandle {
public:
    JobHandle() = default;

    [[nodiscard]] bool IsValid() const { return m_job != nullptr; }
    [[nodiscard]] bool IsComplete() const;

private:
    friend class JobSystem;
    explicit JobHandle(std::shared_ptr<detail::Job> job) : m_job(std::move(job)) {}

    std::shared_ptr<detail::Job> m_job;
};

// A fixed pool of worker threads running dependency-aware jobs.
//
// - Submit() queues a function. It runs once every dependency has completed; dependencies
//   that already finished are ignored.
// - Jobs are coarse (a chunk, a mesh, a file), so one mutex-protected queue per priority is
//   enough; per-thread work stealing can replace it if profiling ever shows contention.
// - Wait() lets the waiting thread run queued jobs while it waits, so waiting from the main
//   thread never wastes a core and cannot deadlock on a job it is waiting for.
// - Jobs must not throw: an escaping exception is a fatal error (engine code reports errors as
//   values). A job may submit further jobs.
// - The destructor waits for every submitted job to finish, then joins the workers. Owners of
//   data that jobs reference must wait for those jobs before destroying it.
class JobSystem {
public:
    // workerCount 0 = DefaultWorkerCount().
    explicit JobSystem(u32 workerCount = 0);
    ~JobSystem();

    JobSystem(const JobSystem&) = delete;
    JobSystem& operator=(const JobSystem&) = delete;

    JobHandle Submit(JobFunction function, std::span<const JobHandle> dependencies = {},
                     JobPriority priority = JobPriority::Normal);

    void Wait(const JobHandle& handle);
    void WaitIdle();

    [[nodiscard]] u32 WorkerCount() const { return static_cast<u32>(m_workers.size()); }
    [[nodiscard]] u64 JobsCompleted() const { return m_completed.load(std::memory_order_relaxed); }
    [[nodiscard]] u64 JobsOutstanding() const { return m_outstanding.load(std::memory_order_relaxed); }

    // Hardware threads minus one (the main thread keeps a core), at least one.
    static u32 DefaultWorkerCount();

private:
    void WorkerMain(u32 index);
    bool TryRunOne();
    void Run(const std::shared_ptr<detail::Job>& job);
    void Enqueue(std::shared_ptr<detail::Job> job);
    void Finish(detail::Job& job);

    std::mutex m_mutex;
    std::condition_variable m_workAvailable;
    std::condition_variable m_idle;
    std::deque<std::shared_ptr<detail::Job>> m_highQueue;
    std::deque<std::shared_ptr<detail::Job>> m_normalQueue;
    bool m_stopping = false;

    std::atomic<u64> m_outstanding{0}; // submitted and not yet finished
    std::atomic<u64> m_completed{0};

    std::vector<std::jthread> m_workers; // last member: threads start after everything else exists
};

} // namespace nova::jobs
