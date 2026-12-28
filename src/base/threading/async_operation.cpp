// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "async_operation.hpp"

#include "base/testing/test_framework.hpp"

struct AsyncOperationTestRequest {
    u32 value;
    String text; // Added to the result's units digit, if set.
    Atomic<bool>* gate; // The work waits until this is true, if set.
    Atomic<u32>* num_runs;
    Atomic<u32>* num_releases;
};

static u32 TestWork(AsyncOperationTestRequest const& request) {
    if (request.gate)
        while (!request.gate->Load(LoadMemoryOrder::Acquire))
            YieldThisThread();
    if (request.num_runs) request.num_runs->FetchAdd(1, RmwMemoryOrder::AcquireRelease);
    return (request.value * 10) + (u32)request.text.size;
}

static void TestRelease(AsyncOperationTestRequest const& request) {
    if (request.num_releases) request.num_releases->FetchAdd(1, RmwMemoryOrder::AcquireRelease);
}

using TestOperation = AsyncOperation<AsyncOperationTestRequest, u32>;

static void SubmitRequest(TestOperation& op, ThreadPool& pool, AsyncOperationTestRequest const& request) {
    auto& pending = NewRequest(op);
    pending.request = request;
    Submit(op, pool, pending);
}

static void
WaitAndCollectAll(TestOperation& op, ThreadPool& pool, ArrayList<u32>& results, Allocator& allocator) {
    while (op.in_flight) {
        op.in_flight->future.WaitUntilProducerDone();
        if (auto completed = TryCollect(op, pool)) Append(results, allocator, completed->result);
    }
}

TEST_CASE(TestAsyncOperation) {
    ThreadPool pool;
    pool.Init("test", 2u);
    ArrayList<u32> results {};

    SUBCASE("in order: every request runs, in submission order") {
        TestOperation op {.policy = AsyncOperationPolicy::InOrder, .work = TestWork, .wake = []() {}};
        Atomic<bool> gate {false};
        SubmitRequest(op, pool, {.value = 1, .gate = &gate});
        SubmitRequest(op, pool, {.value = 2});
        SubmitRequest(op, pool, {.value = 3});
        REQUIRE(PendingRequest(op));
        CHECK_EQ(PendingRequest(op)->value, 3u);
        gate.Store(true, StoreMemoryOrder::Release);

        WaitAndCollectAll(op, pool, results, tester.scratch_arena);
        REQUIRE_EQ(results.size, 3u);
        CHECK_EQ(results[0], 10u);
        CHECK_EQ(results[1], 20u);
        CHECK_EQ(results[2], 30u);
        CHECK(!PendingRequest(op));
        Shutdown(op, pool);
    }

    SUBCASE("newest wins: superseded requests are dropped") {
        TestOperation op {.policy = AsyncOperationPolicy::NewestWins, .work = TestWork, .wake = []() {}};
        Atomic<bool> gate {false};
        Atomic<u32> num_runs {0};
        SubmitRequest(op, pool, {.value = 1, .gate = &gate, .num_runs = &num_runs});
        SubmitRequest(op, pool, {.value = 2, .num_runs = &num_runs});
        SubmitRequest(op, pool, {.value = 3, .num_runs = &num_runs});
        REQUIRE(PendingRequest(op));
        CHECK_EQ(PendingRequest(op)->value, 3u);
        gate.Store(true, StoreMemoryOrder::Release);

        WaitAndCollectAll(op, pool, results, tester.scratch_arena);
        REQUIRE_EQ(results.size, 1u);
        CHECK_EQ(results[0], 30u);
        CHECK_EQ(num_runs.Load(LoadMemoryOrder::Acquire), 2u); // Request 2 never started.
        Shutdown(op, pool);
    }

    SUBCASE("discard pending") {
        TestOperation op {.policy = AsyncOperationPolicy::NewestWins, .work = TestWork, .wake = []() {}};
        Atomic<bool> gate {false};
        SubmitRequest(op, pool, {.value = 1, .gate = &gate});
        SubmitRequest(op, pool, {.value = 2});
        DiscardPending(op);
        CHECK(!PendingRequest(op));
        gate.Store(true, StoreMemoryOrder::Release);

        WaitAndCollectAll(op, pool, results, tester.scratch_arena);
        CHECK_EQ(results.size, 0u);
        Shutdown(op, pool);
    }

    SUBCASE("a request's arena keeps its data alive until after it's collected") {
        TestOperation op {.policy = AsyncOperationPolicy::InOrder, .work = TestWork, .wake = []() {}};
        for (auto const text : Array {"a"_s, "bb"_s, "ccc"_s}) {
            auto& pending = NewRequest(op);
            pending.request = {.value = 1, .text = pending.arena.Clone(text)};
            Submit(op, pool, pending);
        }
        op.in_flight->future.WaitUntilProducerDone();
        auto const completed = TryCollect(op, pool);
        REQUIRE(completed);
        CHECK_EQ(completed->request.text, "a"_s);
        CHECK_EQ(completed->result, 11u);
        Shutdown(op, pool);
    }

    SUBCASE("wake is called when a result is ready") {
        static Atomic<u32> num_wakes {0};
        num_wakes.Store(0, StoreMemoryOrder::Release);
        TestOperation op {
            .policy = AsyncOperationPolicy::InOrder,
            .work = TestWork,
            .wake = []() { num_wakes.FetchAdd(1, RmwMemoryOrder::AcquireRelease); },
        };
        SubmitRequest(op, pool, {.value = 1});
        WaitAndCollectAll(op, pool, results, tester.scratch_arena);
        CHECK_EQ(num_wakes.Load(LoadMemoryOrder::Acquire), 1u);
        Shutdown(op, pool);
    }

    SUBCASE("shutdown: in order finishes everything, newest wins cancels the queue") {
        Atomic<u32> num_runs {0};
        {
            TestOperation op {.policy = AsyncOperationPolicy::InOrder, .work = TestWork, .wake = []() {}};
            for (auto const value : Range(5u))
                SubmitRequest(op, pool, {.value = value, .num_runs = &num_runs});
            Shutdown(op, pool);
            CHECK_EQ(num_runs.Load(LoadMemoryOrder::Acquire), 5u);
        }
        num_runs.Store(0, StoreMemoryOrder::Release);
        {
            TestOperation op {.policy = AsyncOperationPolicy::NewestWins, .work = TestWork, .wake = []() {}};
            Atomic<bool> gate {false};
            SubmitRequest(op, pool, {.value = 1, .gate = &gate, .num_runs = &num_runs});
            SubmitRequest(op, pool, {.value = 2, .num_runs = &num_runs});
            gate.Store(true, StoreMemoryOrder::Release);
            Shutdown(op, pool);
            CHECK_LTE(num_runs.Load(LoadMemoryOrder::Acquire), 1u);
        }
    }

    SUBCASE("concurrent: requests don't wait for each other") {
        TestOperation op {.policy = AsyncOperationPolicy::Concurrent, .work = TestWork, .wake = []() {}};
        Atomic<bool> gate {false};
        SubmitRequest(op, pool, {.value = 1, .gate = &gate});
        SubmitRequest(op, pool, {.value = 2});
        SubmitRequest(op, pool, {.value = 3});

        while (results.size != 2)
            if (auto completed = TryCollect(op, pool))
                Append(results, tester.scratch_arena, completed->result);
            else
                YieldThisThread();
        CHECK_EQ(results[0] + results[1], 50u);
        REQUIRE(PendingRequest(op));
        CHECK_EQ(PendingRequest(op)->value, 1u);

        gate.Store(true, StoreMemoryOrder::Release);
        WaitAndCollectAll(op, pool, results, tester.scratch_arena);
        REQUIRE_EQ(results.size, 3u);
        CHECK_EQ(results[2], 10u);
        CHECK(!PendingRequest(op));
        Shutdown(op, pool);
    }

    SUBCASE("concurrent: shutdown with uncollected requests") {
        TestOperation op {.policy = AsyncOperationPolicy::Concurrent, .work = TestWork, .wake = []() {}};
        Atomic<u32> num_runs {0};
        for (auto const value : Range(8u))
            SubmitRequest(op, pool, {.value = value, .num_runs = &num_runs});
        Shutdown(op, pool);
        CHECK_LTE(num_runs.Load(LoadMemoryOrder::Acquire), 8u);
        CHECK(!op.in_flight);
    }

    SUBCASE("release is called once for every request, whatever became of it") {
        TestOperation op {
            .policy = AsyncOperationPolicy::NewestWins,
            .work = TestWork,
            .wake = []() {},
            .release = TestRelease,
        };
        Atomic<bool> gate {false};
        Atomic<u32> num_releases {0};
        SubmitRequest(op, pool, {.value = 1, .gate = &gate, .num_releases = &num_releases}); // Discarded.
        SubmitRequest(op, pool, {.value = 2, .num_releases = &num_releases}); // Replaced while queued.
        SubmitRequest(op, pool, {.value = 3, .num_releases = &num_releases}); // Collected.
        CHECK_EQ(num_releases.Load(LoadMemoryOrder::Acquire), 1u);
        gate.Store(true, StoreMemoryOrder::Release);

        WaitAndCollectAll(op, pool, results, tester.scratch_arena);
        REQUIRE_EQ(results.size, 1u);
        CHECK_EQ(num_releases.Load(LoadMemoryOrder::Acquire), 2u); // The collected request is still valid.

        SubmitRequest(op, pool, {.value = 4, .num_releases = &num_releases}); // Shut down.
        Shutdown(op, pool);
        CHECK_EQ(num_releases.Load(LoadMemoryOrder::Acquire), 4u);
    }

    return k_success;
}

TEST_REGISTRATION(RegisterAsyncOperationTests) { REGISTER_TEST(TestAsyncOperation); }
