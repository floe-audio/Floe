// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "base/foundation/foundation.hpp"
#include "base/os/misc.hpp"
#include "base/os/threading.hpp"
#include "base/threading/thread_pool.hpp"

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
    // Every request starts straight away and they're collected in whatever order they finish, so the request
    // needs to say what it was for. Shutdown cancels those that haven't started.
    Concurrent,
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

    // For the rare request that holds something that needs to be released, such as a reference count. Called
    // on the consumer thread just before the request is freed, whether or not its work ran.
    using ReleaseFunction = void (*)(Request const& request);

    struct Node {
        Arena arena {Malloc::Instance()};
        Request request {};
        Node* next {};

        // Private.
        Future<Result> future {};
        bool discarded {};
    };

    struct Completed {
        Request& request; // Valid until the next TryCollect or Shutdown.
        Result result;
    };

    AsyncOperationPolicy const policy;
    WorkFunction const work;
    WakeFunction const wake;
    JobPriority const priority {JobPriority::Normal};
    ReleaseFunction const release {};

    // Private.
    Node* in_flight {}; // Each is read by a worker while its future is in progress. Newest first.
    Node* queued {};
    Node* collected {};
};

namespace detail {

void FreeNodeIfSet(auto& op, auto*& node) {
    if (!node) return;
    if (op.release) op.release(node->request);
    Malloc::Instance().Delete(node);
    node = nullptr;
}

void FreeQueued(auto& op) {
    while (op.queued) {
        auto node = SinglyLinkedListPop(op.queued);
        FreeNodeIfSet(op, node);
    }
}

void DiscardInFlight(auto& op) {
    for (auto node = op.in_flight; node; node = node->next)
        node->discarded = true;
}

void StartQueued(auto& op, ThreadPool& thread_pool) {
    while (op.queued) {
        switch (op.policy) {
            case AsyncOperationPolicy::NewestWins:
            case AsyncOperationPolicy::InOrder:
                if (op.in_flight) return;
                break;
            case AsyncOperationPolicy::Concurrent: break;
        }
        auto& node = *SinglyLinkedListPop(op.queued);
        node.next = op.in_flight;
        op.in_flight = &node;
        thread_pool.Async(node.future,
                          ThreadPool::AsyncJob {
                              .work = [&op, &node]() { return op.work(node.request); },
                              .on_result_set = [&op]() { op.wake(); },
                              .priority = op.priority,
                          });
    }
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
            detail::DiscardInFlight(op);
            break;
        case AsyncOperationPolicy::InOrder:
        case AsyncOperationPolicy::Concurrent: break;
    }
    if (auto const last = SinglyLinkedListLast(op.queued))
        last->next = &node;
    else
        op.queued = &node;
    detail::StartQueued(op, thread_pool);
}

// Returns the result of an in-flight request that has finished, unless it was discarded. Starts the next
// queued request either way. With the Concurrent policy, call it until it returns nothing.
template <typename Op>
PUBLIC Optional<typename Op::Completed> TryCollect(Op& op, ThreadPool& thread_pool) {
    detail::FreeNodeIfSet(op, op.collected);
    Optional<typename Op::Completed> completed {};
    for (auto link = &op.in_flight; *link;) {
        auto node = *link;
        auto result = node->future.TryReleaseResult();
        if (!result) {
            link = &node->next;
            continue;
        }
        *link = Exchange(node->next, nullptr);
        if (node->discarded) {
            detail::FreeNodeIfSet(op, node);
            continue;
        }
        op.collected = node;
        completed.Emplace(node->request, Move(*result));
        break;
    }
    detail::StartQueued(op, thread_pool);
    return completed;
}

// NewestWins only: something else has made any pending requests irrelevant.
PUBLIC void DiscardPending(auto& op) {
    ASSERT(op.policy == AsyncOperationPolicy::NewestWins);
    detail::FreeQueued(op);
    detail::DiscardInFlight(op);
}

// The newest request that hasn't been collected or discarded.
template <typename Op>
PUBLIC typename Op::Request const* PendingRequest(Op const& op) {
    if (op.queued) return &SinglyLinkedListLast(op.queued)->request;
    if (op.in_flight && !op.in_flight->discarded) return &op.in_flight->request;
    return nullptr;
}

PUBLIC void Shutdown(auto& op, ThreadPool& thread_pool) {
    switch (op.policy) {
        case AsyncOperationPolicy::NewestWins:
        case AsyncOperationPolicy::Concurrent: {
            detail::FreeQueued(op);
            // Cancel them all first so that none start while we wait for another.
            for (auto node = op.in_flight; node; node = node->next)
                node->future.Cancel();
            break;
        }
        case AsyncOperationPolicy::InOrder: break;
    }
    while (op.in_flight) {
        auto node = SinglyLinkedListPop(op.in_flight);
        node->future.WaitUntilProducerDone();
        auto _ = node->future.ShutdownAndRelease();
        detail::FreeNodeIfSet(op, node);
        detail::StartQueued(op, thread_pool);
    }
    detail::FreeNodeIfSet(op, op.collected);
}
