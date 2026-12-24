#include <catch2/catch_test_macros.hpp>

#include <array>
#include <atomic>
#include <mutex>
#include <vector>

#include "Jobs/JobSystem.h"
#include "Jobs/ParallelFor.h"
#include "Jobs/ParallelTeam.h"

using namespace nova::jobs;

TEST_CASE("All submitted jobs run exactly once", "[jobs]") {
    JobSystem jobs(4);
    std::atomic<int> counter{0};
    for (int i = 0; i < 1000; ++i) {
        jobs.Submit([&] { counter.fetch_add(1); });
    }
    jobs.WaitIdle();
    CHECK(counter.load() == 1000);
    CHECK(jobs.JobsOutstanding() == 0);
    CHECK(jobs.JobsCompleted() == 1000);
}

TEST_CASE("Dependencies run before dependents", "[jobs]") {
    JobSystem jobs(4);
    std::mutex mutex;
    std::vector<char> order;
    auto record = [&](char c) {
        std::lock_guard lock(mutex);
        order.push_back(c);
    };

    // Diamond: A -> (B, C) -> D
    const JobHandle a = jobs.Submit([&] { record('A'); });
    const std::array<JobHandle, 1> afterA = {a};
    const JobHandle b = jobs.Submit([&] { record('B'); }, afterA);
    const JobHandle c = jobs.Submit([&] { record('C'); }, afterA);
    const std::array<JobHandle, 2> afterBC = {b, c};
    const JobHandle d = jobs.Submit([&] { record('D'); }, afterBC);

    jobs.Wait(d);
    REQUIRE(order.size() == 4);
    CHECK(order.front() == 'A');
    CHECK(order.back() == 'D');
    CHECK(a.IsComplete());
    CHECK(b.IsComplete());
    CHECK(c.IsComplete());
}

TEST_CASE("A long dependency chain runs in order", "[jobs]") {
    JobSystem jobs(3);
    std::vector<int> values;
    values.reserve(500);
    JobHandle previous;
    for (int i = 0; i < 500; ++i) {
        const std::array<JobHandle, 1> deps = {previous};
        previous = jobs.Submit([&values, i] { values.push_back(i); }, deps); // serialized by the chain
    }
    jobs.Wait(previous);
    REQUIRE(values.size() == 500);
    for (int i = 0; i < 500; ++i) {
        CHECK(values[static_cast<size_t>(i)] == i);
    }
}

TEST_CASE("Depending on a finished job or an empty handle does not block", "[jobs]") {
    JobSystem jobs(2);
    const JobHandle first = jobs.Submit([] {});
    jobs.Wait(first);
    REQUIRE(first.IsComplete());

    std::atomic<bool> ran{false};
    const std::array<JobHandle, 2> deps = {first, JobHandle{}};
    jobs.Wait(jobs.Submit([&] { ran = true; }, deps));
    CHECK(ran.load());
    CHECK(JobHandle{}.IsComplete());
}

TEST_CASE("Jobs can submit jobs, and the destructor waits for all of them", "[jobs]") {
    std::atomic<int> counter{0};
    {
        JobSystem jobs(2);
        for (int i = 0; i < 50; ++i) {
            jobs.Submit([&] {
                counter.fetch_add(1);
                jobs.Submit([&] { counter.fetch_add(1); }, {}, JobPriority::High);
            });
        }
    } // ~JobSystem
    CHECK(counter.load() == 100);
}

TEST_CASE("Waiting with a single worker still makes progress (the waiter helps)", "[jobs]") {
    JobSystem jobs(1);
    std::atomic<int> counter{0};
    std::vector<JobHandle> handles;
    for (int i = 0; i < 64; ++i) {
        handles.push_back(jobs.Submit([&] { counter.fetch_add(1); }));
    }
    for (const JobHandle& h : handles) {
        jobs.Wait(h);
    }
    CHECK(counter.load() == 64);
}

TEST_CASE("A parallel team runs every item of every loop exactly once, helpers or not", "[jobs]") {
    for (const nova::u32 helpers : {0u, 3u}) {
        JobSystem jobs(3);
        for (int round = 0; round < 50; ++round) {
            ParallelTeam team(jobs, helpers);
            for (nova::u32 loop = 0; loop < 40; ++loop) {
                std::vector<nova::u32> hits(1 + loop * 7, 0); // plain ints: each item has one owner
                team.For(static_cast<nova::u32>(hits.size()), [&](nova::u32 i) { hits[i] += loop + 1; });
                for (const nova::u32 h : hits) {
                    REQUIRE(h == loop + 1);
                }
            }
        }
    }
}

TEST_CASE("ParallelFor does everything once, also while the workers are busy", "[jobs]") {
    JobSystem jobs(3);
    for (const bool busy : {false, true}) {
        std::atomic<bool> release{false};
        if (busy) {
            for (int i = 0; i < 3; ++i) {
                jobs.Submit([&] { release.wait(false); });
            }
        }
        for (const nova::u32 count : {0u, 1u, 2u, 500u}) {
            std::vector<std::atomic<int>> calls(count);
            ParallelFor(jobs, count, [&](nova::u32 i) { calls[i].fetch_add(1); });
            bool once = true;
            for (const auto& c : calls) {
                once = once && c.load() == 1;
            }
            CHECK(once);
        }
        release = true;
        release.notify_all();
        jobs.WaitIdle();
    }
}
