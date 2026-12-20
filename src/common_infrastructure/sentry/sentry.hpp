// Copyright 2025-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "foundation/foundation.hpp"
#include "os/filesystem.hpp"
#include "os/web.hpp"
#include "utils/debug/debug.hpp"
#include "utils/json/json_writer.hpp"
#include "utils/logger/logger.hpp"

#include "common_infrastructure/final_binary_type.hpp"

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
PUBLIC void AddGlobalTag(GlobalTags& tags, String key, String value) {
    ASSERT(key.size);
    ASSERT(tags.size < tags.items.size);
    auto& tag = tags.items[tags.size];
    ASSERT(key.size <= tag.key_buffer.size);

    if (!value.size) return;
    if (!IsValidUtf8(value)) return;
    if (value.size > tag.value_buffer.size)
        value.size = FindUtf8TruncationPoint(value, tag.value_buffer.size);
    if (!value.size) return;

    CopyMemory(tag.key_buffer.data, key.data, key.size);
    tag.key_size = (u8)key.size;
    CopyMemory(tag.value_buffer.data, value.data, value.size);
    tag.value_size = (u8)value.size;
    ++tags.size;
}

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
    ArenaAllocator arena {Malloc::Instance()};
};

struct FeedbackEvent {
    static constexpr usize k_max_message_length = 4096;
    String message;
    Optional<String> email;
    bool include_diagnostics {};
    Optional<String> associated_event_id {};
};

struct Feedback : FeedbackEvent {
    ArenaAllocator arena {Malloc::Instance()};
};

struct DsnInfo {
    String dsn;
    String host;
    String project_id;
    String public_key;
};

struct Sentry {
    Optional<fmt::UuidArray> device_id {};
    DsnInfo dsn {};
    fmt::UuidArray session_id {};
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
    Optional<fmt::UuidArray> top_level_event_id {};
    bool added_event = false;
    Writer* writer {};
};

namespace detail {

// NOTE: in Sentry, releases are created when an Event payload is sent with a release tag for the
// first time.
static constexpr String k_release = "floe@" FLOE_VERSION_STRING;
static constexpr usize k_max_message_length = 8192;
static constexpr String k_environment = PRODUCTION_BUILD ? "production"_s : "development"_s;
static constexpr String k_user_agent = "floe/" FLOE_VERSION_STRING;

// The default fingerprinting algorithm doesn't produce great results for us, so we can manually set it.
// Sentry uses the fingerprint to group events into 'issues'.
static constexpr bool k_use_custom_fingerprint = false;

// Production binaries are stripped of debug info and their symbols are uploaded to Sentry separately, so we
// send the module's identity and let Sentry symbolicate. Development binaries are symbolicated on the client.
static constexpr bool k_send_debug_meta = PRODUCTION_BUILD;

constexpr auto k_report_file_extension = "floe-report"_ca;

static fmt::UuidArray Uuid(Atomic<u64>& seed) {
    u64 s = seed.FetchAdd(1, RmwMemoryOrder::Relaxed);
    auto result = fmt::Uuid(s);
    seed.Store(s, StoreMemoryOrder::Relaxed);
    return result;
}

static String UniqueErrorFilepath(String folder, Atomic<u64>& seed, Allocator& allocator) {
    auto s = seed.FetchAdd(1, RmwMemoryOrder::Relaxed);
    auto const filename = UniqueFilename("", ConcatArrays("."_ca, k_report_file_extension), s);
    seed.Store(s, StoreMemoryOrder::Relaxed);
    return path::Join(allocator, Array {folder, filename});
}

enum class SubmitFileResult : u8 {
    DeleteFile,
    LeaveFile,
    HideFile,
};

static ErrorCodeOr<void> ConsumeAndSubmitFiles(Sentry& sentry,
                                               String folder,
                                               String wildcard,
                                               ArenaAllocator& scratch_arena,
                                               FunctionRef<SubmitFileResult(String file_data)> submit_file) {
    if constexpr (!k_online_reporting) return k_success;
    if (sentry.online_reporting_disabled.Load(LoadMemoryOrder::Relaxed)) return k_success;
    ASSERT(path::IsAbsolute(folder));
    if constexpr (!IS_LINUX) ASSERT(IsValidUtf8(folder));

    auto const entries = TRY(FindEntriesInFolder(scratch_arena,
                                                 folder,
                                                 {
                                                     .options {
                                                         .wildcard = wildcard,
                                                     },
                                                     .recursive = false,
                                                     .only_file_type = FileType::File,
                                                 }));

    if (entries.size) {
        auto const temp_dir = TRY(TemporaryDirectoryOnSameFilesystemAs(folder, scratch_arena));
        DEFER { auto _ = Delete(temp_dir, {.type = DeleteOptions::Type::DirectoryRecursively}); };

        ArrayList<char> full_path {};
        Assign(full_path, scratch_arena, folder);
        Append(full_path, scratch_arena, path::k_dir_separator);
        auto const full_path_len = full_path.size;
        Reserve(full_path, scratch_arena, full_path.size + 40);

        ArrayList<char> temp_full_path {};
        Assign(temp_full_path, scratch_arena, temp_dir);
        Append(temp_full_path, scratch_arena, path::k_dir_separator);
        auto const temp_full_path_len = temp_full_path.size;
        Reserve(temp_full_path, scratch_arena, temp_full_path.size + 40);

        for (auto const entry : entries) {
            // construct the full path
            Resize(full_path, scratch_arena, full_path_len);
            AppendSpan(full_path, scratch_arena, entry.subpath);

            // construct the new temp path
            Resize(temp_full_path, scratch_arena, temp_full_path_len);
            AppendSpan(temp_full_path, scratch_arena, entry.subpath);

            // Move the file into the temporary directory, this will be atomic so that other processes don't
            // try and submit the same report file.
            if (auto const o = Rename(full_path, temp_full_path); o.HasError()) {
                if (o.Error() == FilesystemError::PathDoesNotExist) continue;
                LogError(ModuleName::ErrorReporting, "Couldn't move report file: {}", o.Error());
                continue;
            }

            // We now have exclusive access to the file.

            auto file_data = TRY_OR(ReadEntireFile(temp_full_path, scratch_arena), {
                LogError(ModuleName::ErrorReporting, "Couldn't read report file: {}", error);
                auto _ = Rename(temp_full_path, full_path); // Put it back where we found it.
                continue;
            });

            switch (submit_file(file_data)) {
                case SubmitFileResult::DeleteFile: {
                    break;
                }
                case SubmitFileResult::LeaveFile: {
                    auto _ = Rename(temp_full_path, full_path); // Put it back where we found it.
                    break;
                }
                case SubmitFileResult::HideFile: {
                    auto destination = full_path.Items();
                    destination.RemoveSuffix(path::Extension(full_path).size);
                    auto _ = Rename(temp_full_path, destination); // Put it back but without the extension.
                    break;
                }
            }
        }
    }

    return k_success;
}

} // namespace detail

String DeviceIdPath(ArenaAllocator& arena, bool create);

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
PUBLIC ErrorCodeOr<void> EnvelopeAddHeader(Sentry& sentry, EnvelopeWriter& writer, bool include_sent_at) {
    json::WriteContext json_writer {
        .out = *writer.writer,
        .add_whitespace = false,
    };
    if (!writer.top_level_event_id) writer.top_level_event_id = detail::Uuid(sentry.seed);

    TRY(json::WriteObjectBegin(json_writer));
    if constexpr (k_online_reporting) {
        if (sentry.dsn.dsn.size) TRY(json::WriteKeyValue(json_writer, "dsn", sentry.dsn.dsn));
    }
    if (include_sent_at) TRY(json::WriteKeyValue(json_writer, "sent_at", UtcTimeNow()));
    TRY(json::WriteKeyValue(json_writer, "event_id", *writer.top_level_event_id));
    TRY(json::WriteObjectEnd(json_writer));
    TRY(writer.writer->WriteChar('\n'));

    return k_success;
}

enum class SessionStatus : u8 {
    Ok,
    EndedNormally,
    Crashed,
};

// thread-safe (for Sentry), signal-safe
// https://develop.sentry.dev/sdk/telemetry/sessions/
// "Sessions are updated from events sent in. The most recent event holds the entire session state."
// "A session does not have to be started in order to crash. Just reporting a crash is sufficient."
[[maybe_unused]] PUBLIC ErrorCodeOr<void> EnvelopeAddSessionUpdate(Sentry& sentry,
                                                                   EnvelopeWriter& writer,
                                                                   SessionStatus status,
                                                                   Optional<u32> extra_num_errors = {}) {
    // "A session can exist in two states: in progress or terminated. A terminated session must not
    // receive further updates. exited, crashed and abnormal are all terminal states. When a session
    // reaches this state the client must not report any more session updates or start a new session."
    switch (status) {
        case SessionStatus::Ok:
            if (sentry.session_ended.Load(LoadMemoryOrder::Acquire)) return k_success;
            break;
        case SessionStatus::EndedNormally:
        case SessionStatus::Crashed:
            if (sentry.session_ended.Exchange(true, RmwMemoryOrder::AcquireRelease)) return k_success;
            break;
    }

    auto const now = MicrosecondsSinceEpoch();

    s64 expected = 0;
    auto const init = sentry.session_started_microsecs.CompareExchangeStrong(expected,
                                                                             now,
                                                                             RmwMemoryOrder::AcquireRelease,
                                                                             LoadMemoryOrder::Acquire);
    auto const started_microsecs = init ? now : expected;

    auto const num_errors = ({
        auto e = sentry.session_num_errors.Load(LoadMemoryOrder::Acquire);
        if (extra_num_errors) e += *extra_num_errors;
        // "It's important that this counter is also incremented when a session goes to crashed. (eg: the
        // crash itself is always an error as well)."
        if (status == SessionStatus::Crashed) e += 1;
        e;
    });

    json::WriteContext json_writer {
        .out = *writer.writer,
        .add_whitespace = false,
    };

    // Item header (session)
    json::ResetWriter(json_writer);
    TRY(json::WriteObjectBegin(json_writer));
    TRY(json::WriteKeyValue(json_writer, "type", "session"));
    TRY(json::WriteObjectEnd(json_writer));
    TRY(writer.writer->WriteChar('\n'));

    // Item payload (session)
    json::ResetWriter(json_writer);
    TRY(json::WriteObjectBegin(json_writer));
    TRY(json::WriteKeyValue(json_writer, "sid", sentry.session_id));
    TRY(json::WriteKeyValue(json_writer, "status", ({
                                String s;
                                switch (status) {
                                    case SessionStatus::Ok: s = "ok"; break;
                                    case SessionStatus::EndedNormally: s = "exited"; break;
                                    case SessionStatus::Crashed: s = "crashed"; break;
                                }
                                s;
                            })));
    if (sentry.device_id) TRY(json::WriteKeyValue(json_writer, "did", *sentry.device_id));
    TRY(json::WriteKeyValue(json_writer,
                            "seq",
                            sentry.session_sequence.FetchAdd(1, RmwMemoryOrder::AcquireRelease)));
    TRY(json::WriteKeyValue(json_writer, "timestamp", UtcTimeFromMicrosecondsSinceEpoch(now)));
    TRY(json::WriteKeyValue(json_writer, "started", UtcTimeFromMicrosecondsSinceEpoch(started_microsecs)));
    TRY(json::WriteKeyValue(json_writer, "init", init));
    TRY(json::WriteKeyValue(json_writer, "errors", num_errors));
    {
        TRY(json::WriteKeyObjectBegin(json_writer, "attrs"));
        TRY(json::WriteKeyValue(json_writer, "release", detail::k_release));
        TRY(json::WriteKeyValue(json_writer, "environment", detail::k_environment));
        TRY(json::WriteKeyValue(json_writer, "user_agent", detail::k_user_agent));
        TRY(json::WriteObjectEnd(json_writer));
    }
    TRY(json::WriteObjectEnd(json_writer));
    TRY(writer.writer->WriteChar('\n'));

    return k_success;
}

struct AddEventOptions {
    bool signal_safe = true;
    bool diagnostics = true;

    // In Sentry, feedback is just variation of an ErrorEvent except it will have a different type in the
    // header (feedback instead of event), and it will have a "feedback" object in the "contexts". Because
    // it's so similar, we just add 'feedback' as an optional setting.
    Optional<FeedbackEvent> feedback {};
};

// NOTE: our own filepaths should be relative because we use -fmacro-prefix-map
// -fdebug-prefix-map and -ffile-prefix-map. We ignore absolute paths because they could
// contain usernames.
//
// NOTE: on Windows, there might be Linux paths in the stacktrace because the Windows
// binary is built using Linux. These stacktraces are from the build machine and are
// therefore harmless. They will not be detected by path::IsAbsolute() since that will be
// checking for Windows filepaths.
static bool ShouldSendFilepath(String path) {
    if (path.size == 0) return false;
    if (path::IsAbsolute(path)) return false;
    return true; // Relative paths are ok.
}

// thread-safe (for Sentry), signal-safe if signal_safe is true
// NOTE (Jan 2025): There's no pure informational concept in Sentry. All events are 'issues' regardless of
// their level.
[[maybe_unused]] PUBLIC ErrorCodeOr<void>
EnvelopeAddEvent(Sentry& sentry, EnvelopeWriter& writer, ErrorEvent event, AddEventOptions options) {
    ASSERT(event.tags.size < 100, "too many tags");
    ASSERT(!(writer.added_event && options.feedback), "can't add feedback and event in the same envelope");
    ASSERT(!(options.feedback && options.diagnostics),
           "Sentry silently rejects feedback with other contexts/user");
    if (!options.feedback) writer.added_event = true;

    switch (event.level) {
        case ErrorEvent::Level::Fatal:
        case ErrorEvent::Level::Error:
            sentry.session_num_errors.FetchAdd(1, RmwMemoryOrder::AcquireRelease);
            break;
        case ErrorEvent::Level::Warning:
        case ErrorEvent::Level::Info:
        case ErrorEvent::Level::Debug: break;
    }

    json::WriteContext json_writer {
        .out = *writer.writer,
        .add_whitespace = false,
    };
    auto const timestamp = UtcTimeNow();
    auto const event_id = detail::Uuid(sentry.seed);
    if (!writer.top_level_event_id) writer.top_level_event_id = detail::Uuid(sentry.seed);

    // Item header (event)
    json::ResetWriter(json_writer);
    TRY(json::WriteObjectBegin(json_writer));
    TRY(json::WriteKeyValue(json_writer, "type", options.feedback ? "feedback"_s : "event"_s));
    TRY(json::WriteKeyValue(json_writer, "event_id", event_id));
    TRY(json::WriteObjectEnd(json_writer));
    TRY(writer.writer->WriteChar('\n'));

    // Item payload (event)
    json::ResetWriter(json_writer);
    TRY(json::WriteObjectBegin(json_writer));
    TRY(json::WriteKeyValue(json_writer, "event_id", event_id));
    TRY(json::WriteKeyValue(json_writer, "timestamp", timestamp));
    TRY(json::WriteKeyValue(json_writer, "platform", "native"));
    TRY(json::WriteKeyValue(json_writer, "level", event.LevelString()));
    TRY(json::WriteKeyValue(json_writer, "release", detail::k_release));
    TRY(json::WriteKeyValue(json_writer, "environment", detail::k_environment));

    // tags
    TRY(json::WriteKeyObjectBegin(json_writer, "tags"));
    for (auto const& tag : event.tags) {
        if (!tag.key.size) continue;
        if (!tag.value.size) continue;
        if (tag.key.size >= 200) continue;
        if (tag.value.size >= 200) continue;
        TRY(json::WriteKeyValue(json_writer, tag.key, tag.value));
    }
    if (options.diagnostics) {
        for (auto const& tag : GetGlobalTags())
            TRY(json::WriteKeyValue(json_writer, tag.Key(), tag.Value()));
        TRY(json::WriteKeyValue(json_writer, "app_type", ToString(g_final_binary_type)));
    }
    TRY(json::WriteObjectEnd(json_writer));

    // message
    if (event.message.size) {
        if (event.message.size > detail::k_max_message_length) [[unlikely]]
            event.message.size = FindUtf8TruncationPoint(event.message, detail::k_max_message_length);
        TRY(json::WriteKeyObjectBegin(json_writer, "message"));
        TRY(json::WriteKeyValue(json_writer, "formatted", event.message));
        TRY(json::WriteObjectEnd(json_writer));
    }

    auto fingerprint = HashInit();

    // Sentry's grouping algorithm reads frames from exception.stacktrace, not threads.values[*].stacktrace.
    // When both an exception and the crashed thread's stack are present, the spec is to put the frames on
    // the exception and leave the matching thread entry stacktrace-less, linking them via thread_id.
    // See https://develop.sentry.dev/sdk/data-model/event-payloads/threads/
    auto const write_stacktrace_object = [&]() -> ErrorCodeOr<void> {
        TRY(json::WriteKeyObjectBegin(json_writer, "stacktrace"));
        TRY(json::WriteKeyArrayBegin(json_writer, "frames"));
        ErrorCodeOr<void> stacktrace_error = k_success;
        StacktraceToCallback(
            *event.stacktrace,
            [&](FrameInfo const& frame) {
                auto try_write = [&]() -> ErrorCodeOr<void> {
                    TRY(json::WriteObjectBegin(json_writer));

                    TRY(json::WriteKeyValue(json_writer,
                                            "instruction_addr",
                                            fmt::FormatInline<32>("0x{x}", frame.address)));

                    if (ShouldSendFilepath(frame.filename) && frame.filename != "???"_s)
                        TRY(json::WriteKeyValue(json_writer, "filename", frame.filename));

                    auto const in_self_module = frame.in_self_module == InSelfModule::Yes;

                    if (frame.in_self_module != InSelfModule::Unknown) {
                        TRY(json::WriteKeyValue(json_writer, "in_app", in_self_module));
                        if (in_self_module) HashUpdate(fingerprint, frame.filename);
                    }

                    if (frame.line > 0) {
                        TRY(json::WriteKeyValue(json_writer, "lineno", frame.line));
                        if (in_self_module) HashUpdate(fingerprint, frame.line);
                    }

                    if (frame.column > 0) {
                        TRY(json::WriteKeyValue(json_writer, "colno", frame.column));
                        if (in_self_module) HashUpdate(fingerprint, frame.column);
                    }

                    if (frame.function_name.size && frame.function_name != "???"_s)
                        TRY(json::WriteKeyValue(json_writer, "function", frame.function_name));

                    TRY(json::WriteObjectEnd(json_writer));

                    return k_success;
                };
                if (!stacktrace_error.HasError()) stacktrace_error = try_write();
            },
            {
                .ansi_colours = false,
                .demangle = !options.signal_safe,
            });
        TRY(stacktrace_error);
        TRY(json::WriteArrayEnd(json_writer));
        TRY(json::WriteObjectEnd(json_writer));
        return k_success;
    };

    auto const has_stacktrace = event.stacktrace && event.stacktrace->size;

    // exception
    if (event.exception) {
        TRY(json::WriteKeyObjectBegin(json_writer, "exception"));
        TRY(json::WriteKeyArrayBegin(json_writer, "values"));
        TRY(json::WriteObjectBegin(json_writer));
        TRY(json::WriteKeyValue(json_writer, "type", event.exception->type));
        TRY(json::WriteKeyValue(json_writer, "value", event.exception->value));
        if (event.thread) TRY(json::WriteKeyValue(json_writer, "thread_id", event.thread->id));
        if (has_stacktrace) TRY(write_stacktrace_object());
        TRY(json::WriteObjectEnd(json_writer));
        TRY(json::WriteArrayEnd(json_writer));
        TRY(json::WriteObjectEnd(json_writer));
    }

    if (event.thread) {
        auto const& thread = *event.thread;
        TRY(json::WriteKeyObjectBegin(json_writer, "threads"));
        TRY(json::WriteKeyArrayBegin(json_writer, "values"));

        // NOTE: Sentry doesn't show the thread ID on their web UI if there's only one thread in this object.
        // So we add a fake thread.
        TRY(json::WriteObjectBegin(json_writer));
        TRY(json::WriteKeyValue(json_writer, "id", 999999));
        TRY(json::WriteKeyValue(json_writer, "name", "fake"));
        TRY(json::WriteKeyObjectBegin(json_writer, "stacktrace"));
        TRY(json::WriteObjectEnd(json_writer));
        TRY(json::WriteObjectEnd(json_writer));

        TRY(json::WriteObjectBegin(json_writer));
        TRY(json::WriteKeyValue(json_writer, "id", thread.id));
        TRY(json::WriteKeyValue(json_writer, "current", true));
        if (thread.name) TRY(json::WriteKeyValue(json_writer, "name", *thread.name));
        if (thread.is_main) TRY(json::WriteKeyValue(json_writer, "main", *thread.is_main));
        if (event.exception) TRY(json::WriteKeyValue(json_writer, "crashed", true));
        // For non-crash events, attach the stacktrace to the thread. For crash events, the frames are
        // already on the exception above and duplicating them here would defeat Sentry's auto-linking.
        if (has_stacktrace && !event.exception) TRY(write_stacktrace_object());
        TRY(json::WriteObjectEnd(json_writer));
        TRY(json::WriteArrayEnd(json_writer));
        TRY(json::WriteObjectEnd(json_writer));
    } else if (has_stacktrace && !event.exception) {
        TRY(write_stacktrace_object());
    }

    if (has_stacktrace && detail::k_send_debug_meta) {
        if (auto const image = CurrentModuleImage(); image && image->debug_id.size) {
            // https://develop.sentry.dev/sdk/data-model/event-payloads/debugmeta/
            TRY(json::WriteKeyObjectBegin(json_writer, "debug_meta"));
            TRY(json::WriteKeyArrayBegin(json_writer, "images"));
            TRY(json::WriteObjectBegin(json_writer));
            TRY(json::WriteKeyValue(json_writer, "type", image->type));
            TRY(json::WriteKeyValue(json_writer,
                                    "image_addr",
                                    fmt::FormatInline<32>("0x{x}", image->image_addr)));
            TRY(json::WriteKeyValue(json_writer, "image_size", image->image_size));
            TRY(json::WriteKeyValue(json_writer,
                                    "image_vmaddr",
                                    fmt::FormatInline<32>("0x{x}", image->image_vmaddr)));
            TRY(json::WriteKeyValue(json_writer, "debug_id", image->debug_id));
            if (image->code_id.size) TRY(json::WriteKeyValue(json_writer, "code_id", image->code_id));
            if (image->code_file.size) TRY(json::WriteKeyValue(json_writer, "code_file", image->code_file));
            if (image->debug_file.size)
                TRY(json::WriteKeyValue(json_writer, "debug_file", image->debug_file));
            TRY(json::WriteObjectEnd(json_writer));
            TRY(json::WriteArrayEnd(json_writer));
            TRY(json::WriteObjectEnd(json_writer));
        }
    }

    if constexpr (detail::k_use_custom_fingerprint) {
        if (fingerprint == HashInit()) HashUpdate(fingerprint, event.message);
        TRY(json::WriteKeyArrayBegin(json_writer, "fingerprint"));
        TRY(json::WriteValue(json_writer, fmt::IntToString(fingerprint)));
        TRY(json::WriteArrayEnd(json_writer));
    }

    // breadcrumbs
    if (!options.signal_safe && options.diagnostics) {
        TRY(json::WriteKeyArrayBegin(json_writer, "breadcrumbs"));

        auto const log_messages = GetLatestLogMessages();
        usize pos = 0;
        while (true) {
            auto const message = log_messages.Next(pos);
            if (!message) break;
            // We are not expecting any log messages to contain paths because they could contain usernames. We
            // have a policy of only ever logging non-personal information. However, let's have a safety net
            // just in case.
            {
                String path_start;
                if constexpr (IS_WINDOWS)
                    path_start = "C:\\";
                else if constexpr (IS_MACOS)
                    path_start = "/Users/";
                else if constexpr (IS_LINUX)
                    path_start = "/home/";
                if (ContainsSpan(message->message, path_start)) {
                    if constexpr (!PRODUCTION_BUILD) Panic("log message contains a path");
                    continue;
                }
            }

            TRY(json::WriteObjectBegin(json_writer));
            TRY(json::WriteKeyValue(json_writer, "message", message->message));
            TRY(json::WriteKeyValue(json_writer, "timestamp", message->seconds_since_epoch));
            TRY(json::WriteObjectEnd(json_writer));
        }

        TRY(json::WriteArrayEnd(json_writer));
    }

    if (options.diagnostics && sentry.user_context_json.size) {
        TRY(writer.writer->WriteChar(','));
        TRY(writer.writer->WriteChars(sentry.user_context_json));
    }

    // insert the common context
    if (options.diagnostics || options.feedback) {
        TRY(json::WriteKeyObjectBegin(json_writer, "contexts"));

        if (options.diagnostics) {
            TRY(writer.writer->WriteChars(sentry.device_context_json));
            if (sentry.device_context_json.size && sentry.os_context_json.size)
                TRY(writer.writer->WriteChar(','));
            TRY(writer.writer->WriteChars(sentry.os_context_json));
        }

        if (options.feedback) {
            TRY(json::WriteKeyObjectBegin(json_writer, "feedback"));
            if (options.feedback->email)
                TRY(json::WriteKeyValue(json_writer, "contact_email", *options.feedback->email));
            TRY(json::WriteKeyValue(json_writer, "message", options.feedback->message));
            if (options.feedback->associated_event_id)
                TRY(json::WriteKeyValue(json_writer,
                                        "associated_event_id",
                                        *options.feedback->associated_event_id));
            TRY(json::WriteObjectEnd(json_writer));
        }

        TRY(json::WriteObjectEnd(json_writer));
    }

    TRY(json::WriteObjectEnd(json_writer));
    TRY(writer.writer->WriteChar('\n'));

    return k_success;
}

// thread-safe, not signal-safe
[[maybe_unused]] PUBLIC ErrorCodeOr<void>
EnvelopeAddFeedback(Sentry& sentry, EnvelopeWriter& writer, FeedbackEvent feedback) {
    ASSERT(feedback.message.size <= FeedbackEvent::k_max_message_length);

    TRY(EnvelopeAddEvent(sentry,
                         writer,
                         {
                             .level = ErrorEvent::Level::Info,
                             .message = {},
                             .tags = {},
                         },
                         {
                             .signal_safe = false,
                             .diagnostics = false,
                             .feedback = feedback,
                         }));

    return k_success;
}

struct SubmissionOptions {
    bool write_to_file_if_needed = true;
    Writer* response = nullptr;
    RequestOptions request_options {};
};

// threadsafe (for Sentry), not signal-safe
// Blocks until the submission is complete. If the submission fails, it will write the envelope to a file if
// write_to_file_if_needed is true.
PUBLIC ErrorCodeOr<fmt::UuidArray> SubmitEnvelope(Sentry& sentry,
                                                  String envelope_without_header,
                                                  EnvelopeWriter const* existing_writer,
                                                  ArenaAllocator& scratch_arena,
                                                  SubmissionOptions options) {
    ASSERT(envelope_without_header.size);

    AllocatingWriter envelope {scratch_arena};
    envelope.Reserve(envelope_without_header.size + 200);
    EnvelopeWriter writer;
    if (existing_writer) writer = *existing_writer;
    writer.writer = &envelope.writer;

    MUST(EnvelopeAddHeader(sentry, writer, true));
    auto const online_envelope_header_size = envelope.Written().size;
    envelope.Append(envelope_without_header);

    bool sent_online_successfully = false;
    ErrorCodeOr<void> result = k_success;

    if (!sentry.online_reporting_disabled.Load(LoadMemoryOrder::Relaxed) && k_online_reporting) {
        auto const envelope_url = fmt::Format(scratch_arena,
                                              "https://{}:443/api/{}/envelope/",
                                              sentry.dsn.host,
                                              sentry.dsn.project_id);

        auto const headers = Array {
            "Content-Type: application/x-sentry-envelope"_s,
            fmt::Format(scratch_arena,
                        "X-Sentry-Auth: Sentry sentry_version=7, sentry_client={}, sentry_key={}",
                        detail::k_user_agent,
                        sentry.dsn.public_key),
            fmt::Format(scratch_arena, "Content-Length: {}", envelope.Written().size),
            fmt::Format(scratch_arena,
                        "User-Agent: {} ({})"_s,
                        detail::k_user_agent,
                        IS_WINDOWS ? "Windows"
                        : IS_LINUX ? "Linux"
                                   : "macOS"),
        };

        ASSERT(!options.request_options.headers.size);
        options.request_options.headers = headers;

        auto const o =
            HttpsPost(envelope_url, envelope.WrittenString(), options.response, options.request_options);

        // If there's an error other than just the internet being down, we want to capture that too.
        if (options.write_to_file_if_needed && o.HasError() && o.Error() != WebError::NetworkError) {
            auto _ = EnvelopeAddEvent(
                sentry,
                writer,
                {
                    .level = ErrorEvent::Level::Error,
                    .message = fmt::Format(scratch_arena, "Failed to send to Sentry: {}", o.Error()),
                },
                {
                    .signal_safe = false,
                    .diagnostics = true,
                });
        }

        if (o.Succeeded()) sent_online_successfully = true;

        result = o;
    }

    if (!sent_online_successfully && options.write_to_file_if_needed) {
        InitLogFolderIfNeeded();
        auto file = TRY(OpenFile(detail::UniqueErrorFilepath(*LogFolder(), sentry.seed, scratch_arena),
                                 FileMode::WriteNoOverwrite()));
        EnvelopeWriter file_writer = writer;
        Array<u8, Kb(4)> buffer;
        auto file_byte_writer = file.Writer(buffer);
        DEFER { file_byte_writer.DiscardBuffered(); };
        file_writer.writer = &file_byte_writer;

        // Write a head to the file. Since we're writing to file we shouldn't include sent_at.
        TRY(EnvelopeAddHeader(sentry, file_writer, false));

        // Write the envelope items to the file, _excluding_ the already existing header since we just wrote a
        // new one.
        TRY(file_byte_writer.WriteBytes(envelope.Written().SubSpan(online_envelope_header_size)));
        TRY(file_byte_writer.Flush());

        return *writer.top_level_event_id;
    }

    if (result.HasError()) return result.Error();
    return *writer.top_level_event_id;
}

// thread-safe, signal-safe on Unix
PUBLIC ErrorCodeOr<void> WriteCrashToFile(Sentry& sentry,
                                          Optional<StacktraceStack> const& stacktrace,
                                          Optional<ErrorEvent::Thread> thread,
                                          Optional<ErrorEvent::Exception> exception,
                                          String folder,
                                          String message,
                                          Allocator& scratch_allocator) {
    auto file = TRY(OpenFile(detail::UniqueErrorFilepath(folder, sentry.seed, scratch_allocator),
                             FileMode::WriteNoOverwrite()));
    Array<u8, Kb(4)> buffer;
    auto file_writer = file.Writer(buffer);
    DEFER { file_writer.DiscardBuffered(); };
    EnvelopeWriter writer {.writer = &file_writer};

    TRY(EnvelopeAddHeader(sentry, writer, false));
    TRY(EnvelopeAddEvent(sentry,
                         writer,
                         {
                             .level = ErrorEvent::Level::Fatal,
                             .message = message,
                             .stacktrace = stacktrace,
                             .thread = thread,
                             .exception = exception,
                         },
                         {
                             .signal_safe = !IS_WINDOWS,
                             .diagnostics = true,
                         }));
    if constexpr (k_online_reporting) TRY(EnvelopeAddSessionUpdate(sentry, writer, SessionStatus::Crashed));

    return file_writer.Flush();
}

// thread-safe, not signal-safe
PUBLIC ErrorCodeOr<void> SubmitCrash(Sentry& sentry,
                                     Optional<StacktraceStack> const& stacktrace,
                                     Optional<ErrorEvent::Thread> thread,
                                     Optional<ErrorEvent::Exception> exception,
                                     String message,
                                     ArenaAllocator& scratch_arena,
                                     SubmissionOptions options) {
    AllocatingWriter envelope_without_header {scratch_arena};
    EnvelopeWriter writer = {.writer = &envelope_without_header.writer};

    MUST(EnvelopeAddEvent(sentry,
                          writer,
                          {
                              .level = ErrorEvent::Level::Fatal,
                              .message = message,
                              .stacktrace = stacktrace,
                              .thread = thread,
                              .exception = exception,
                          },
                          {
                              .signal_safe = false,
                              .diagnostics = true,
                          }));
    if constexpr (k_online_reporting) MUST(EnvelopeAddSessionUpdate(sentry, writer, SessionStatus::Crashed));
    TRY(SubmitEnvelope(sentry, envelope_without_header.WrittenString(), &writer, scratch_arena, options));

    return k_success;
}

static ErrorCodeOr<File> OpenEnvelopeFileAndAddHeader(Sentry& sentry) {
    PathArena path_arena {PageAllocator::Instance()};
    InitLogFolderIfNeeded();
    auto file = TRY(OpenFile(detail::UniqueErrorFilepath(*LogFolder(), sentry.seed, path_arena),
                             FileMode::WriteNoOverwrite()));
    Array<u8, 256> buffer;
    auto file_writer = file.Writer(buffer);
    DEFER { file_writer.DiscardBuffered(); };
    EnvelopeWriter writer {.writer = &file_writer};
    TRY(EnvelopeAddHeader(sentry, writer, false));
    TRY(file_writer.Flush());
    return file;
}

// thread-safe, not signal-safe
PUBLIC ErrorCodeOr<void> WriteErrorToFile(Sentry& sentry, ErrorEvent const& event) {
    auto file = TRY(OpenEnvelopeFileAndAddHeader(sentry));
    Array<u8, Kb(4)> buffer;
    auto file_writer = file.Writer(buffer);
    DEFER { file_writer.DiscardBuffered(); };
    EnvelopeWriter writer {.writer = &file_writer};
    TRY(EnvelopeAddEvent(sentry, writer, event, {.signal_safe = false, .diagnostics = true}));
    return file_writer.Flush();
}

PUBLIC ErrorCodeOr<void> WriteFeedbackToFile(Sentry& sentry, FeedbackEvent const& feedback) {
    auto file = TRY(OpenEnvelopeFileAndAddHeader(sentry));
    Array<u8, Kb(4)> buffer;
    auto file_writer = file.Writer(buffer);
    DEFER { file_writer.DiscardBuffered(); };
    EnvelopeWriter writer {.writer = &file_writer};
    TRY(EnvelopeAddFeedback(sentry, writer, feedback));
    return file_writer.Flush();
}

PUBLIC ErrorCodeOr<void>
ConsumeAndSubmitDisasterFiles(Sentry& sentry, String folder, ArenaAllocator& scratch_arena) {
    constexpr auto k_wildcard = ConcatArrays("*."_ca, k_floe_disaster_file_extension);
    return detail::ConsumeAndSubmitFiles(
        sentry,
        folder,
        k_wildcard,
        scratch_arena,
        [&scratch_arena, &sentry](String file_data) -> detail::SubmitFileResult {
            // We have a message to send to Sentry - the file_data.

            AllocatingWriter envelope {scratch_arena};
            EnvelopeWriter writer = {.writer = &envelope.writer};
            MUST(EnvelopeAddEvent(sentry,
                                  writer,
                                  {
                                      .level = ErrorEvent::Level::Warning,
                                      .message = file_data,
                                      .exception =
                                          ErrorEvent::Exception {
                                              .type = "Disaster",
                                              .value = file_data,
                                          },
                                  },
                                  {
                                      .signal_safe = false,
                                      .diagnostics = false,
                                  }));
            AllocatingWriter response {scratch_arena};
            TRY_OR(SubmitEnvelope(sentry,
                                  envelope.WrittenString(),
                                  &writer,
                                  scratch_arena,
                                  {
                                      .write_to_file_if_needed = false,
                                      .response = &response.writer,
                                  }),
                   {
                       LogError(ModuleName::ErrorReporting,
                                "Couldn't send disaster to Sentry: {}. {}",
                                error,
                                response.WrittenString());
                       return detail::SubmitFileResult::LeaveFile;
                   });
            return detail::SubmitFileResult::DeleteFile;
        });
}

PUBLIC ErrorCodeOr<void>
ConsumeAndSubmitErrorFiles(Sentry& sentry, String folder, ArenaAllocator& scratch_arena) {
    return detail::ConsumeAndSubmitFiles(
        sentry,
        folder,
        ConcatArrays("*."_ca, detail::k_report_file_extension),
        scratch_arena,
        [&scratch_arena, &sentry](String envelope_without_header) -> detail::SubmitFileResult {
            // Remove the envelope header, SendSentryEnvelope will add another one with correct sent_at.
            // This is done by removing everything up to and including the first newline.
            auto const newline = Find(envelope_without_header, '\n');
            if (!newline) return detail::SubmitFileResult::DeleteFile; // File is invalid, delete it.
            envelope_without_header.RemovePrefix(*newline + 1);
            if (envelope_without_header.size == 0)
                return detail::SubmitFileResult::DeleteFile; // File is invalid, delete it.

            AllocatingWriter response {scratch_arena};

            TRY_OR(SubmitEnvelope(sentry,
                                  envelope_without_header,
                                  nullptr,
                                  scratch_arena,
                                  {
                                      .write_to_file_if_needed = false,
                                      .response = &response.writer,
                                      .request_options =
                                          {
                                              .timeout_seconds = 5,
                                          },
                                  }),
                   {
                       LogError(ModuleName::ErrorReporting,
                                "Couldn't send report to Sentry: {}. {}",
                                error,
                                response.WrittenString());

                       if (error == WebError::Non200Response) {
                           // There's something wrong with the envelope. We shall keep it, but hidden from
                           // this function finding it again. This leaves us with the option for users to
                           // submit these files manually for debugging.
                           return detail::SubmitFileResult::HideFile;
                       }

                       // We failed for a probably transient reason. Keep the file around for next time this
                       // function runs.
                       return detail::SubmitFileResult::LeaveFile;
                   });

            // We successfully sent the envelope. We can delete the file.
            return detail::SubmitFileResult::DeleteFile;
        });
}

} // namespace sentry
