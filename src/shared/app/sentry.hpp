// Copyright 2025-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "base/diagnostics/debug.hpp"
#include "base/foundation/foundation.hpp"
#include "base/os/web.hpp"

#include "shared/app/final_binary_type.hpp"

#include "sentry_config.hpp"

namespace sentry {

struct Tag {
    String key;
    String value;
};

// Tags that are attached to every event with diagnostics. Self-contained so that it can be copied freely.
struct GlobalTag {
    String Key() const { return {key_buffer.data, key_size}; }
    String Value() const { return {value_buffer.data, value_size}; }

    Array<char, 32> key_buffer;
    u8 key_size;
    Array<char, 200> value_buffer;
    u8 value_size;
};

struct GlobalTags {
    Span<GlobalTag const> Items() const { return {items.data, size}; }

    Array<GlobalTag, 4> items;
    usize size;
};

// The key must be valid, but the value can come from anywhere (the host for example): the tag is skipped if
// the value is unusable, and the value is truncated if it's too long.
void AddGlobalTag(GlobalTags& tags, String key, String value);

// thread-safe, the tags last for the whole process: only the first call has an effect
void SetGlobalTags(FunctionRef<void(GlobalTags& tags)> fill_tags);

// thread-safe, signal-safe
Span<GlobalTag const> GetGlobalTags();

struct ErrorEvent {
    // NOTE: in Sentry, all events are 'issues' regardless of their level
    enum class Level : u8 {
        Fatal,
        Error,
        Warning,
        Info,
        Debug,
    };

    struct Thread {
        u64 id;
        Optional<bool> is_main;
        Optional<String> name;
    };

    struct Exception {
        String type;
        String value;
    };

    String LevelString() const {
        switch (level) {
            case Level::Fatal: return "fatal"_s;
            case Level::Error: return "error"_s;
            case Level::Warning: return "warning"_s;
            case Level::Info: return "info"_s;
            case Level::Debug: return "debug"_s;
        }
        PanicIfReached();
    }

    Level level;
    String message;
    Optional<StacktraceStack> stacktrace;
    Optional<Thread> thread;
    Optional<Exception> exception;
    Span<Tag const> tags;
};

struct Error : ErrorEvent {
    Arena arena {Malloc::Instance()};
};

struct FeedbackEvent {
    static constexpr usize k_max_message_length = 4096;
    String message;
    Optional<String> email;
    bool include_diagnostics {};
    Optional<String> associated_event_id {};
};

struct Feedback : FeedbackEvent {
    Arena arena {Malloc::Instance()};
};

struct DsnInfo {
    String dsn;
    String host;
    String project_id;
    String public_key;
};

struct Sentry {
    Optional<UuidArray> device_id {};
    DsnInfo dsn {};
    UuidArray session_id {};
    Atomic<u32> session_num_errors = 0;
    Atomic<s64> session_started_microsecs {};
    Atomic<u32> session_sequence = 0;
    Atomic<u64> seed = {};
    Atomic<bool> session_ended = false;
    BoundedString<Kb(3)> context_json {};
    String user_context_json {};
    String device_context_json {};
    String os_context_json {};
    Atomic<bool> online_reporting_disabled = true;
};

struct EnvelopeWriter {
    Optional<UuidArray> top_level_event_id {};
    bool added_event = false;
    Writer* writer {};
};

String DeviceIdPath(Arena& arena, bool create);

// We only support the format: https://<public_key>@<host>/<project_id>
constexpr Optional<DsnInfo> ParseDsn(String dsn) {
    auto read_until = [](String& s, char c) {
        auto const i = Find(s, c);
        if (!i) return String {};
        auto const result = s.SubSpan(0, *i);
        s.RemovePrefix(*i + 1);
        return result;
    };

    DsnInfo result {.dsn = dsn};

    // Skip https://
    if (!StartsWithSpan(dsn, "https://"_s)) return k_nullopt;
    if (dsn.size < 8) return k_nullopt;
    dsn.RemovePrefix(8);

    // Get public key (everything before @)
    auto key = read_until(dsn, '@');
    if (key.size == 0) return k_nullopt;
    result.public_key = key;

    // Get host (everything before last /)
    auto last_slash = Find(dsn, '/');
    if (!last_slash) return k_nullopt;

    result.host = dsn.SubSpan(0, *last_slash);
    dsn.RemovePrefix(*last_slash + 1);

    // Remaining part is project_id
    if (dsn.size == 0) return k_nullopt;
    result.project_id = dsn;

    return result;
}

consteval DsnInfo ParseDsnOrThrow(String dsn) {
    auto o = ParseDsn(dsn);
    if (!o) throw "invalid DSN";
    return *o;
}

// not thread-safe, not signal-safe, inits g_instance
// adds device_id, OS info, CPU info, checks if online reporting is enabled
// dsn must be valid and static
Sentry& InitGlobalSentry(DsnInfo dsn);

// thread-safe, signal-safe, guaranteed to be valid if InitGlobalSentry has been called
Sentry* GlobalSentry();

// threadsafe, signal-safe, works just as well but doesn't include useful context info. Doesn't allow online
// reporting, only writing to file.
void InitBarebonesSentry(Sentry& sentry);

// threadsafe, signal-safe
struct SentryOrFallback {
    SentryOrFallback() {
        sentry = GlobalSentry();
        if (!sentry) {
            // If the global version hasn't been initialized, we can still use a local version but it won't
            // have as much rich context associated with it.
            InitBarebonesSentry(fallback);
            sentry = &fallback;
        }
    }
    operator Sentry*() { return sentry; }
    Sentry* operator->() { return sentry; }
    Sentry* sentry;
    Sentry fallback;
};

// thread-safe (for Sentry), signal-safe
ErrorCodeOr<void> EnvelopeAddHeader(Sentry& sentry, EnvelopeWriter& writer, bool include_sent_at);

enum class SessionStatus : u8 {
    Ok,
    EndedNormally,
    Crashed,
};

// thread-safe (for Sentry), signal-safe
// https://develop.sentry.dev/sdk/telemetry/sessions/
// "Sessions are updated from events sent in. The most recent event holds the entire session state."
// "A session does not have to be started in order to crash. Just reporting a crash is sufficient."
ErrorCodeOr<void> EnvelopeAddSessionUpdate(Sentry& sentry,
                                           EnvelopeWriter& writer,
                                           SessionStatus status,
                                           Optional<u32> extra_num_errors = {});

struct AddEventOptions {
    bool signal_safe = true;
    bool diagnostics = true;

    // In Sentry, feedback is just variation of an ErrorEvent except it will have a different type in the
    // header (feedback instead of event), and it will have a "feedback" object in the "contexts". Because
    // it's so similar, we just add 'feedback' as an optional setting.
    Optional<FeedbackEvent> feedback {};
};

// thread-safe (for Sentry), signal-safe if signal_safe is true
// NOTE (Jan 2025): There's no pure informational concept in Sentry. All events are 'issues' regardless of
// their level.
ErrorCodeOr<void>
EnvelopeAddEvent(Sentry& sentry, EnvelopeWriter& writer, ErrorEvent event, AddEventOptions options);

// thread-safe, not signal-safe
ErrorCodeOr<void> EnvelopeAddFeedback(Sentry& sentry, EnvelopeWriter& writer, FeedbackEvent feedback);

// thread-safe, not signal-safe
// Attaches the end of the most recent log files in the folder, from this process and any others, to the event
// in the envelope. Debug messages are left out.
ErrorCodeOr<void> EnvelopeAddRecentLogs(EnvelopeWriter& writer, String folder, Arena& scratch_arena);

struct SubmissionOptions {
    bool write_to_file_if_needed = true;
    Writer* response = nullptr;
    RequestOptions request_options {};
};

// threadsafe (for Sentry), not signal-safe
// Blocks until the submission is complete. If the submission fails, it will write the envelope to a file if
// write_to_file_if_needed is true.
ErrorCodeOr<UuidArray> SubmitEnvelope(Sentry& sentry,
                                      String envelope_without_header,
                                      EnvelopeWriter const* existing_writer,
                                      Arena& scratch_arena,
                                      SubmissionOptions options);

// thread-safe, signal-safe on Unix
ErrorCodeOr<void> WriteCrashToFile(Sentry& sentry,
                                   Optional<StacktraceStack> const& stacktrace,
                                   Optional<ErrorEvent::Thread> thread,
                                   Optional<ErrorEvent::Exception> exception,
                                   String folder,
                                   String message);

// thread-safe, not signal-safe
ErrorCodeOr<void> SubmitCrash(Sentry& sentry,
                              Optional<StacktraceStack> const& stacktrace,
                              Optional<ErrorEvent::Thread> thread,
                              Optional<ErrorEvent::Exception> exception,
                              String message,
                              Arena& scratch_arena,
                              SubmissionOptions options);

// thread-safe, not signal-safe
ErrorCodeOr<void> WriteErrorToFile(Sentry& sentry, ErrorEvent const& event);

ErrorCodeOr<void> WriteFeedbackToFile(Sentry& sentry, FeedbackEvent const& feedback);

// Ends the session without using the network: ConsumeAndSubmitErrorFiles submits the file later.
ErrorCodeOr<void> WriteSessionEndToFile(Sentry& sentry);

// These submit one file at a time, each blocking on the network. They stop before the next file once
// stop_requested is set.
ErrorCodeOr<void> ConsumeAndSubmitDisasterFiles(Sentry& sentry,
                                                String folder,
                                                Arena& scratch_arena,
                                                Atomic<bool> const& stop_requested);

ErrorCodeOr<void> ConsumeAndSubmitErrorFiles(Sentry& sentry,
                                             String folder,
                                             Arena& scratch_arena,
                                             Atomic<bool> const& stop_requested);

} // namespace sentry
