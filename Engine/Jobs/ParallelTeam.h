#pragma once

#include <atomic>
#include <memory>
#include <thread>

#include "Core/Types.h"
#include "Jobs/JobSystem.h"

namespace nova::jobs {

// Many short parallel loops in a row, for work that needs a barrier every few hundred microseconds
// (a simulation's substeps), which is too fine for one job per loop.
//
// The creating thread leads: For() hands out the items of one loop and returns when all are done.
// Helper jobs join whenever a worker gets to them and spin between loops; the leader never waits for
// a helper that has not started, so a busy job system only means less help. Helpers leave when the
// team is destroyed (which does not wait for them: they share ownership of the state).
class ParallelTeam {
public:
    ParallelTeam(JobSystem& jobs, u32 helpers) : m_state(std::make_shared<State>()) {
        for (u32 i = 0; i < helpers; ++i) {
            jobs.Submit([state = m_state] { Help(*state); }, {}, JobPriority::High);
        }
    }
    ~ParallelTeam() { m_state->stop.store(true, std::memory_order_release); }
    ParallelTeam(const ParallelTeam&) = delete;
    ParallelTeam& operator=(const ParallelTeam&) = delete;

    // Calls function(i) for every i < count (count < 65,536), in any order, on any member.
    template <typename Function>
    void For(u32 count, const Function& function) {
        if (count == 0) {
            return;
        }
        State& s = *m_state;
        s.context = &function;
        s.call = [](const void* context, u32 i) { (*static_cast<const Function*>(context))(i); };
        s.done.store(0, std::memory_order_relaxed);
        const u64 loop = (s.ticket.load(std::memory_order_relaxed) >> 32) + 1;
        s.ticket.store((loop << 32) | (u64{count} << 16), std::memory_order_release);
        while (Claim(s)) {
        }
        for (u32 spins = 0; s.done.load(std::memory_order_acquire) != count; ++spins) {
            if (spins > 200) {
                std::this_thread::yield();
            }
        }
    }

private:
    struct State {
        // Loop number << 32 | items << 16 | next item. One atomic, so an item can only be claimed from
        // the loop it belongs to; `call` and `context` stay valid until all claimed items are done.
        std::atomic<u64> ticket{0};
        std::atomic<u32> done{0};
        std::atomic<bool> stop{false};
        void (*call)(const void*, u32) = nullptr;
        const void* context = nullptr;
    };

    static bool Claim(State& s) {
        u64 t = s.ticket.load(std::memory_order_acquire);
        while ((t & 0xFFFF) < ((t >> 16) & 0xFFFF)) {
            if (s.ticket.compare_exchange_weak(t, t + 1, std::memory_order_acq_rel, std::memory_order_acquire)) {
                s.call(s.context, static_cast<u32>(t & 0xFFFF));
                s.done.fetch_add(1, std::memory_order_acq_rel);
                return true;
            }
        }
        return false;
    }
    static void Help(State& s) {
        for (u32 idle = 0; !s.stop.load(std::memory_order_acquire);) {
            idle = Claim(s) ? 0 : idle + 1;
            if (idle > 200) {
                std::this_thread::yield();
            }
        }
    }

    std::shared_ptr<State> m_state;
};

} // namespace nova::jobs
