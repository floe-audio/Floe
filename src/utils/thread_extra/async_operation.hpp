// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "foundation/foundation.hpp"
#include "os/threading.hpp"
#include "utils/thread_extra/thread_pool.hpp"

// A kind of slow work (such as reading a file) that the consumer thread requests, a worker thread does, and
// the consumer thread collects. The consumer thread owns this object and does all the bookkeeping; the worker
// only runs `work` on the in-flight request.
//
// Consumer thread:
//   Submit(op, request);                        // Starts now, or queues behind the in-flight request.
//   if (auto done = TryCollect(op)) { ... }     // Call when woken by `wake`.
//   Shutdown(op);                               // Before destroying.

enum class AsyncOperationPolicy : u8 {
    // Only the newest request matters: a new request replaces any queued one and the in-flight result is
    // discarded. Shutdown cancels.
    NewestWins,
    // Every request runs, one at a time, in submission order. Shutdown finishes them all.
    InOrder,
};

template <typename RequestType, typename ResultType>
struct AsyncOperation {
    using Request = RequestType;
    using Result = ResultType;

    // A plain function rather than a lambda so that the worker can't capture anything that might not outlive
    // it. Everything it needs goes in the request.
    using WorkFunction = Result (*)(Request const& request);

    // Called on the worker thread once the result is ready to collect. It must not block.
    using WakeFunction = TrivialFixedSizeFunction<16, void()>;

    struct Completed {
        Request request;
        Result result;
    };

    AsyncOperationPolicy const policy;
    WorkFunction const work;
    WakeFunction const wake;

    // Private.
    Request in_flight {}; // Read by the worker while the future is in progress.
    bool in_flight_discarded {};
    DynamicArray<Request> queued {Malloc::Instance()};
    Future<Result> future {};
};

namespace detail {

template <typename Op>
void StartNextIfIdle(Op& op, ThreadPool& thread_pool) {
    if (!op.future.IsInactive() || !op.queued.size) return;
    op.in_flight = Move(op.queued[0]);
    dyn::Remove(op.queued, 0);
    op.in_flight_discarded = false;
    thread_pool.Async(op.future,
                      ThreadPool::AsyncJob {
                          .work = [&op]() { return op.work(op.in_flight); },
                          .on_result_set = [&op]() { op.wake(); },
                      });
}

} // namespace detail

template <typename Op>
PUBLIC void Submit(Op& op, ThreadPool& thread_pool, typename Op::Request request) {
    switch (op.policy) {
        case AsyncOperationPolicy::NewestWins:
            dyn::Clear(op.queued);
            if (!op.future.IsInactive()) op.in_flight_discarded = true;
            break;
        case AsyncOperationPolicy::InOrder: break;
    }
    dyn::Append(op.queued, Move(request));
    detail::StartNextIfIdle(op, thread_pool);
}

// Returns the result of the in-flight request once it's finished, unless it was discarded. Starts the next
// queued request either way.
template <typename Op>
PUBLIC Optional<typename Op::Completed> TryCollect(Op& op, ThreadPool& thread_pool) {
    Optional<typename Op::Completed> completed {};
    if (auto result = op.future.TryReleaseResult()) {
        if (!op.in_flight_discarded) completed.Emplace(Move(op.in_flight), Move(*result));
    }
    detail::StartNextIfIdle(op, thread_pool);
    return completed;
}

// NewestWins only: something else has made any pending requests irrelevant.
template <typename Op>
PUBLIC void DiscardPending(Op& op) {
    ASSERT(op.policy == AsyncOperationPolicy::NewestWins);
    dyn::Clear(op.queued);
    if (!op.future.IsInactive()) op.in_flight_discarded = true;
}

// The newest request that hasn't been collected or discarded.
template <typename Op>
PUBLIC typename Op::Request const* PendingRequest(Op const& op) {
    if (op.queued.size) return &Last(op.queued);
    if (!op.future.IsInactive() && !op.in_flight_discarded) return &op.in_flight;
    return nullptr;
}

template <typename Op>
PUBLIC void Shutdown(Op& op, ThreadPool& thread_pool) {
    switch (op.policy) {
        case AsyncOperationPolicy::NewestWins: {
            dyn::Clear(op.queued);
            auto _ = op.future.ShutdownAndRelease();
            break;
        }
        case AsyncOperationPolicy::InOrder: {
            while (true) {
                op.future.WaitUntilProducerDone();
                auto _ = op.future.ShutdownAndRelease();
                if (!op.queued.size) break;
                detail::StartNextIfIdle(op, thread_pool);
            }
            break;
        }
    }
}
