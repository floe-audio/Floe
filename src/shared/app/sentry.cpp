// Copyright 2025 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "sentry.hpp"

#include "base/diagnostics/logger.hpp"
#include "base/json/json_writer.hpp"
#include "base/os/filesystem.hpp"
#include "base/testing/test_framework.hpp"

#include "shared/app/error_reporting.hpp"
#include "shared/app/preferences.hpp"
#include "shared/app/sentry_background_queue.hpp"

namespace sentry {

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

static UuidArray Uuid(Atomic<u64>& seed) {
    u64 s = seed.FetchAdd(1, RmwMemoryOrder::Relaxed);
    auto result = ::Uuid(s);
    seed.Store(s, StoreMemoryOrder::Relaxed);
    return result;
}

static BoundedString<48> UniqueErrorFilename(Atomic<u64>& seed) {
    auto s = seed.FetchAdd(1, RmwMemoryOrder::Relaxed);
    auto const filename = UniqueFilename("", ConcatArrays("."_ca, k_report_file_extension), s);
    seed.Store(s, StoreMemoryOrder::Relaxed);
    return filename;
}

static String UniqueErrorFilepath(String folder, Atomic<u64>& seed, Allocator& allocator) {
    return path::Join(allocator, Array {folder, (String)UniqueErrorFilename(seed)});
}

enum class SubmitFileResult : u8 {
    DeleteFile,
    LeaveFile,
    HideFile,
};

static ErrorCodeOr<void> ConsumeAndSubmitFiles(Sentry& sentry,
                                               String folder,
                                               String wildcard,
                                               Arena& scratch_arena,
                                               Atomic<bool> const& stop_requested,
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
            if (stop_requested.Load(LoadMemoryOrder::Acquire)) break;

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

void AddGlobalTag(GlobalTags& tags, String key, String value) {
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

ErrorCodeOr<void> EnvelopeAddHeader(Sentry& sentry, EnvelopeWriter& writer, bool include_sent_at) {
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

ErrorCodeOr<void> EnvelopeAddSessionUpdate(Sentry& sentry,
                                           EnvelopeWriter& writer,
                                           SessionStatus status,
                                           Optional<u32> extra_num_errors) {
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

ErrorCodeOr<void>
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
                                            FormatInline<32>("0x{x}", frame.address)));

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
            TRY(json::WriteKeyValue(json_writer, "image_addr", FormatInline<32>("0x{x}", image->image_addr)));
            TRY(json::WriteKeyValue(json_writer, "image_size", image->image_size));
            TRY(json::WriteKeyValue(json_writer,
                                    "image_vmaddr",
                                    FormatInline<32>("0x{x}", image->image_vmaddr)));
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
        TRY(json::WriteValue(json_writer, IntToString(fingerprint)));
        TRY(json::WriteArrayEnd(json_writer));
    }

    // breadcrumbs
    LogRingBuffer::Snapshot log_messages;
    if (options.diagnostics && ({
            bool has_messages = true;
            if (options.signal_safe)
                has_messages = TryGetLatestLogMessages(log_messages);
            else
                log_messages = GetLatestLogMessages();
            has_messages;
        })) {
        TRY(json::WriteKeyArrayBegin(json_writer, "breadcrumbs"));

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
                    // Panicking in a signal handler would lose the crash report.
                    if constexpr (!PRODUCTION_BUILD)
                        if (!options.signal_safe) Panic("log message contains a path");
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

ErrorCodeOr<void> EnvelopeAddFeedback(Sentry& sentry, EnvelopeWriter& writer, FeedbackEvent feedback) {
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

// Debug messages are only meant for the machine they're made on: they can contain anything.
static ErrorCodeOr<void> WriteShareableLog(Writer& writer, String log) {
    constexpr String k_debug_level = " debug ";
    bool in_shareable_message = false;
    usize cursor = 0;
    while (auto const line = SplitWithIterator(log, cursor, '\n')) {
        // Messages can have multiple lines. The first starts with a prefix: [<date> <time> <module> <level>
        // ...]. We skip everything before the first prefix since it's the end of a message of unknown level.
        if (line->size > 6 && (*line)[0] == '[' && IsDigit((*line)[1]) && (*line)[5] == '-') {
            auto const prefix = line->SubSpan(0, Find(*line, ']').ValueOr(line->size));
            in_shareable_message = !ContainsSpan(prefix, k_debug_level);
        }
        if (!in_shareable_message) continue;
        TRY(writer.WriteChars(*line));
        TRY(writer.WriteChar('\n'));
    }
    return k_success;
}

ErrorCodeOr<void> EnvelopeAddRecentLogs(EnvelopeWriter& writer, String folder, Arena& scratch_arena) {
    // Hosts can run each plugin in its own process, and the problem might have been in an earlier session, so
    // the log we need isn't necessarily our own. The sizes are kept small enough to upload on a slow
    // connection.
    constexpr usize k_max_files = 5;
    constexpr usize k_max_bytes_per_file = Kb(24);

    auto const entries = TRY(FindEntriesInFolder(scratch_arena,
                                                 folder,
                                                 {
                                                     .options {.wildcard = "*.log"},
                                                     .recursive = false,
                                                     .only_file_type = FileType::File,
                                                 }));

    struct LogFile {
        String name;
        String path;
        s128 last_modified;
    };
    auto log_files = scratch_arena.Alloc<LogFile>(entries.size);
    usize num_log_files = 0;
    for (auto const& entry : entries) {
        auto const path = path::Join(scratch_arena, Array {folder, (String)entry.subpath});
        // Other processes can rename or delete files at any time.
        auto const last_modified = TRY_OR(LastModifiedTimeNsSinceEpoch(path), continue);
        log_files[num_log_files++] = {.name = entry.subpath, .path = path, .last_modified = last_modified};
    }
    log_files.size = num_log_files;
    Sort(log_files, [](LogFile const& a, LogFile const& b) { return a.last_modified > b.last_modified; });

    for (auto const& log_file : log_files.SubSpan(0, Min(log_files.size, k_max_files))) {
        auto file =
            TRY_OR(OpenFile(log_file.path,
                            {
                                .capability = FileMode::Capability::Read,
                                .win32_share = FileMode::Share::ReadWrite | FileMode::Share::DeleteRename,
                                .creation = FileMode::Creation::OpenExisting,
                            }),
                   continue);
        auto const file_size = TRY_OR(file.FileSize(), continue);
        auto const read_size = Min<u64>(file_size, k_max_bytes_per_file);
        auto const log =
            TRY_OR(file.ReadSectionOfFile(file_size - read_size, read_size, scratch_arena), continue);

        AllocatingWriter shareable {scratch_arena};
        TRY(WriteShareableLog(shareable.writer, log));
        if (!shareable.Written().size) continue;

        json::WriteContext json_writer {
            .out = *writer.writer,
            .add_whitespace = false,
        };
        TRY(json::WriteObjectBegin(json_writer));
        TRY(json::WriteKeyValue(json_writer, "type", "attachment"));
        TRY(json::WriteKeyValue(json_writer, "length", shareable.Written().size));
        TRY(json::WriteKeyValue(json_writer, "filename", log_file.name));
        TRY(json::WriteKeyValue(json_writer, "content_type", "text/plain"));
        TRY(json::WriteObjectEnd(json_writer));
        TRY(writer.writer->WriteChar('\n'));
        TRY(writer.writer->WriteBytes(shareable.Written()));
        TRY(writer.writer->WriteChar('\n'));
    }

    return k_success;
}

ErrorCodeOr<UuidArray> SubmitEnvelope(Sentry& sentry,
                                      String envelope_without_header,
                                      EnvelopeWriter const* existing_writer,
                                      Arena& scratch_arena,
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
        auto const envelope_url =
            Format(scratch_arena, "https://{}:443/api/{}/envelope/", sentry.dsn.host, sentry.dsn.project_id);

        auto const headers = Array {
            "Content-Type: application/x-sentry-envelope"_s,
            Format(scratch_arena,
                   "X-Sentry-Auth: Sentry sentry_version=7, sentry_client={}, sentry_key={}",
                   detail::k_user_agent,
                   sentry.dsn.public_key),
            Format(scratch_arena, "Content-Length: {}", envelope.Written().size),
            Format(scratch_arena,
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
                    .message = Format(scratch_arena, "Failed to send to Sentry: {}", o.Error()),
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

ErrorCodeOr<void> WriteCrashToFile(Sentry& sentry,
                                   Optional<StacktraceStack> const& stacktrace,
                                   Optional<ErrorEvent::Thread> thread,
                                   Optional<ErrorEvent::Exception> exception,
                                   String folder,
                                   String message) {
    BoundedString<4000> filepath;
    if (!TryFormatAdvance(filepath,
                          "{}{}{}",
                          folder,
                          path::k_dir_separator,
                          detail::UniqueErrorFilename(sentry.seed)))
        return ErrorCode {FilesystemError::NotSupported};
    auto file = TRY(OpenFile(filepath, FileMode::WriteNoOverwrite()));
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

ErrorCodeOr<void> SubmitCrash(Sentry& sentry,
                              Optional<StacktraceStack> const& stacktrace,
                              Optional<ErrorEvent::Thread> thread,
                              Optional<ErrorEvent::Exception> exception,
                              String message,
                              Arena& scratch_arena,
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
    ArenaStartingFixed<2000> path_arena {PageAllocator::Instance()};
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

ErrorCodeOr<void> WriteErrorToFile(Sentry& sentry, ErrorEvent const& event) {
    auto file = TRY(OpenEnvelopeFileAndAddHeader(sentry));
    Array<u8, Kb(4)> buffer;
    auto file_writer = file.Writer(buffer);
    DEFER { file_writer.DiscardBuffered(); };
    EnvelopeWriter writer {.writer = &file_writer};
    TRY(EnvelopeAddEvent(sentry, writer, event, {.signal_safe = false, .diagnostics = true}));
    return file_writer.Flush();
}

ErrorCodeOr<void> WriteFeedbackToFile(Sentry& sentry, FeedbackEvent const& feedback) {
    auto file = TRY(OpenEnvelopeFileAndAddHeader(sentry));
    Array<u8, Kb(4)> buffer;
    auto file_writer = file.Writer(buffer);
    DEFER { file_writer.DiscardBuffered(); };
    EnvelopeWriter writer {.writer = &file_writer};
    TRY(EnvelopeAddFeedback(sentry, writer, feedback));
    return file_writer.Flush();
}

ErrorCodeOr<void> WriteSessionEndToFile(Sentry& sentry) {
    if constexpr (!k_online_reporting) return k_success;

    ArenaStartingFixed<1000> arena {PageAllocator::Instance()};
    AllocatingWriter session_update {arena};
    EnvelopeWriter session_writer {.writer = &session_update.writer};
    TRY(EnvelopeAddSessionUpdate(sentry, session_writer, SessionStatus::EndedNormally));
    if (!session_update.Written().size) return k_success; // The session had already ended.

    auto file = TRY(OpenEnvelopeFileAndAddHeader(sentry));
    TRY(file.Write(session_update.Written()));
    return k_success;
}

ErrorCodeOr<void> ConsumeAndSubmitDisasterFiles(Sentry& sentry,
                                                String folder,
                                                Arena& scratch_arena,
                                                Atomic<bool> const& stop_requested) {
    constexpr auto k_wildcard = ConcatArrays("*."_ca, k_floe_disaster_file_extension);
    return detail::ConsumeAndSubmitFiles(
        sentry,
        folder,
        k_wildcard,
        scratch_arena,
        stop_requested,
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

ErrorCodeOr<void> ConsumeAndSubmitErrorFiles(Sentry& sentry,
                                             String folder,
                                             Arena& scratch_arena,
                                             Atomic<bool> const& stop_requested) {
    return detail::ConsumeAndSubmitFiles(
        sentry,
        folder,
        ConcatArrays("*."_ca, detail::k_report_file_extension),
        scratch_arena,
        stop_requested,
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

String DeviceIdPath(Arena& arena, bool create) {
    return FloeKnownDirectory(arena, FloeKnownDirectoryType::State, "device_id"_s, {.create = create});
}

// A random string that we save to disk to identify if errors occur for multiple 'users'.
static Optional<UuidArray> DeviceId(Atomic<u64>& seed) {
    ArenaStartingFixed<2000> path_arena {PageAllocator::Instance()};
    auto const path = DeviceIdPath(path_arena, true);

    auto file = TRY_OR(OpenFile(path, FileMode::ReadWrite()), {
        LogError(ModuleName::ErrorReporting, "Failed to create device_id file: {}", error);
        return k_nullopt;
    });

    TRY_OR(file.Lock({.type = FileLockOptions::Type::Exclusive}), {
        LogError(ModuleName::ErrorReporting, "Failed to lock device_id file: {}", error);
        return k_nullopt;
    });
    DEFER { auto _ = file.Unlock(); };

    auto const size = TRY_OR(file.FileSize(), {
        LogError(ModuleName::ErrorReporting, "Failed to get size of device_id file: {}", error);
        return k_nullopt;
    });

    if (size == k_uuid_size) {
        UuidArray uuid {};
        TRY_OR(file.Read(uuid.data, uuid.size), {
            LogError(ModuleName::ErrorReporting, "Failed to read device_id file: {}", error);
            return k_nullopt;
        });

        bool valid = true;
        for (auto c : uuid) {
            if (!IsHexDigit(c)) {
                valid = false;
                break;
            }
        }
        if (valid) return uuid;
    }

    // File is invalid or empty, let's recreate it
    auto const uuid = detail::Uuid(seed);

    TRY_OR(file.Seek(0, File::SeekOrigin::Start),
           { LogError(ModuleName::ErrorReporting, "Failed to seek device_id file: {}", error); });

    TRY_OR(file.Truncate(0),
           { LogError(ModuleName::ErrorReporting, "Failed to truncate device_id file: {}", error); });

    TRY_OR(file.Write(uuid),
           { LogError(ModuleName::ErrorReporting, "Failed to write device_id file: {}", error); });

    auto _ = file.Flush();

    return uuid;
}

static void CheckDsn(DsnInfo dsn) {
    ASSERT(dsn.dsn.size);
    ASSERT(dsn.host.size);
    ASSERT(dsn.project_id.size);
    ASSERT(dsn.public_key.size);
}

// Empty if the blob doesn't fit.
static String CreateJsonBlob(Sentry& sentry,
                             FunctionRef<ErrorCodeOr<void>(json::WriteContext& writer)> write_func) {
    FixedWriter blob {sentry.context_json.data.Items().SubSpan(sentry.context_json.size)};
    json::WriteContext json_writer {
        .out = blob.writer,
        .add_whitespace = false,
    };
    MUST(json::WriteObjectBegin(json_writer));
    MUST(write_func(json_writer));
    MUST(json::WriteObjectEnd(json_writer));
    if (blob.truncated) return {};

    auto const json = blob.WrittenString();
    sentry.context_json.size += json.size;

    // we want to be able to print the context directly into an existing JSON event so we remove the
    // object braces
    return json.SubSpan(1, json.size - 2);
}

static GlobalTags g_tags_storage;
static CallOnceFlag g_tags_flag {};

void SetGlobalTags(FunctionRef<void(GlobalTags& tags)> fill_tags) {
    CallOnce(g_tags_flag, [&fill_tags] { fill_tags(g_tags_storage); });
}

Span<GlobalTag const> GetGlobalTags() {
    return g_tags_flag.Called() ? g_tags_storage.Items() : Span<GlobalTag const> {};
}

// not thread-safe, dsn must be static
static void InitSentry(Sentry& sentry, DsnInfo dsn) {
    CheckDsn(dsn);

    sentry.dsn = dsn;
    sentry.seed.Store(RandomSeed(), StoreMemoryOrder::Relaxed);
    sentry.session_id = detail::Uuid(sentry.seed);
    sentry.device_id = DeviceId(sentry.seed);
    sentry.online_reporting_disabled.Store(IsOnlineReportingDisabled(), StoreMemoryOrder::Relaxed);

    if (sentry.device_id) {
        sentry.user_context_json =
            CreateJsonBlob(sentry, [&sentry](json::WriteContext& json) -> ErrorCodeOr<void> {
                TRY(json::WriteKeyObjectBegin(json, "user"));
                TRY(json::WriteKeyValue(json, "id", *sentry.device_id));
                TRY(json::WriteObjectEnd(json));
                return k_success;
            });
    }

    sentry.device_context_json = CreateJsonBlob(sentry, [](json::WriteContext& json) -> ErrorCodeOr<void> {
        auto const& system = CachedSystemStats();
        TRY(json::WriteKeyObjectBegin(json, "device"));
        TRY(json::WriteKeyValue(json, "name", "desktop"));
        TRY(json::WriteKeyValue(json, "arch", system.Arch()));
        TRY(json::WriteKeyValue(json, "cpu_description", system.cpu_name));
        TRY(json::WriteKeyValue(json, "processor_count", system.num_logical_cpus));
        TRY(json::WriteKeyValue(json, "processor_frequency", system.frequency_mhz));
        TRY(json::WriteKeyValue(json, "memory_size", system.total_ram_bytes));
        TRY(json::WriteObjectEnd(json));
        return k_success;
    });

    sentry.os_context_json = CreateJsonBlob(sentry, [](json::WriteContext& json_writer) -> ErrorCodeOr<void> {
        auto const os = GetOsInfo();
        TRY(json::WriteKeyObjectBegin(json_writer, "os"));
        TRY(json::WriteKeyValue(json_writer, "name", os.name));
        if (os.version.size) TRY(json::WriteKeyValue(json_writer, "version", os.version));
        if (os.build.size) TRY(json::WriteKeyValue(json_writer, "build", os.build));
        if (os.kernel_version.size)
            TRY(json::WriteKeyValue(json_writer, "kernel_version", os.kernel_version));
        if (os.pretty_name.size) TRY(json::WriteKeyValue(json_writer, "pretty_name", os.pretty_name));
        if (os.distribution_name.size)
            TRY(json::WriteKeyValue(json_writer, "distribution_name", os.distribution_name));
        if (os.distribution_version.size)
            TRY(json::WriteKeyValue(json_writer, "distribution_version", os.distribution_version));
        if (os.distribution_pretty_name.size)
            TRY(json::WriteKeyValue(json_writer, "distribution_pretty_name", os.distribution_pretty_name));
        TRY(json::WriteObjectEnd(json_writer));
        return k_success;
    });
}

alignas(Sentry) static u8 g_sentry_storage[sizeof(Sentry)];
static Atomic<Sentry*> g_instance {nullptr};

Sentry* GlobalSentry() { return g_instance.Load(LoadMemoryOrder::Acquire); }

Sentry& InitGlobalSentry(DsnInfo dsn) {
    auto existing = g_instance.Load(LoadMemoryOrder::Acquire);
    if (existing) return *existing;

    auto sentry = PLACEMENT_NEW(g_sentry_storage) Sentry {};
    InitSentry(*sentry, dsn);

    g_instance.Store(sentry, StoreMemoryOrder::Release);
    return *sentry;
}

// signal-safe
void InitBarebonesSentry(Sentry& sentry) {
    sentry.seed.Store((u64)MicrosecondsSinceEpoch() + __builtin_readcyclecounter(),
                      StoreMemoryOrder::Relaxed);
    sentry.session_id = detail::Uuid(sentry.seed);

    sentry.device_context_json = CreateJsonBlob(sentry, [](json::WriteContext& json) -> ErrorCodeOr<void> {
        TRY(json::WriteKeyObjectBegin(json, "device"));
        TRY(json::WriteKeyValue(json, "name", "desktop"));
        TRY(json::WriteKeyValue(json, "arch", ({
                                    String s;
                                    switch (k_arch) {
                                        case Arch::X86_64: s = "x86_64"; break;
                                        case Arch::Aarch64: s = "aarch64"; break;
                                    }
                                    s;
                                })));
        TRY(json::WriteObjectEnd(json));

        return k_success;
    });

    sentry.os_context_json = CreateJsonBlob(sentry, [](json::WriteContext& json) -> ErrorCodeOr<void> {
        TRY(json::WriteKeyObjectBegin(json, "os"));
        TRY(json::WriteKeyValue(json, "name", ({
                                    String s;
                                    if (IS_WINDOWS) s = "Windows";
                                    if (IS_LINUX) s = "Linux";
                                    if (IS_MACOS) s = "macOS";
                                    s;
                                })));
        TRY(json::WriteObjectEnd(json));

        return k_success;
    });
}

TEST_CASE(TestSentry) {
    SUBCASE("Parse DSN") {
        auto o = ParseDsn("https://publickey@host.com/123");
        REQUIRE(o.HasValue());
        CHECK_EQ(o->dsn, "https://publickey@host.com/123"_s);
        CHECK_EQ(o->host, "host.com"_s);
        CHECK_EQ(o->project_id, "123"_s);
        CHECK_EQ(o->public_key, "publickey"_s);

        CHECK(!ParseDsn("https://host.com/123"));
        CHECK(!ParseDsn("https://publickey@host.com"));
        CHECK(!ParseDsn("  "));
        CHECK(!ParseDsn(""));
    }

    SUBCASE("Basics") {
        auto& sentry = InitGlobalSentry(ParseDsnOrThrow(k_dsn));
        CHECK(sentry.device_id);

        // build an envelope
        AllocatingWriter envelope {tester.scratch_arena};
        EnvelopeWriter writer = {.writer = &envelope.writer};
        MUST(EnvelopeAddHeader(sentry, writer, true));
        MUST(EnvelopeAddSessionUpdate(sentry, writer, SessionStatus::Ok));
        MUST(EnvelopeAddEvent(sentry,
                              writer,
                              {
                                  .level = ErrorEvent::Level::Info,
                                  .message = "Test event message"_s,
                                  .stacktrace = CurrentStacktrace(),
                                  .tags = ArrayT<Tag>({
                                      {"tag1", "value1"},
                                      {"tag2", "value2"},
                                  }),
                              },
                              {
                                  .signal_safe = true,
                                  .diagnostics = true,
                              }));
        MUST(EnvelopeAddSessionUpdate(sentry, writer, SessionStatus::EndedNormally));

        CHECK(envelope.Written().size > 0);
    }

    SUBCASE("Log messages are included in signal-safe events") {
        auto& sentry = *PLACEMENT_NEW(tester.scratch_arena.NewUninitialised<Sentry>()) Sentry {};
        InitBarebonesSentry(sentry);

        LogInfo(ModuleName::ErrorReporting, "message before the crash");

        AllocatingWriter envelope {tester.scratch_arena};
        EnvelopeWriter writer = {.writer = &envelope.writer};
        MUST(EnvelopeAddEvent(sentry,
                              writer,
                              {.level = ErrorEvent::Level::Fatal, .message = "crash"_s},
                              {.signal_safe = true, .diagnostics = true}));
        CHECK(ContainsSpan(envelope.WrittenString(), "message before the crash"_s));
    }

    SUBCASE("Recent logs are attached") {
        auto const folder = tests::TempFolderUnique(tester);
        auto const write_log = [&](String name, String contents, s128 last_modified) -> ErrorCodeOr<void> {
            auto const path = path::Join(tester.scratch_arena, Array {folder, name});
            TRY(WriteFile(path, contents));
            return SetLastModifiedTimeNsSinceEpoch(path, last_modified);
        };
        constexpr s128 k_second = 1'000'000'000;

        TRY(write_log("2027-01-01_10-00-00_a.log",
                      "end of an unknown message\n"
                      "[2027-01-01 10:00:00.000 gui info main #1] first\n"
                      "[2027-01-01 10:00:01.000 gui debug main #1] hidden\n"
                      "hidden too\n"
                      "[2027-01-01 10:00:02.000 gui warning main #1] second\n"
                      "more of second\n",
                      10 * k_second));
        TRY(write_log("only_debug.log", "[2027-01-01 10:00:01.000 gui debug main] hidden\n", 9 * k_second));
        TRY(write_log("notes.txt", "[2027-01-01 10:00:01.000 gui info main] hidden\n", 9 * k_second));
        for (auto const index : Range(5))
            TRY(write_log(FormatInline<32>("old{}.log", index),
                          "[2027-01-01 10:00:01.000 gui info main] old\n",
                          (8 - index) * k_second));

        AllocatingWriter envelope {tester.scratch_arena};
        EnvelopeWriter writer = {.writer = &envelope.writer};
        TRY(EnvelopeAddRecentLogs(writer, folder, tester.scratch_arena));
        auto const written = envelope.WrittenString();

        constexpr String k_expected_log = "[2027-01-01 10:00:00.000 gui info main #1] first\n"
                                          "[2027-01-01 10:00:02.000 gui warning main #1] second\n"
                                          "more of second\n";
        CHECK(StartsWithSpan(
            written,
            Format(
                tester.scratch_arena,
                "{{\"type\":\"attachment\",\"length\":{},\"filename\":\"2027-01-01_10-00-00_a.log\",\"content_type\":\"text/plain\"}}\n{}\n",
                k_expected_log.size,
                k_expected_log)));
        CHECK(!ContainsSpan(written, "hidden"_s));
        CHECK(ContainsSpan(written, "old0.log"_s));
        CHECK(ContainsSpan(written, "old2.log"_s));
        CHECK(!ContainsSpan(written, "old3.log"_s));
    }

    SUBCASE("Background thread stays off the network if it's ended straight away") {
        BackgroundQueue queue {};
        RequestThreadEnd(queue);
        CHECK(detail::EndRequestedDuringStartupDelay(queue));
    }

    SUBCASE("Global tags") {
        GlobalTags tags {};

        AddGlobalTag(tags, "name"_s, "value"_s);
        REQUIRE_EQ(tags.size, 1u);
        CHECK_EQ(tags.Items()[0].Key(), "name"_s);
        CHECK_EQ(tags.Items()[0].Value(), "value"_s);

        SUBCASE("unusable values are skipped") {
            AddGlobalTag(tags, "empty"_s, ""_s);
            AddGlobalTag(tags, "invalid_utf8"_s, "abc\xff"_s);
            CHECK_EQ(tags.size, 1u);
        }

        SUBCASE("a value that exactly fits is kept whole") {
            Array<char, 200> value;
            FillMemory(value.Items().ToByteSpan(), 'a');
            AddGlobalTag(tags, "fits"_s, value);
            REQUIRE_EQ(tags.size, 2u);
            CHECK_EQ(tags.Items()[1].Value(), String {value});
        }

        SUBCASE("long values are truncated on a character boundary") {
            // 199 ASCII bytes then a 2-byte character that straddles the limit
            Array<char, 210> value;
            FillMemory(value.Items().ToByteSpan(), 'a');
            value[199] = '\xc3';
            value[200] = '\xa9';
            AddGlobalTag(tags, "long"_s, value);
            REQUIRE_EQ(tags.size, 2u);
            CHECK_EQ(tags.Items()[1].Key(), "long"_s);
            CHECK_EQ(tags.Items()[1].Value(), String {value}.SubSpan(0, 199));
        }

        SUBCASE("written into events with diagnostics") {
            auto& sentry = *PLACEMENT_NEW(tester.scratch_arena.NewUninitialised<Sentry>()) Sentry {};
            InitBarebonesSentry(sentry);

            auto const reset_global_tags = [] {
                g_tags_flag.Reset();
                g_tags_storage = {};
            };
            reset_global_tags();
            DEFER { reset_global_tags(); };
            CHECK_EQ(GetGlobalTags().size, 0u);
            SetGlobalTags([](GlobalTags& global_tags) { AddGlobalTag(global_tags, "name"_s, "value"_s); });

            // only the first call has an effect
            SetGlobalTags([](GlobalTags& global_tags) { AddGlobalTag(global_tags, "other"_s, "other"_s); });
            REQUIRE_EQ(GetGlobalTags().size, 1u);
            CHECK_EQ(GetGlobalTags()[0].Key(), "name"_s);

            AllocatingWriter envelope {tester.scratch_arena};
            EnvelopeWriter writer = {.writer = &envelope.writer};
            MUST(EnvelopeAddEvent(sentry,
                                  writer,
                                  {.level = ErrorEvent::Level::Info, .message = "message"_s},
                                  {.signal_safe = true, .diagnostics = true}));
            CHECK(ContainsSpan(envelope.WrittenString(), "\"name\":\"value\""_s));
            CHECK(ContainsSpan(envelope.WrittenString(), "\"contexts\":{\"device\":{"_s));
            CHECK(ContainsSpan(envelope.WrittenString(), "},\"os\":{"_s));
        }
    }

    return k_success;
}

} // namespace sentry

TEST_REGISTRATION(RegisterSentryTests) { REGISTER_TEST(sentry::TestSentry); }
