#pragma once

#include <algorithm>
#include <atomic>
#include <functional>
#include <memory>

#include "Core/Types.h"
#include "Jobs/JobSystem.h"

namespace nova::jobs {

// Calls fn(0) ... fn(count - 1), spread over the calling thread and idle workers, and returns when all
// are done. For work the caller needs right away: it does not wait for busy workers (whatever they do
// not take, it does itself), nor does it get anything else to do in the meantime, as Wait() may.
inline void ParallelFor(JobSystem& jobs, u32 count, const std::function<void(u32)>& fn) {
    if (count <= 1) {
        if (count == 1) {
            fn(0);
        }
        return;
    }
    struct Shared {
        std::atomic<u32> next{0};
        std::atomic<u32> done{0};
        u32 count = 0;
        const std::function<void(u32)>* fn = nullptr;
    };
    auto shared = std::make_shared<Shared>();
    shared->count = count;
    shared->fn = &fn; // only used for an index, and we stay until all of those are done
    const auto work = [](Shared& s) {
        for (u32 i = s.next.fetch_add(1); i < s.count; i = s.next.fetch_add(1)) {
            (*s.fn)(i);
            if (s.done.fetch_add(1) + 1 == s.count) {
                s.done.notify_one();
            }
        }
    };
    const u32 helpers = std::min(jobs.WorkerCount(), count - 1);
    for (u32 i = 0; i < helpers; ++i) {
        jobs.Submit(
            [shared, work] {
                if (shared->next.load() < shared->count) {
                    const UrgentWork urgent; // the caller waits for what we take
                    work(*shared);
                }
            },
            {}, JobPriority::High);
    }
    work(*shared);
    for (u32 done = shared->done.load(); done < count; done = shared->done.load()) {
        shared->done.wait(done);
    }
}

} // namespace nova::jobs
