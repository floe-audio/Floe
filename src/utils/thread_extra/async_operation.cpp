// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "async_operation.hpp"

#include "tests/framework.hpp"

struct AsyncOperationTestRequest {
    u32 value;
    Atomic<bool>* gate; // The work waits until this is true, if set.
    Atomic<u32>* num_runs;
};

static u32 TestWork(AsyncOperationTestRequest const& request) {
    if (request.gate)
        while (!request.gate->Load(LoadMemoryOrder::Acquire))
            YieldThisThread();
    if (request.num_runs) request.num_runs->FetchAdd(1, RmwMemoryOrder::AcquireRelease);
    return request.value * 10;
}

using TestOperation = AsyncOperation<AsyncOperationTestRequest, u32>;

static void
WaitAndCollectAll(TestOperation& op, ThreadPool& pool, ArrayList<u32>& results, Allocator& allocator) {
    while (true) {
        op.future.WaitUntilProducerDone();
        if (auto completed = TryCollect(op, pool)) Append(results, allocator, completed->result);
        if (op.future.IsInactive() && !op.queued.size) break;
    }
}

TEST_CASE(TestAsyncOperation) {
    ThreadPool pool;
    pool.Init("test", 2u);
    ArrayList<u32> results {};

    SUBCASE("in order: every request runs, in submission order") {
        TestOperation op {.policy = AsyncOperationPolicy::InOrder, .work = TestWork, .wake = []() {}};
        Atomic<bool> gate {false};
        Submit(op, pool, {.value = 1, .gate = &gate});
        Submit(op, pool, {.value = 2});
        Submit(op, pool, {.value = 3});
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
        Submit(op, pool, {.value = 1, .gate = &gate, .num_runs = &num_runs});
        Submit(op, pool, {.value = 2, .num_runs = &num_runs});
        Submit(op, pool, {.value = 3, .num_runs = &num_runs});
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
        Submit(op, pool, {.value = 1, .gate = &gate});
        Submit(op, pool, {.value = 2});
        DiscardPending(op);
        CHECK(!PendingRequest(op));
        gate.Store(true, StoreMemoryOrder::Release);

        WaitAndCollectAll(op, pool, results, tester.scratch_arena);
        CHECK_EQ(results.size, 0u);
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
        Submit(op, pool, {.value = 1});
        WaitAndCollectAll(op, pool, results, tester.scratch_arena);
        CHECK_EQ(num_wakes.Load(LoadMemoryOrder::Acquire), 1u);
        Shutdown(op, pool);
    }

    SUBCASE("shutdown: in order finishes everything, newest wins cancels the queue") {
        Atomic<u32> num_runs {0};
        {
            TestOperation op {.policy = AsyncOperationPolicy::InOrder, .work = TestWork, .wake = []() {}};
            for (auto const value : Range(5u))
                Submit(op, pool, {.value = value, .num_runs = &num_runs});
            Shutdown(op, pool);
            CHECK_EQ(num_runs.Load(LoadMemoryOrder::Acquire), 5u);
        }
        num_runs.Store(0, StoreMemoryOrder::Release);
        {
            TestOperation op {.policy = AsyncOperationPolicy::NewestWins, .work = TestWork, .wake = []() {}};
            Atomic<bool> gate {false};
            Submit(op, pool, {.value = 1, .gate = &gate, .num_runs = &num_runs});
            Submit(op, pool, {.value = 2, .num_runs = &num_runs});
            gate.Store(true, StoreMemoryOrder::Release);
            Shutdown(op, pool);
            CHECK_LTE(num_runs.Load(LoadMemoryOrder::Acquire), 1u);
        }
    }

    return k_success;
}

TEST_REGISTRATION(RegisterAsyncOperationTests) { REGISTER_TEST(TestAsyncOperation); }
