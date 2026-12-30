// Copyright 2025 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "thread_pool.hpp"

#include "base/testing/test_framework.hpp"
#include "base/threading/starting_gun.hpp"

void ThreadPool::Init(String pool_name, Optional<u32> num_threads) {
    ZoneScoped;
    ASSERT_EQ(m_num_workers, 0u);
    ASSERT(pool_name.size < k_max_thread_name_size - 4u);
    if (!num_threads) {
        auto const cpus = (s16)CachedSystemStats().num_logical_cpus;
        s16 t = (cpus / 4) * 3; // 75% of CPUs.
        if (t + 2 > cpus) t = cpus - 2; // Leave at least 2 CPUs free.
        if (t < 1) t = 1; // At least 1 thread.
        num_threads = (u32)t;
    }
    m_num_workers = Min(*num_threads, (u32)m_workers.size);

    LogInfo(ModuleName::Main, "Starting thread pool with {} threads", m_num_workers);

    for (auto const worker_index : Range(m_num_workers)) {
        auto const name = FormatInline<k_max_thread_name_size>("{}:{}", pool_name, worker_index);
        m_workers[worker_index].Start([this]() { WorkerProc(this); }, name, {});
    }
}

void ThreadPool::StopAllThreads() {
    ZoneScoped;
    {
        ScopedMutexLock const lock(m_mutex);
        m_thread_stop_requested.Store(true, StoreMemoryOrder::Release);
    }
    m_cond_var.WakeAll();
    for (auto const worker_index : Range(m_num_workers))
        if (m_workers[worker_index].Joinable()) m_workers[worker_index].Join();
    m_num_workers = 0;
    m_thread_stop_requested.Store(false, StoreMemoryOrder::Release);
}

void ThreadPool::AddJob(FunctionType f, JobPriority priority) {
    ZoneScoped;
    ASSERT(f);
    ASSERT(m_num_workers > 0);
    {
        ScopedMutexLock const lock(m_mutex);
        m_job_queues[ToInt(priority)].Push(f);
    }
    m_cond_var.WakeOne();
}

void ThreadPool::ParallelFor(ParallelForOptions options, FunctionRef<void(u32 item_index)> function) {
    ZoneScoped;
    if (options.num_items == 0) return;

    ParallelLoop loop {
        .function = function,
        .num_items = options.num_items,
        .num_helpers_wanted = Min(options.max_helpers, m_num_workers, options.num_items - 1),
    };

    auto const num_to_wake = loop.num_helpers_wanted;
    if (num_to_wake) {
        {
            ScopedMutexLock const lock(m_mutex);
            DoublyLinkedListAppend(m_parallel_loops, &loop);
        }
        for (auto const _ : Range(num_to_wake))
            m_cond_var.WakeOne();
    }

    loop.DoItems();

    if (num_to_wake) {
        ScopedMutexLock lock(m_mutex);
        // Once it's removed no more workers can join, so only those already doing an item need waiting for.
        DoublyLinkedListRemove(m_parallel_loops, &loop);
        while (loop.num_helpers_active)
            m_parallel_loop_helpers_done.Wait(lock);
    }
}

void ThreadPool::WorkerProc(ThreadPool* thread_pool) {
    ZoneScoped;
    ArenaStartingFixed<4000> scratch_arena {Malloc::Instance()};
    while (true) {
        Optional<FunctionQueue<>::Function> f {};
        {
            ScopedMutexLock lock(thread_pool->m_mutex);
            while (AllQueuesEmpty(thread_pool->m_job_queues) &&
                   !LoopWantingHelp(thread_pool->m_parallel_loops) &&
                   !thread_pool->m_thread_stop_requested.Load(LoadMemoryOrder::Acquire))
                thread_pool->m_cond_var.Wait(lock);

            if (auto const loop = LoopWantingHelp(thread_pool->m_parallel_loops)) {
                --loop->num_helpers_wanted;
                ++loop->num_helpers_active;
                thread_pool->m_mutex.Unlock();
                loop->DoItems();
                thread_pool->m_mutex.Lock();
                // The caller's stack frame may be gone as soon as the mutex is unlocked.
                if (--loop->num_helpers_active == 0) thread_pool->m_parallel_loop_helpers_done.WakeAll();
            } else {
                // Check queues in priority order: High, Normal, Low
                for (auto& queue : thread_pool->m_job_queues) {
                    f = queue.TryPop(scratch_arena);
                    if (f) break;
                }
            }
        }
        if (f) (*f)();

        if (thread_pool->m_thread_stop_requested.Load(LoadMemoryOrder::Acquire)) return;
        scratch_arena.Reset();
    }
}

TEST_CASE(TestAsync) {
    ThreadPool pool;
    pool.Init("test", 2u);

    SUBCASE("basic async with return value") {
        Future<int> future;
        CHECK(!future.IsFinished());
        pool.Async(future, ThreadPool::AsyncJob {.work = []() { return 42; }});
        CHECK(future.WaitUntilProducerDone());
        REQUIRE(future.IsFinished());
        CHECK_EQ(future.Result(), 42);
    }

    SUBCASE("type with no default constructor") {
        struct NoDefault {
            NoDefault(int v) : value(v) {}
            int value;
        };
        Future<NoDefault> future;
        pool.Async(future, ThreadPool::AsyncJob {.work = []() { return NoDefault(99); }});
        CHECK(future.WaitUntilProducerDone());
        REQUIRE(future.IsFinished());
        CHECK_EQ(future.Result().value, 99);
    }

    SUBCASE("try release result") {
        Future<int> future;

        // No result available initially
        CHECK(!future.TryReleaseResult().HasValue());

        pool.Async(future, ThreadPool::AsyncJob {.work = []() { return 789; }});
        CHECK(future.WaitUntilProducerDone());

        auto result = future.TryReleaseResult();
        REQUIRE(result.HasValue());
        CHECK_EQ(*result, 789);

        // After releasing, should be inactive
        CHECK(future.IsInactive());

        // Second try should return nullopt
        CHECK(!future.TryReleaseResult().HasValue());
    }

    SUBCASE("release result") {
        Future<int> future;
        pool.Async(future, ThreadPool::AsyncJob {.work = []() { return 321; }});
        CHECK(future.WaitUntilProducerDone());

        int result = future.ReleaseResult();
        CHECK_EQ(result, 321);
        CHECK(future.IsInactive());
    }

    SUBCASE("shutdown with active future") {
        Future<int> future;
        Atomic<bool> work_started {false};
        Atomic<bool> do_work {false};

        pool.Async(future,
                   ThreadPool::AsyncJob {
                       .work =
                           [&]() {
                               work_started.Store(true, StoreMemoryOrder::Release);
                               while (!do_work.Load(LoadMemoryOrder::Acquire))
                                   YieldThisThread();
                               return 999;
                           },
                   });

        // Wait for work to start
        while (!work_started.Load(LoadMemoryOrder::Acquire))
            YieldThisThread();

        // Do the work
        do_work.Store(true, StoreMemoryOrder::Release);

        CHECK_EQ(*future.ShutdownAndRelease(10000u), 999);
        CHECK(future.IsInactive());
    }

    SUBCASE("cleanup and on_result_set have finished once the producer is done") {
        Future<int> future;
        Atomic<bool> work_started {false};
        Atomic<bool> do_work {false};
        Atomic<bool> cleanup_done {false};
        Atomic<bool> on_result_set_done {false};
        Atomic<bool> result_visible_in_on_result_set {false};
        Atomic<bool> in_progress_during_cleanup {false};

        pool.Async(
            future,
            ThreadPool::AsyncJob {
                .work =
                    [&]() {
                        work_started.Store(true, StoreMemoryOrder::Release);
                        while (!do_work.Load(LoadMemoryOrder::Acquire))
                            YieldThisThread();
                        return 7;
                    },
                .cleanup =
                    [&]() {
                        in_progress_during_cleanup.Store(future.IsInProgress(), StoreMemoryOrder::Release);
                        SleepThisThread(5);
                        cleanup_done.Store(true, StoreMemoryOrder::Release);
                    },
                .on_result_set =
                    [&]() {
                        result_visible_in_on_result_set.Store(future.IsFinished(), StoreMemoryOrder::Release);
                        SleepThisThread(5);
                        on_result_set_done.Store(true, StoreMemoryOrder::Release);
                    },
            });

        // If the job hasn't started, shutting down would cancel it.
        while (!work_started.Load(LoadMemoryOrder::Acquire))
            YieldThisThread();
        do_work.Store(true, StoreMemoryOrder::Release);

        CHECK_EQ(*future.ShutdownAndRelease(10000u), 7);
        CHECK(cleanup_done.Load(LoadMemoryOrder::Acquire));
        CHECK(on_result_set_done.Load(LoadMemoryOrder::Acquire));
        CHECK(in_progress_during_cleanup.Load(LoadMemoryOrder::Acquire));
        CHECK(result_visible_in_on_result_set.Load(LoadMemoryOrder::Acquire));
    }

    SUBCASE("cancelled before starting: cleanup runs, on_result_set doesn't") {
        ThreadPool single_thread_pool;
        single_thread_pool.Init("single", 1u);

        Future<int> blocker;
        Future<int> future;
        Atomic<bool> unblock {false};
        Atomic<bool> work_called {false};
        Atomic<bool> cleanup_done {false};
        Atomic<bool> on_result_set_called {false};

        single_thread_pool.Async(blocker,
                                 ThreadPool::AsyncJob {
                                     .work =
                                         [&]() {
                                             while (!unblock.Load(LoadMemoryOrder::Acquire))
                                                 YieldThisThread();
                                             return 0;
                                         },
                                 });
        single_thread_pool.Async(
            future,
            ThreadPool::AsyncJob {
                .work =
                    [&]() {
                        work_called.Store(true, StoreMemoryOrder::Release);
                        return 1;
                    },
                .cleanup =
                    [&]() {
                        SleepThisThread(5);
                        cleanup_done.Store(true, StoreMemoryOrder::Release);
                    },
                .on_result_set = [&]() { on_result_set_called.Store(true, StoreMemoryOrder::Release); },
            });

        CHECK(future.Cancel());
        unblock.Store(true, StoreMemoryOrder::Release);

        CHECK(!future.ShutdownAndRelease(10000u));
        CHECK(cleanup_done.Load(LoadMemoryOrder::Acquire));
        CHECK(!work_called.Load(LoadMemoryOrder::Acquire));
        CHECK(!on_result_set_called.Load(LoadMemoryOrder::Acquire));

        CHECK_EQ(*blocker.ShutdownAndRelease(10000u), 0);
    }

    SUBCASE("multiple futures concurrently") {
        Array<Future<int>, 5> futures;
        Atomic<int> counter {0};

        for (auto [i, future] : Enumerate(futures)) {
            pool.Async(future,
                       ThreadPool::AsyncJob {
                           .work =
                               [&counter, i]() {
                                   return counter.FetchAdd((int)i + 1, RmwMemoryOrder::AcquireRelease) +
                                          (int)i + 1;
                               },
                       });
        }

        // Wait for all to complete
        for (auto& future : futures) {
            CHECK(future.WaitUntilProducerDone());
            CHECK(future.IsFinished());
        }

        // Results should be accumulated
        int total = 0;
        for (auto& future : futures)
            total += future.Result();

        CHECK(total > 0);
    }

    SUBCASE("rapid operations with starting gun") {
        constexpr usize k_num_operations = 1000;
        constexpr usize k_num_worker_threads = 4;

        Array<Thread, k_num_worker_threads> worker_threads;
        Array<Future<int>, k_num_operations> futures;
        StartingGun starting_gun;
        Atomic<usize> threads_ready {0};
        Atomic<usize> total_completed {0};
        Atomic<usize> total_cancelled {0};

        // Start worker threads that wait for the starting gun
        for (auto [i, thread] : Enumerate(worker_threads)) {
            thread.Start(
                [&starting_gun, &threads_ready]() {
                    threads_ready.FetchAdd(1, RmwMemoryOrder::AcquireRelease);
                    starting_gun.WaitUntilFired();
                    // Thread is now ready to process async jobs
                },
                FormatInline<k_max_thread_name_size>("rapid-{}", i));
        }

        // Wait for all threads to be ready
        while (threads_ready.Load(LoadMemoryOrder::Acquire) < k_num_worker_threads)
            YieldThisThread();

        // Fire starting gun and rapidly create many async operations
        starting_gun.Fire();

        for (auto [i, future] : Enumerate(futures)) {
            pool.Async(future,
                       ThreadPool::AsyncJob {
                           .work =
                               [i, &total_completed]() {
                                   // Simulate some work with random duration
                                   auto seed = RandomSeed();
                                   auto work_cycles = RandomIntInRange(seed, 1, 100);
                                   for (auto _ : Range(work_cycles))
                                       SpinLoopPause();

                                   total_completed.FetchAdd(1, RmwMemoryOrder::AcquireRelease);
                                   return (int)i;
                               },
                       });
        }

        // Rapidly check status of all futures, randomly cancel some
        auto seed = RandomSeed();
        usize checks_completed = 0;

        while (checks_completed < futures.size) {
            checks_completed = 0;

            for (auto [i, future] : Enumerate(futures)) {
                if (future.IsFinished()) {
                    ++checks_completed;
                    continue;
                }

                if (future.IsInactive()) {
                    ++checks_completed;
                    continue;
                }

                // Randomly cancel some in-progress futures (stress test cancellation)
                if (RandomIntInRange(seed, 0, 1000) < 5) { // ~0.5% chance
                    if (future.Cancel()) total_cancelled.FetchAdd(1, RmwMemoryOrder::AcquireRelease);
                }
            }

            // Brief yield to allow worker threads to make progress
            YieldThisThread();
        }

        // Collect all results and verify consistency
        usize results_collected = 0;
        for (auto [i, future] : Enumerate(futures)) {
            if (auto result = future.TryReleaseResult()) {
                CHECK_EQ(*result, (int)i);
                ++results_collected;
            } else {
                // Future was cancelled or never completed
                CHECK(future.IsInactive());
            }
        }

        // Join worker threads
        for (auto& thread : worker_threads)
            if (thread.Joinable()) thread.Join();

        auto completed = total_completed.Load(LoadMemoryOrder::Acquire);
        auto cancelled = total_cancelled.Load(LoadMemoryOrder::Acquire);

        tester.log.Debug("Rapid operations: {} completed, {} cancelled, {} results collected",
                         completed,
                         cancelled,
                         results_collected);

        // Verify that completed operations equals results collected
        CHECK_EQ(completed, results_collected);

        // Verify that we don't have more results than operations
        CHECK(results_collected <= k_num_operations);
        CHECK(completed <= k_num_operations);
    }

    return k_success;
}

TEST_CASE(TestParallelFor) {
    ThreadPool pool;
    pool.Init("test", 3u);

    SUBCASE("each item is done exactly once") {
        for (auto const max_helpers : Array {0u, 1u, 100u}) {
            for (auto const num_items : Array {0u, 1u, 2u, 1000u}) {
                Array<Atomic<u32>, 1000> counts {};
                pool.ParallelFor({.num_items = num_items, .max_helpers = max_helpers}, [&](u32 item_index) {
                    counts[item_index].FetchAdd(1, RmwMemoryOrder::Relaxed);
                });
                for (auto const [index, count] : Enumerate(counts))
                    REQUIRE_EQ(count.Load(LoadMemoryOrder::Relaxed), index < num_items ? 1u : 0u);
            }
        }
    }

    SUBCASE("workers help") {
        // Neither item can finish until both have started.
        AtomicCountdown both_started {2};
        pool.ParallelFor({.num_items = 2}, [&](u32) {
            both_started.CountDown();
            both_started.WaitUntilZero();
        });
        CHECK(both_started.TryWait());
    }

    SUBCASE("doesn't wait for unrelated jobs") {
        AtomicCountdown workers_blocked {3};
        AtomicCountdown unblock {1};
        for (auto const _ : Range(3))
            pool.AddJob([&]() {
                workers_blocked.CountDown();
                unblock.WaitUntilZero();
            });
        workers_blocked.WaitUntilZero();

        auto const caller_thread_id = CurrentThreadId();
        u32 num_done = 0;
        bool all_on_caller = true;
        pool.ParallelFor({.num_items = 50}, [&](u32) {
            ++num_done;
            all_on_caller = all_on_caller && CurrentThreadId() == caller_thread_id;
        });
        CHECK_EQ(num_done, 50u);
        CHECK(all_on_caller);

        unblock.CountDown();
    }

    SUBCASE("many short loops from several threads, alongside jobs") {
        constexpr u32 k_num_loops = 500;
        constexpr u32 k_num_items = 20;
        Array<Thread, 3> callers;
        Atomic<u32> num_items_done {0};
        Atomic<u32> num_jobs_done {0};
        for (auto& caller : callers)
            caller.Start(
                [&]() {
                    for (auto const _ : Range(k_num_loops)) {
                        pool.AddJob([&]() { num_jobs_done.FetchAdd(1, RmwMemoryOrder::Relaxed); });
                        // Not atomic: checks that everything is visible to the caller afterwards.
                        Array<u32, k_num_items> results {};
                        pool.ParallelFor({.num_items = k_num_items},
                                         [&](u32 item_index) { results[item_index] = item_index + 1; });
                        for (auto const [index, result] : Enumerate<u32>(results))
                            if (result == index + 1) num_items_done.FetchAdd(1, RmwMemoryOrder::Relaxed);
                    }
                },
                "caller");
        for (auto& caller : callers)
            caller.Join();
        CHECK_EQ(num_items_done.Load(LoadMemoryOrder::Relaxed),
                 (u32)callers.size * k_num_loops * k_num_items);
        while (num_jobs_done.Load(LoadMemoryOrder::Relaxed) != callers.size * k_num_loops)
            YieldThisThread();
    }

    SUBCASE("nested") {
        Atomic<u32> num_done {0};
        pool.ParallelFor({.num_items = 8}, [&](u32) {
            pool.ParallelFor({.num_items = 8}, [&](u32) { num_done.FetchAdd(1, RmwMemoryOrder::Relaxed); });
        });
        CHECK_EQ(num_done.Load(LoadMemoryOrder::Relaxed), 64u);
    }

    return k_success;
}

TEST_REGISTRATION(RegisterThreadPoolTests) {
    REGISTER_TEST(TestAsync);
    REGISTER_TEST(TestParallelFor);
}
