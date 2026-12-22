// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "foundation/foundation.hpp"
#include "os/misc.hpp"
#include "os/threading.hpp"
#include "utils/debug/tracy_wrapped.hpp"
#include "utils/logger/logger.hpp"

enum class JobPriority : u8 { High = 0, Normal = 1, Low = 2 };

struct ThreadPool {
    using FunctionType = FunctionQueue<>::Function;

    ~ThreadPool() { StopAllThreads(); }

    void Init(String pool_name, Optional<u32> num_threads) {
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
            auto const name = fmt::FormatInline<k_max_thread_name_size>("{}:{}", pool_name, worker_index);
            m_workers[worker_index].Start([this]() { WorkerProc(this); }, name, {});
        }
    }

    void StopAllThreads() {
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

    void AddJob(FunctionType f, JobPriority priority = JobPriority::Normal) {
        ZoneScoped;
        ASSERT(f);
        ASSERT(m_num_workers > 0);
        {
            ScopedMutexLock const lock(m_mutex);
            m_job_queues[ToInt(priority)].Push(f);
        }
        m_cond_var.WakeOne();
    }

    struct AsyncNoOp {
        void operator()() const {}
    };

    template <typename Work, typename Cleanup = AsyncNoOp, typename OnResultSet = AsyncNoOp>
    struct AsyncJob {
        // Produces the result. Skipped if the future was cancelled before the job started.
        Work work;

        // Always called, even if cancelled: release anything that the job captured. Runs before the result
        // is set, so the consumer still sees the future as in-progress; it's fine to take locks here.
        Cleanup cleanup {};

        // Called once the consumer can see the result (not called if cancelled before starting): wake the
        // consumer up. The consumer might be spinning waiting for this to return, so it must not block.
        OnResultSet on_result_set {};

        JobPriority priority = JobPriority::Normal;
    };

    // The caller owns the future and is responsible for ensuring it outlives the async task. Everything in
    // the job runs before the future's producer is done, so once Future::ShutdownAndRelease has returned (or
    // Future::IsProducerDone is true) no part of the job is still running. The job's callables are destroyed
    // after that point, so their captures must not need a destructor - release them in cleanup instead.
    template <typename Work, typename Cleanup, typename OnResultSet>
    void Async(auto& future, AsyncJob<Work, Cleanup, OnResultSet> job) {
        ZoneScoped;
        ASSERT(m_num_workers > 0);

        using FutureType = RemoveReference<decltype(future)>;

        static_assert(Same<typename FutureType::ValueType, InvokeResult<Work>>);

        auto const priority = job.priority;

        future.SetPending();

        AddJob(
            [&future, job = Move(job)]() mutable {
                if (future.TrySetRunning()) {
                    auto result = job.work();
                    job.cleanup();
                    future.SetResult(Move(result));
                    job.on_result_set();
                } else {
                    job.cleanup();
                }
                future.SetProducerDone();
            },
            priority);
    }

  private:
    static bool AllQueuesEmpty(Array<FunctionQueue<>, 3>& queues) {
        for (auto& queue : queues)
            if (!queue.Empty()) return false;
        return true;
    }

    static void WorkerProc(ThreadPool* thread_pool) {
        ZoneScoped;
        ArenaAllocatorWithInlineStorage<4000> scratch_arena {Malloc::Instance()};
        while (true) {
            Optional<FunctionQueue<>::Function> f {};
            {
                ScopedMutexLock lock(thread_pool->m_mutex);
                while (AllQueuesEmpty(thread_pool->m_job_queues) &&
                       !thread_pool->m_thread_stop_requested.Load(LoadMemoryOrder::Acquire))
                    thread_pool->m_cond_var.Wait(lock);

                // Check queues in priority order: High, Normal, Low
                for (auto& queue : thread_pool->m_job_queues) {
                    f = queue.TryPop(scratch_arena);
                    if (f) break;
                }
            }
            if (f) (*f)();

            if (thread_pool->m_thread_stop_requested.Load(LoadMemoryOrder::Acquire)) return;
            scratch_arena.ResetCursorAndConsolidateRegions();
        }
    }

    Array<Thread, 128> m_workers {};
    u32 m_num_workers {};
    Atomic<bool> m_thread_stop_requested {};
    Mutex m_mutex {};
    ConditionVariable m_cond_var {};
    Array<FunctionQueue<>, 3> m_job_queues {FunctionQueue<> {.arena = Malloc::Instance()},
                                            FunctionQueue<> {.arena = Malloc::Instance()},
                                            FunctionQueue<> {.arena = Malloc::Instance()}};
};
