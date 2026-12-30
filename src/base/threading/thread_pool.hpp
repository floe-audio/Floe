// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "base/diagnostics/logger.hpp"
#include "base/diagnostics/tracy_wrapped.hpp"
#include "base/foundation/foundation.hpp"
#include "base/os/misc.hpp"
#include "base/os/threading.hpp"

enum class JobPriority : u8 { High = 0, Normal = 1, Low = 2 };

struct ThreadPool {
    using FunctionType = FunctionQueue<>::Function;

    ~ThreadPool() { StopAllThreads(); }

    void Init(String pool_name, Optional<u32> num_threads);

    void StopAllThreads();

    void AddJob(FunctionType f, JobPriority priority = JobPriority::Normal);

    struct ParallelForOptions {
        u32 num_items;
        u32 max_helpers = LargestRepresentableValue<u32>();
    };

    // Calls function(item_index) once for every item, in any order and from multiple threads, returning when
    // all are done. For short work that the caller needs now: the calling thread does items itself, and
    // workers that are free help, ahead of any queued jobs. It never waits for unrelated jobs: if every
    // worker is busy, the calling thread does everything.
    void ParallelFor(ParallelForOptions options, FunctionRef<void(u32 item_index)> function);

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
    // Lives on the stack of the thread that called ParallelFor. All but next_item are guarded by m_mutex.
    struct ParallelLoop {
        void DoItems() {
            while (true) {
                auto const item_index = next_item.FetchAdd(1, RmwMemoryOrder::Relaxed);
                if (item_index >= num_items) return;
                function(item_index);
            }
        }

        FunctionRef<void(u32)> function;
        u32 num_items;
        u32 num_helpers_wanted;
        u32 num_helpers_active {};
        Atomic<u32> next_item {0};
        ParallelLoop* prev {};
        ParallelLoop* next {};
    };

    struct ParallelLoopList {
        ParallelLoop* first {};
        ParallelLoop* last {};
    };

    static ParallelLoop* LoopWantingHelp(ParallelLoopList const& loops) {
        for (auto loop = loops.first; loop; loop = loop->next)
            if (loop->num_helpers_wanted) return loop;
        return nullptr;
    }

    static bool AllQueuesEmpty(Array<FunctionQueue<>, 3>& queues) {
        for (auto& queue : queues)
            if (!queue.Empty()) return false;
        return true;
    }

    static void WorkerProc(ThreadPool* thread_pool);

    Array<Thread, 128> m_workers {};
    u32 m_num_workers {};
    Atomic<bool> m_thread_stop_requested {};
    Mutex m_mutex {};
    ConditionVariable m_cond_var {};
    ParallelLoopList m_parallel_loops {};
    ConditionVariable m_parallel_loop_helpers_done {};
    Array<FunctionQueue<>, 3> m_job_queues {FunctionQueue<> {.arena = Malloc::Instance()},
                                            FunctionQueue<> {.arena = Malloc::Instance()},
                                            FunctionQueue<> {.arena = Malloc::Instance()}};
};
