// Copyright 2025-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "base/diagnostics/logger.hpp"
#include "base/os/threading.hpp"
#include "base/threading/thread_extra.hpp"

#include "sentry.hpp"

namespace sentry {

struct BackgroundQueue {
    Thread thread;
    Atomic<bool> end_thread = false;
    WorkSignaller signaller;
    ThreadsafeBoundedQueue<Error, 32> queue {};
    ThreadsafeBoundedQueue<Feedback, 4> feedback_queue {};
};

namespace detail {

static Optional<UuidArray>
Submit(Arena& scratch_arena, Sentry& sentry, String envelope, EnvelopeWriter& writer) {
    AllocatingWriter response {scratch_arena};
    auto const o = SubmitEnvelope(sentry,
                                  envelope,
                                  &writer,
                                  scratch_arena,
                                  {
                                      .write_to_file_if_needed = true,
                                      .response = &response.writer,
                                      .request_options =
                                          {
                                              .timeout_seconds = 5,
                                          },
                                  });
    if (o.HasError()) {
        LogError(ModuleName::ErrorReporting,
                 "Failed to send Sentry envelope: {}, {}",
                 o.Error(),
                 response.WrittenString());
        return k_nullopt;
    } else {
        return o.Value();
    }
}

// Shutdown has to wait for any request that's in flight, and hosts that scan or validate plugins create and
// destroy us within moments. So we stay off the network until we've been running for a little while.
constexpr f64 k_seconds_before_using_network = 1.0;

static bool EndRequestedDuringStartupDelay(BackgroundQueue& queue) {
    auto const start = TimePoint::Now();
    while (true) {
        if (queue.end_thread.Load(LoadMemoryOrder::Acquire)) return true;
        auto const remaining_seconds = k_seconds_before_using_network - (TimePoint::Now() - start);
        if (remaining_seconds <= 0) return false;
        queue.signaller.WaitUntilSignalledOrSpurious((u32)(remaining_seconds * 1000) + 1);
    }
}

static void WriteQueuedItemsToFile(BackgroundQueue& queue, Sentry& sentry) {
    while (auto const error = queue.queue.TryPop())
        if (error->level >= ErrorEvent::Level::Error) auto _ = WriteErrorToFile(sentry, *error);
    while (auto const feedback = queue.feedback_queue.TryPop())
        auto _ = WriteFeedbackToFile(sentry, *feedback);
}

static void BackgroundThread(BackgroundQueue& queue) {
    auto& sentry = InitGlobalSentry(ParseDsnOrThrow(k_dsn));

    ArenaStartingFixed<4000> scratch_arena {PageAllocator::Instance()};

    InitLogFolderIfNeeded();

    if (EndRequestedDuringStartupDelay(queue)) return;

    if (auto const o = ConsumeAndSubmitDisasterFiles(sentry, *LogFolder(), scratch_arena, queue.end_thread);
        o.HasError())
        LogError(ModuleName::ErrorReporting, "Failed to consume disaster files: {}", o.Error());

    if (auto const o = ConsumeAndSubmitErrorFiles(sentry, *LogFolder(), scratch_arena, queue.end_thread);
        o.HasError())
        LogError(ModuleName::ErrorReporting, "Failed to consume error files: {}", o.Error());

    auto const online_reporting = [&sentry]() {
        return k_online_reporting && !sentry.online_reporting_disabled.Load(LoadMemoryOrder::Relaxed);
    };

    bool session_started = false;
    if (online_reporting() && !queue.end_thread.Load(LoadMemoryOrder::Acquire)) {
        AllocatingWriter envelope {scratch_arena};
        EnvelopeWriter writer = {.writer = &envelope.writer};
        MUST(EnvelopeAddSessionUpdate(sentry, writer, SessionStatus::Ok));
        if (envelope.Written().size) auto _ = Submit(scratch_arena, sentry, envelope.WrittenString(), writer);
        session_started = true;
    }

    while (!queue.end_thread.Load(LoadMemoryOrder::Acquire)) {
        queue.signaller.WaitUntilSignalledOrSpurious(1000u);
        scratch_arena.Reset();

        if (queue.end_thread.Load(LoadMemoryOrder::Acquire)) break;

        bool repeat = false;
        if (auto error = queue.queue.TryPop()) {
            AllocatingWriter envelope {scratch_arena};
            EnvelopeWriter writer = {.writer = &envelope.writer};
            MUST(EnvelopeAddEvent(sentry,
                                  writer,
                                  *error,
                                  {
                                      .signal_safe = false,
                                      .diagnostics = true,
                                  }));
            auto _ = Submit(scratch_arena, sentry, envelope.WrittenString(), writer);
            repeat = true;
        } else if (auto feedback = queue.feedback_queue.TryPop()) {
            // For some reason, Sentry silently rejects feedback if it's in the same envelope as another
            // event. It also silently rejects it if the feedback event includes contexts such as "os",
            // "device", and the "user" object. So if we want to include diagnostics, we need to send first an
            // event with the diagnostics, and then the feedback with "associated_event_id" set to the event's
            // "event_id".
            Optional<UuidArray> event_id {};
            if (feedback->include_diagnostics) {
                AllocatingWriter envelope {scratch_arena};
                EnvelopeWriter writer = {.writer = &envelope.writer};
                MUST(EnvelopeAddEvent(sentry,
                                      writer,
                                      {
                                          .level = ErrorEvent::Level::Info,
                                          .message = "Feedback diagnostics",
                                          .tags = {},
                                      },
                                      {
                                          .signal_safe = false,
                                          .diagnostics = feedback->include_diagnostics,
                                      }));
                WriteQueuedLogMessages();
                if (auto const o = EnvelopeAddRecentLogs(writer, *LogFolder(), scratch_arena); o.HasError())
                    LogError(ModuleName::ErrorReporting, "Failed to attach logs: {}", o.Error());
                event_id = Submit(scratch_arena, sentry, envelope.WrittenString(), writer);
            }
            AllocatingWriter envelope {scratch_arena};
            EnvelopeWriter writer = {.writer = &envelope.writer};
            if (event_id) feedback->associated_event_id = *event_id;
            MUST(EnvelopeAddFeedback(sentry, writer, *feedback));
            auto _ = Submit(scratch_arena, sentry, envelope.WrittenString(), writer);
            repeat = true;
        }
        if (repeat) queue.signaller.Signal();
    }

    // Shutdown is waiting for us, so what's left goes to file rather than the network. It's submitted the
    // next time this thread runs for long enough, in this process or another.
    WriteQueuedItemsToFile(queue, sentry);
    if (session_started && online_reporting()) {
        if (auto const o = WriteSessionEndToFile(sentry); o.HasError())
            LogError(ModuleName::ErrorReporting, "Failed to write session end to file: {}", o.Error());
    }
}

} // namespace detail

PUBLIC bool StartThread(BackgroundQueue& queue) {
    queue.thread.Start(
        [&queue]() {
            try {
                detail::BackgroundThread(queue);
            } catch (PanicException) {
            }
        },
        "sentry",
        {});
    return true;
}

PUBLIC void RequestThreadEnd(BackgroundQueue& queue) {
    if (queue.end_thread.Load(LoadMemoryOrder::Acquire)) return;

    queue.end_thread.Store(true, StoreMemoryOrder::Release);
    queue.signaller.Signal();
}

PUBLIC void WaitForThreadEnd(BackgroundQueue& queue) {
    ASSERT_EQ(queue.end_thread.Load(LoadMemoryOrder::Acquire), true);
    if (queue.thread.Joinable()) queue.thread.Join();

    // Items can be queued after the thread's last look, or it might not have got as far as looking.
    SentryOrFallback sentry;
    detail::WriteQueuedItemsToFile(queue, *sentry);
}

// thread-safe, not signal-safe
// To use this, create a message and then fill in the fields, allocating using the message's arena. Move() it
// into this function.
PUBLIC bool TryEnqueueError(BackgroundQueue& queue, Error&& error) {
    if (!queue.end_thread.Load(LoadMemoryOrder::Acquire)) {
        if (queue.queue.TryPush(Move(error))) {
            queue.signaller.Signal();
            return true;
        }
    }

    return false;
}

PUBLIC bool TryEnqueueFeedback(BackgroundQueue& queue, Feedback&& feedback) {
    if (!queue.end_thread.Load(LoadMemoryOrder::Acquire)) {
        if (queue.feedback_queue.TryPush(Move(feedback))) {
            queue.signaller.Signal();
            return true;
        }
    }

    return false;
}

} // namespace sentry
