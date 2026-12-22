// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "foundation/foundation.hpp"
#include "os/misc.hpp"
#include "os/threading.hpp"
#include "utils/thread_extra/thread_pool.hpp"

// A kind of slow work (such as reading a file) that the consumer thread requests, a worker thread does, and
// the consumer thread collects. The consumer thread owns this object and does all the bookkeeping; the worker
// only runs `work` on the in-flight request.
//
// Each request lives in its own node alongside an arena. The request is plain data: anything it points to is
// allocated from that arena, so dropping a request is a single free of its node.
//
// Consumer thread:
//   auto& pending = NewRequest(op);
//   pending.request = {.path = pending.arena.Clone(path)};
//   Submit(op, thread_pool, pending);           // Starts now, or queues behind the in-flight request.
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
requires(TriviallyDestructible<RequestType>)
struct AsyncOperation {
    using Request = RequestType;
    using Result = ResultType;

    // A plain function rather than a lambda so that the worker can't capture anything that might not outlive
    // it. Everything it needs goes in the request.
    using WorkFunction = Result (*)(Request const& request);

    // Called on the worker thread once the result is ready to collect. It must not block.
    using WakeFunction = TrivialFixedSizeFunction<16, void()>;

    struct Node {
        ArenaAllocator arena {Malloc::Instance()};
        Request request {};
        Node* next {};
    };

    struct Completed {
        Request& request; // Valid until the next TryCollect or Shutdown.
        Result result;
    };

    AsyncOperationPolicy const policy;
    WorkFunction const work;
    WakeFunction const wake;

    // Private.
    Node* in_flight {}; // Read by the worker while the future is in progress.
    bool in_flight_discarded {};
    Node* queued {};
    Node* collected {};
    Future<Result> future {};
};

namespace detail {

template <typename Node>
void FreeNodeIfSet(Node*& node) {
    if (node) Malloc::Instance().Delete(node);
    node = nullptr;
}

template <typename Op>
void FreeQueued(Op& op) {
    while (op.queued)
        Malloc::Instance().Delete(SinglyLinkedListPop(op.queued));
}

template <typename Op>
void StartNextIfIdle(Op& op, ThreadPool& thread_pool) {
    if (op.in_flight || !op.queued) return;
    op.in_flight = SinglyLinkedListPop(op.queued);
    op.in_flight->next = nullptr;
    op.in_flight_discarded = false;
    thread_pool.Async(op.future,
                      ThreadPool::AsyncJob {
                          .work = [&op]() { return op.work(op.in_flight->request); },
                          .on_result_set = [&op]() { op.wake(); },
                      });
}

} // namespace detail

// The returned node must be passed to Submit.
template <typename Op>
PUBLIC typename Op::Node& NewRequest(Op const&) {
    return *Malloc::Instance().template New<typename Op::Node>();
}

template <typename Op>
PUBLIC void Submit(Op& op, ThreadPool& thread_pool, typename Op::Node& node) {
    ASSERT(!node.next);
    switch (op.policy) {
        case AsyncOperationPolicy::NewestWins:
            detail::FreeQueued(op);
            if (op.in_flight) op.in_flight_discarded = true;
            break;
        case AsyncOperationPolicy::InOrder: break;
    }
    if (auto const last = SinglyLinkedListLast(op.queued))
        last->next = &node;
    else
        op.queued = &node;
    detail::StartNextIfIdle(op, thread_pool);
}

// Returns the result of the in-flight request once it's finished, unless it was discarded. Starts the next
// queued request either way.
template <typename Op>
PUBLIC Optional<typename Op::Completed> TryCollect(Op& op, ThreadPool& thread_pool) {
    detail::FreeNodeIfSet(op.collected);
    Optional<typename Op::Completed> completed {};
    if (auto result = op.future.TryReleaseResult()) {
        if (op.in_flight_discarded) {
            detail::FreeNodeIfSet(op.in_flight);
        } else {
            op.collected = Exchange(op.in_flight, nullptr);
            completed.Emplace(op.collected->request, Move(*result));
        }
    }
    detail::StartNextIfIdle(op, thread_pool);
    return completed;
}

// NewestWins only: something else has made any pending requests irrelevant.
template <typename Op>
PUBLIC void DiscardPending(Op& op) {
    ASSERT(op.policy == AsyncOperationPolicy::NewestWins);
    detail::FreeQueued(op);
    if (op.in_flight) op.in_flight_discarded = true;
}

// The newest request that hasn't been collected or discarded.
template <typename Op>
PUBLIC typename Op::Request const* PendingRequest(Op const& op) {
    if (op.queued) return &SinglyLinkedListLast(op.queued)->request;
    if (op.in_flight && !op.in_flight_discarded) return &op.in_flight->request;
    return nullptr;
}

template <typename Op>
PUBLIC void Shutdown(Op& op, ThreadPool& thread_pool) {
    switch (op.policy) {
        case AsyncOperationPolicy::NewestWins: {
            detail::FreeQueued(op);
            auto _ = op.future.ShutdownAndRelease();
            detail::FreeNodeIfSet(op.in_flight);
            break;
        }
        case AsyncOperationPolicy::InOrder: {
            while (true) {
                op.future.WaitUntilProducerDone();
                auto _ = op.future.ShutdownAndRelease();
                detail::FreeNodeIfSet(op.in_flight);
                if (!op.queued) break;
                detail::StartNextIfIdle(op, thread_pool);
            }
            break;
        }
    }
    detail::FreeNodeIfSet(op.collected);
}
