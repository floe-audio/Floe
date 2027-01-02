// Copyright 2027 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "drop_handlers.hpp"

#if !IS_WINDOWS
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "base/diagnostics/logger.hpp"
#include "base/json/json_reader.hpp"
#include "base/json/json_writer.hpp"
#include "base/os/filesystem.hpp"
#include "base/testing/test_framework.hpp"

#include "clap_interface/plugin.hpp"
#include "engine/engine.hpp"

namespace drops {

struct State::DropJob {
    Id drop_id;
    u8 layer_index;
    Handler handler;
    Span<String> paths;
};

Id MakeRandomId() {
    Id id;
    FormatAdvanceTruncating(id, "{016x}", RandomSeed());
    return id;
}

// =======================================================================================================
// Formats

static bool IsPlainText(String text, usize max_size, bool allow_newlines) {
    if (!text.size || text.size > max_size || !IsValidUtf8(text)) return false;
    for (auto const c : text) {
        if (c == '\n' && allow_newlines) continue;
        if ((u8)c < 32 || c == 127) return false;
    }
    return true;
}

static bool IsValidHandlerId(String id) {
    if (!id.size || id.size > decltype(Handler::id)::Capacity() || id[0] == '.') return false;
    for (auto const c : id)
        if (!IsAlphanum(c) && c != '.' && c != '-' && c != '_') return false;
    return true;
}

static bool IsValidExtension(String extension) {
    if (!extension.size || extension.size > 16) return false;
    for (auto const c : extension)
        if (!IsAlphanum(c)) return false;
    return true;
}

bool Handler::Accepts(String extension) const {
    for (auto const& accepted : extensions)
        if (IsEqualToCaseInsensitiveAscii(accepted, extension)) return true;
    return false;
}

String DroppedFileExtension(String path) {
    auto const filename = path::Filename(path);
    auto const dot_position = FindLast(filename, '.');
    if (!dot_position || *dot_position == 0) return {};
    auto const extension = filename.SubSpan(*dot_position + 1);
    return IsValidExtension(extension) ? extension : String {};
}

Handler const* HandlerForFiles(Span<Handler const> handlers, Span<String const> paths) {
    if (!paths.size) return nullptr;
    for (auto const& handler : handlers) {
        bool accepts_all = true;
        for (auto const path : paths) {
            auto const extension = DroppedFileExtension(path);
            if (!extension.size || !handler.Accepts(extension)) {
                accepts_all = false;
                break;
            }
        }
        if (accepts_all) return &handler;
    }
    return nullptr;
}

bool IsSafeRelativePath(String path) {
    if (!path.size || path.size > decltype(Message::library_file)::Capacity()) return false;
    if (!IsValidUtf8(path)) return false;
    for (auto const c : path)
        if ((u8)c < 32 || c == 127 || c == '\\' || c == ':') return false;
    for (auto const part : SplitIterator {path, '/'})
        if (!part.size || part == "."_s || part == ".."_s) return false;
    return path[0] != '/' && path[path.size - 1] != '/';
}

// Values of the wrong type are noted rather than skipped: a file that we only half understand isn't used.
struct JsonFields {
    json::ReadContext& ctx;
    bool wrong_type = false;

    VoidOrError<json::ReadError> String(Optional<::String>& out) {
        out = TRY(json::ReadStringOrSkip(ctx));
        if (!out) wrong_type = true;
        return k_success;
    }
    VoidOrError<json::ReadError> Int(Optional<s64>& out) {
        out = TRY(json::ReadIntOrSkip(ctx));
        if (!out) wrong_type = true;
        return k_success;
    }
    VoidOrError<json::ReadError> Bool(Optional<bool>& out) {
        out = TRY(json::ReadBoolOrSkip(ctx));
        if (!out) wrong_type = true;
        return k_success;
    }
};

struct RawHandlerRegistration {
    Optional<s64> format_version;
    Optional<String> id;
    Optional<String> name;
    Optional<String> executable;
    Optional<s64> max_files;
    BoundedArray<String, decltype(Handler::extensions)::Capacity()> extensions;
    bool wrong_type;
};

static VoidOrError<json::ReadError>
ReadHandlerRegistration(String json, Arena& scratch_arena, RawHandlerRegistration& raw) {
    json::ReadContext ctx {.text = json, .scratch = scratch_arena};
    JsonFields fields {ctx};

    TRY(json::BeginObject(ctx));
    while (auto const key = TRY(json::NextKey(ctx))) {
        if (*key == "format_version"_s) {
            TRY(fields.Int(raw.format_version));
        } else if (*key == "id"_s) {
            TRY(fields.String(raw.id));
        } else if (*key == "name"_s) {
            TRY(fields.String(raw.name));
        } else if (*key == "executable"_s) {
            TRY(fields.String(raw.executable));
        } else if (*key == "max_files"_s) {
            TRY(fields.Int(raw.max_files));
        } else if (*key == "extensions"_s) {
            if (!TRY(json::BeginArrayOrSkip(ctx))) {
                fields.wrong_type = true;
                continue;
            }
            while (TRY(json::NextElement(ctx))) {
                Optional<String> extension;
                TRY(fields.String(extension));
                if (!extension) continue;
                if (raw.extensions.size == raw.extensions.Capacity())
                    return json::ReadError {"Too many extensions"_s, ctx.pos};
                Append(raw.extensions, *extension);
            }
        } else {
            TRY(json::SkipValue(ctx));
        }
    }
    TRY(json::ExpectEnd(ctx));
    raw.wrong_type = fields.wrong_type;
    return k_success;
}

Optional<Handler> ParseHandlerRegistration(String json, String expected_id, Arena& scratch_arena) {
    RawHandlerRegistration raw {};
    if (ReadHandlerRegistration(json, scratch_arena, raw).HasError()) return k_nullopt;
    if (raw.wrong_type) return k_nullopt;
    if (!raw.format_version || *raw.format_version != k_format_version) return k_nullopt;

    Handler handler {};

    if (!raw.id || !IsValidHandlerId(*raw.id) || *raw.id != expected_id) return k_nullopt;
    AssignTruncating(handler.id, *raw.id);

    if (!raw.name || !IsPlainText(*raw.name, handler.name.Capacity(), false)) return k_nullopt;
    AssignTruncating(handler.name, *raw.name);

    if (!raw.executable || !IsPlainText(*raw.executable, handler.executable.Capacity(), false) ||
        !path::IsAbsolute(*raw.executable))
        return k_nullopt;
    AssignTruncating(handler.executable, *raw.executable);

    if (!raw.extensions.size) return k_nullopt;
    for (auto const extension : raw.extensions) {
        if (!IsValidExtension(extension)) return k_nullopt;
        decltype(handler.extensions)::ValueType stored {extension};
        for (auto& c : stored)
            c = ToLowercaseAscii(c);
        Append(handler.extensions, stored);
    }

    if (raw.max_files) {
        if (*raw.max_files < 1) return k_nullopt;
        handler.max_files = (u32)Min<s64>(*raw.max_files, k_max_files_per_drop);
    }

    return handler;
}

ErrorCodeOr<void> WriteDropJson(Writer& writer, DropDescription const& drop) {
    ASSERT(drop.layer_index < k_num_layers);
    json::WriteContext ctx {.out = writer};
    TRY(json::WriteObjectBegin(ctx));
    TRY(json::WriteKeyValue(ctx, "format_version", k_format_version));
    TRY(json::WriteKeyValue(ctx, "handler", drop.handler_id));
    TRY(json::WriteKeyArrayBegin(ctx, "files"));
    for (auto const& file : drop.files) {
        TRY(json::WriteObjectBegin(ctx));
        TRY(json::WriteKeyValue(ctx, "file", file.file));
        TRY(json::WriteKeyValue(ctx, "original_name", file.original_name));
        TRY(json::WriteObjectEnd(ctx));
    }
    TRY(json::WriteArrayEnd(ctx));
    TRY(json::WriteKeyValue(ctx, "floe_id", drop.floe_id));
    TRY(json::WriteKeyValue(ctx, "layer", drop.layer_index + 1));
    TRY(json::WriteObjectEnd(ctx));
    return k_success;
}

struct RawMessage {
    Optional<s64> format_version;
    Optional<String> type;
    Optional<String> library_file;
    Optional<String> library_id;
    Optional<String> instrument_id;
    Optional<String> text;
    Optional<String> drop_id;
    Optional<s64> layer;
    Optional<bool> offer_open;
    bool wrong_type;
};

static VoidOrError<json::ReadError> ReadMessage(String json, Arena& scratch_arena, RawMessage& raw) {
    json::ReadContext ctx {.text = json, .scratch = scratch_arena};
    JsonFields fields {ctx};

    TRY(json::BeginObject(ctx));
    while (auto const key = TRY(json::NextKey(ctx)))
        if (*key == "format_version"_s)
            TRY(fields.Int(raw.format_version));
        else if (*key == "type"_s)
            TRY(fields.String(raw.type));
        else if (*key == "library_file"_s)
            TRY(fields.String(raw.library_file));
        else if (*key == "library_id"_s)
            TRY(fields.String(raw.library_id));
        else if (*key == "instrument_id"_s)
            TRY(fields.String(raw.instrument_id));
        else if (*key == "text"_s)
            TRY(fields.String(raw.text));
        else if (*key == "drop_id"_s)
            TRY(fields.String(raw.drop_id));
        else if (*key == "layer"_s)
            TRY(fields.Int(raw.layer));
        else if (*key == "offer_open"_s)
            TRY(fields.Bool(raw.offer_open));
        else
            TRY(json::SkipValue(ctx));
    TRY(json::ExpectEnd(ctx));
    raw.wrong_type = fields.wrong_type;
    return k_success;
}

Optional<Message> ParseMessage(String json, Arena& scratch_arena) {
    RawMessage raw {};
    if (ReadMessage(json, scratch_arena, raw).HasError()) return k_nullopt;
    if (raw.wrong_type) return k_nullopt;
    if (!raw.format_version || *raw.format_version != k_format_version) return k_nullopt;
    if (!raw.type) return k_nullopt;

    Message message {};

    if (raw.layer) {
        if (*raw.layer < 1 || *raw.layer > k_num_layers) return k_nullopt;
        message.layer_index = (u8)(*raw.layer - 1);
    }

    if (raw.drop_id) {
        if (!IsValidHandlerId(*raw.drop_id) || raw.drop_id->size > message.drop_id.Capacity())
            return k_nullopt;
        AssignTruncating(message.drop_id, *raw.drop_id);
    }

    if (*raw.type == "load_instrument"_s) {
        message.type = MessageType::LoadInstrument;
        if (!message.layer_index) return k_nullopt;

        if (!raw.library_file || !IsSafeRelativePath(*raw.library_file)) return k_nullopt;
        AssignTruncating(message.library_file, *raw.library_file);

        if (!raw.library_id || !IsPlainText(*raw.library_id, message.library_id.Capacity(), false))
            return k_nullopt;
        AssignTruncating(message.library_id, *raw.library_id);

        if (!raw.instrument_id || !IsPlainText(*raw.instrument_id, message.instrument_id.Capacity(), false))
            return k_nullopt;
        AssignTruncating(message.instrument_id, *raw.instrument_id);
    } else if (*raw.type == "show_message"_s) {
        message.type = MessageType::ShowMessage;
        if (!raw.text || !IsPlainText(*raw.text, k_max_message_text_size, true)) return k_nullopt;
        AssignTruncating(message.text, *raw.text);
        message.offer_open = raw.offer_open.ValueOr(false);
    } else {
        return k_nullopt;
    }

    return message;
}

// =======================================================================================================
// Main thread

HandlerList Handlers(State& state) {
    state.mutex.Lock();
    DEFER { state.mutex.Unlock(); };
    return state.handlers;
}

static void ShowMessage(Engine& engine, UserMessage const& message) {
    ASSERT(g_is_logical_main_thread);
    engine.drops.message_for_gui = message;
    RequestGuiUpdate(engine.instance_index);
}

struct FoundPendingDrop {
    PendingDrop drop;
    u8 layer_index;
};

// A drop that's been replaced, or that we gave up on, isn't found.
static Optional<FoundPendingDrop> TakePendingDrop(Engine& engine, Id const& drop_id) {
    ASSERT(g_is_logical_main_thread);
    for (auto const layer_index : Range<u8>(k_num_layers)) {
        auto& pending = engine.drops.pending_drops[layer_index];
        if (!pending || pending->drop_id != drop_id) continue;
        FoundPendingDrop const result {*pending, layer_index};
        pending = k_nullopt;
        RequestGuiUpdate(engine.instance_index);
        return result;
    }
    return k_nullopt;
}

static void FailDrop(Engine& engine, Id const& drop_id, String problem) {
    auto const found = TakePendingDrop(engine, drop_id);
    if (!found) return;
    UserMessage message {};
    message.title = found->drop.handler.name;
    AssignTruncating(message.text, problem);
    ShowMessage(engine, message);
}

static void HandlerDidNotRespond(Engine& engine, Id const& drop_id) {
    auto const found = TakePendingDrop(engine, drop_id);
    if (!found) return;
    UserMessage message {};
    message.title = "No response";
    FormatAdvanceTruncating(message.text,
                            "{} didn't respond. Try dropping the file again.",
                            found->drop.handler.name);
    ShowMessage(engine, message);
}

static void ActOnMessage(Engine& engine, Message const& message) {
    ASSERT(g_is_logical_main_thread);

    Optional<FoundPendingDrop> drop {};
    if (message.drop_id.size) {
        drop = TakePendingDrop(engine, message.drop_id);
        if (!drop) return;
    }

    switch (message.type) {
        case MessageType::LoadInstrument: {
            auto const layer_index = *message.layer_index;
            if (drop) {
                if (drop->layer_index != layer_index) return;
                // The user has chosen something else for the layer while we waited: leave it alone.
                if (engine.Layer(layer_index).instrument_id != drop->drop.instrument_when_dropped) return;
            }
            LoadInstrument(engine,
                           layer_index,
                           sample_lib::InstrumentId {
                               .library = sample_lib::HashLibraryIdString(message.library_id),
                               .inst_id = message.instrument_id,
                           });
            RequestGuiUpdate(engine.instance_index);
            break;
        }
        case MessageType::ShowMessage: {
            UserMessage user_message {};
            AssignTruncating(user_message.title, drop ? (String)drop->drop.handler.name : "Message"_s);
            user_message.text = message.text;
            if (drop && message.offer_open) user_message.handler_to_open = drop->drop.handler;
            ShowMessage(engine, user_message);
            break;
        }
    }
}

static String DisplayNameForDrop(Span<String const> paths, Arena& arena) {
    if (paths.size != 1) return Format(arena, "{} files", paths.size);
    auto name = path::Filename(paths[0]);
    if (!IsValidUtf8(name)) return "file"_s;
    constexpr usize k_max_size = 60;
    if (name.size <= k_max_size) return name;
    return Format(arena, "{}…", name.SubSpan(0, FindUtf8TruncationPoint(name, k_max_size)));
}

void StartDrop(Engine& engine, Handler const& handler, Span<String const> paths, u8 layer_index) {
    ASSERT(g_is_logical_main_thread);
    ASSERT(layer_index < k_num_layers);
    ASSERT(paths.size && paths.size <= handler.max_files);
    auto& state = engine.drops;

    auto const drop_id = MakeRandomId();

    bool queued = false;
    {
        state.mutex.Lock();
        DEFER { state.mutex.Unlock(); };
        if (state.queued_jobs.size != state.queued_jobs.Capacity()) {
            auto const job = state.job_arena.New<State::DropJob>();
            job->drop_id = drop_id;
            job->layer_index = layer_index;
            job->handler = handler;
            job->paths = state.job_arena.Alloc<String>(paths.size);
            for (auto const path_index : Range(paths.size))
                job->paths[path_index] = state.job_arena.Clone(paths[path_index]);
            Append(state.queued_jobs, job);
            queued = true;
        }
    }
    if (!queued) {
        ShowMessage(engine, {.title = "Too many files at once", .text = "Try again in a moment."});
        return;
    }

    ArenaStartingFixed<200> scratch_arena {Malloc::Instance()};
    auto& pending = state.pending_drops[layer_index];
    pending = PendingDrop {
        .drop_id = drop_id,
        .handler = handler,
        .instrument_when_dropped = engine.Layer(layer_index).instrument_id,
    };
    AssignTruncating(pending->display_name, DisplayNameForDrop(paths, scratch_arena));

    auto& systems = engine.shared_engine_systems;
    systems.poll_quickly.Store(true, StoreMemoryOrder::Release);
    WakeWaitingThreads(systems.polling_running, NumWaitingThreads::All);
    RequestGuiUpdate(engine.instance_index);
}

void OpenHandler(Handler const& handler) {
    auto const outcome = StartDetachedProcess(handler.executable, {});
    if (outcome.HasError())
        LogWarning(ModuleName::DropHandlers, "couldn't open handler: {}", outcome.Error());
}

void Deinit(Engine& engine) {
    auto& state = engine.drops;
    if (!state.initialised) return;
    ArenaStartingFixed<1000> scratch_arena {Malloc::Instance()};
    for (auto const& waiting : state.waiting_drops)
        auto _ = Delete(path::Join(scratch_arena, Array {state.drops_folder, (String)waiting.drop_id}),
                        {.type = DeleteOptions::Type::DirectoryRecursively, .fail_if_not_exists = false});
    auto _ = Delete(state.own_messages_folder,
                    {.type = DeleteOptions::Type::DirectoryRecursively, .fail_if_not_exists = false});
}

// =======================================================================================================
// Polling thread

static void WakeHandler(String executable) {
    auto const outcome = StartDetachedProcess(executable, Array {"--background"_s});
    if (outcome.HasError()) LogDebug(ModuleName::DropHandlers, "couldn't wake handler: {}", outcome.Error());
}

static Optional<String> RegistrationFolder(Arena& arena) {
    if constexpr (!IS_LINUX) return k_nullopt;

    if (auto const floe_home = FloeHomeOverride())
        return (String)path::Join(arena, Array {*floe_home, "Drop Handlers"_s});

    constexpr auto k_subfolders = Array {"Floe"_s, "Drop Handlers"_s};
    if (auto const config_home = GetEnvironmentVariable("XDG_CONFIG_HOME", arena);
        config_home && path::IsAbsolute(*config_home))
        return (String)path::Join(arena, Array {(String)*config_home, k_subfolders[0], k_subfolders[1]});
    if (auto const home = GetEnvironmentVariable("HOME", arena); home && path::IsAbsolute(*home))
        return (String)path::Join(arena,
                                  Array {(String)*home, ".config"_s, k_subfolders[0], k_subfolders[1]});
    return k_nullopt;
}

static ErrorCodeOr<void> CreateOwnMessagesFolder(State const& state) {
    TRY(CreateDirectory(state.own_messages_folder,
                        {.create_intermediate_directories = true, .fail_if_exists = false}));
    TRY(MakePrivateToCurrentUser(state.own_messages_folder));
    return k_success;
}

// An instance that crashed leaves its folder behind.
static ErrorCodeOr<void> DeleteStaleMessageFolders(State const& state, Arena& scratch_arena) {
    auto it = TRY(dir_iterator::Create(scratch_arena, state.messages_folder, {}));
    DEFER { dir_iterator::Destroy(it); };
    auto const now = NanosecondsSinceEpoch();
    while (auto const entry = TRY(dir_iterator::Next(it, scratch_arena))) {
        if (entry->type != FileType::Directory) continue;
        auto const folder = dir_iterator::FullPath(it, *entry, scratch_arena);
        if (folder == state.own_messages_folder) continue;
        if (!IsOwnedByCurrentUserAndNotLink(folder).ValueOr(false)) continue;
        auto const modified = TRY_OR(LastModifiedTimeNsSinceEpoch(folder), continue);
        if (now - modified < k_stale_message_folder_ns) continue;
        auto _ = Delete(folder, {.type = DeleteOptions::Type::DirectoryRecursively});
    }
    return k_success;
}

static void Init(Engine& engine, Arena& scratch_arena) {
    auto& state = engine.drops;
    auto& arena = state.path_arena;
    state.initialised = true;

    state.libraries_folder =
        engine.shared_engine_systems.paths.always_scanned_folder[ToInt(ScanFolderType::Libraries)];
    auto const shared_folder = path::Directory(state.libraries_folder);
    if (!shared_folder) return;

    state.floe_id = MakeRandomId();
    state.drops_folder = path::Join(arena, Array {*shared_folder, "Drops"_s});
    state.messages_folder = path::Join(arena, Array {*shared_folder, "Messages"_s});
    state.own_messages_folder = path::Join(arena, Array {state.messages_folder, (String)state.floe_id});
    state.registration_folder = RegistrationFolder(arena);

    if (auto const outcome = CreateOwnMessagesFolder(state); outcome.HasError())
        LogWarning(ModuleName::DropHandlers, "couldn't make the messages folder: {}", outcome.Error());
    state.last_folder_touch = TimePoint::Now();

    auto _ = DeleteStaleMessageFolders(state, scratch_arena);
}

static ErrorCodeOr<HandlerList> ReadHandlers(String registration_folder, Arena& scratch_arena) {
    HandlerList handlers {};

    auto it = TRY(dir_iterator::Create(scratch_arena,
                                       registration_folder,
                                       {.wildcard = "*.json"_s, .get_file_size = true}));
    DEFER { dir_iterator::Destroy(it); };

    constexpr usize k_max_files_to_consider = 64;
    for (auto _ : Range(k_max_files_to_consider)) {
        auto const entry = TRY(dir_iterator::Next(it, scratch_arena));
        if (!entry) break;
        if (entry->type != FileType::File || entry->file_size > k_max_json_file_size) continue;

        auto const path = dir_iterator::FullPath(it, *entry, scratch_arena);
        auto const json = TRY_OR(ReadEntireFile(path, scratch_arena), continue);
        // An ID has dots in it, so the ID isn't what comes before the first dot of the name.
        constexpr auto k_suffix = ".json"_s;
        String const filename = entry->subpath;
        if (!EndsWithSpan(filename, k_suffix)) continue;
        auto const handler =
            ParseHandlerRegistration(json, filename.SubSpan(0, filename.size - k_suffix.size), scratch_arena);
        if (!handler) {
            LogDebug(ModuleName::DropHandlers, "ignoring a handler registration that isn't valid");
            continue;
        }

        // Keep the list sorted by ID. If there are too many, the last ones by ID are left out.
        usize insert_index = 0;
        while (insert_index < handlers.size && (String)handlers[insert_index].id < (String)handler->id)
            ++insert_index;
        if (handlers.size == handlers.Capacity()) {
            if (insert_index == handlers.size) continue;
            Pop(handlers);
        }
        Insert(handlers, insert_index, *handler);
    }

    return handlers;
}

static void ReadHandlersIfNeeded(State& state, Arena& scratch_arena) {
    if (!state.registration_folder) return;
    if (state.last_handlers_read &&
        state.last_handlers_read.SecondsFromNow() < k_handlers_reread_interval_seconds)
        return;
    state.last_handlers_read = TimePoint::Now();

    // No folder means that no handlers are installed.
    auto const handlers = ReadHandlers(*state.registration_folder, scratch_arena).ValueOr({});

    state.mutex.Lock();
    DEFER { state.mutex.Unlock(); };
    state.handlers = handlers;
}

static void RemoveWaitingDrop(State& state, Id const& drop_id) {
    for (auto const index : Range(state.waiting_drops.size)) {
        if (state.waiting_drops[index].drop_id == drop_id) {
            Remove(state.waiting_drops, index);
            return;
        }
    }
}

static bool IsWaitingFor(State const& state, Id const& drop_id) {
    for (auto const& waiting : state.waiting_drops)
        if (waiting.drop_id == drop_id) return true;
    return false;
}

static ErrorCodeOr<void>
CopyFilesForHandler(State const& state, State::DropJob const& job, String folder, Arena& scratch_arena) {
    TRY(CreateDirectory(folder, {.create_intermediate_directories = true, .fail_if_exists = true}));
    TRY(MakePrivateToCurrentUser(folder));

    auto const files = scratch_arena.Alloc<DropFile>(job.paths.size);
    for (auto const file_index : Range(job.paths.size)) {
        auto const path = job.paths[file_index];
        auto const extension = DroppedFileExtension(path);
        if (!extension.size) return ErrorCode {FilesystemError::NotSupported};

        auto& file = files[file_index];
        file.file = Format(scratch_arena, "{}.{}", file_index + 1, extension);
        file.original_name = path::Filename(path);
        if (!IsValidUtf8(file.original_name))
            file.original_name = Format(scratch_arena, "Untitled.{}", extension);

        TRY(CopyFile(path,
                     path::Join(scratch_arena, Array {folder, file.file}),
                     ExistingDestinationHandling::Fail));
    }

    AllocatingWriter json {scratch_arena};
    TRY(WriteDropJson(json.writer,
                      {
                          .handler_id = job.handler.id,
                          .files = files,
                          .floe_id = state.floe_id,
                          .layer_index = job.layer_index,
                      }));

    // It's written last, and under another name first, so a handler never sees half a drop.
    auto const temporary_path = path::Join(scratch_arena, Array {folder, "drop.json.tmp"_s});
    TRY(WriteFile(temporary_path, json.WrittenString()));
    TRY(Rename(temporary_path, path::Join(scratch_arena, Array {folder, "drop.json"_s})));
    return k_success;
}

static void RunQueuedJobs(Engine& engine, Arena& scratch_arena) {
    auto& state = engine.drops;

    BoundedArray<State::DropJob, k_max_waiting_drops> jobs {};
    {
        state.mutex.Lock();
        DEFER { state.mutex.Unlock(); };
        for (auto const queued : state.queued_jobs) {
            auto job = *queued;
            job.paths = scratch_arena.Alloc<String>(queued->paths.size);
            for (auto const path_index : Range(job.paths.size))
                job.paths[path_index] = scratch_arena.Clone(queued->paths[path_index]);
            Append(jobs, job);
        }
        state.queued_jobs.size = 0;
        state.job_arena.Reset();
    }

    for (auto const& job : jobs) {
        auto const folder = path::Join(scratch_arena, Array {state.drops_folder, (String)job.drop_id});
        auto const outcome = CopyFilesForHandler(state, job, folder, scratch_arena);

        if (outcome.HasError() || state.waiting_drops.size == state.waiting_drops.Capacity()) {
            if (outcome.HasError())
                LogWarning(ModuleName::DropHandlers, "couldn't pass on dropped files: {}", outcome.Error());
            auto _ = Delete(folder,
                            {.type = DeleteOptions::Type::DirectoryRecursively, .fail_if_not_exists = false});
            engine.main_thread_callbacks.Push(
                [&engine, drop_id = job.drop_id, multiple = job.paths.size > 1]() {
                    FailDrop(engine,
                             drop_id,
                             multiple ? "Floe couldn't copy the files. Try dropping them again."_s
                                      : "Floe couldn't copy the file. Try dropping it again."_s);
                });
            engine.host.request_callback(&engine.host);
            continue;
        }

        auto const now = TimePoint::Now();
        Append(state.waiting_drops,
               State::WaitingDrop {
                   .drop_id = job.drop_id,
                   .executable = job.handler.executable,
                   .started = now,
                   .last_wake = now,
               });
        WakeHandler(job.handler.executable);
    }
}

// Checks everything about the library's file that can be checked before reading it. Null if it's not inside
// the Libraries folder.
static Optional<String> LibraryPathForMessage(State const& state, Message const& message, Arena& arena) {
    if (!IsSafeRelativePath(message.library_file)) return k_nullopt;
    auto const path = (String)path::Join(arena, Array {state.libraries_folder, (String)message.library_file});
    if (!sample_lib::DetermineFileFormat(path)) return k_nullopt;

    // Links could lead out of the folder.
    auto const real_path = TRY_OR(CanonicalizePath(arena, path), return k_nullopt);
    auto const real_folder = TRY_OR(CanonicalizePath(arena, state.libraries_folder), return k_nullopt);
    if (!path::IsWithinDirectory(real_path, real_folder)) return k_nullopt;

    return path;
}

static void HandleMessage(Engine& engine, Message const& message, Arena& scratch_arena) {
    auto& state = engine.drops;

    if (message.drop_id.size) {
        if (!IsWaitingFor(state, message.drop_id)) {
            LogDebug(ModuleName::DropHandlers, "ignoring a message for a drop that we're not waiting for");
            return;
        }
        RemoveWaitingDrop(state, message.drop_id);
    }

    switch (message.type) {
        case MessageType::LoadInstrument: {
            auto const library_path = LibraryPathForMessage(state, message, scratch_arena);
            if (!library_path) {
                LogWarning(ModuleName::DropHandlers, "ignoring a message whose library can't be used");
                if (message.drop_id.size) {
                    engine.main_thread_callbacks.Push([&engine, drop_id = message.drop_id]() {
                        FailDrop(engine, drop_id, "Floe couldn't find what was added."_s);
                    });
                    engine.host.request_callback(&engine.host);
                }
                return;
            }
            sample_lib_server::ReadLibrary(engine.shared_engine_systems.sample_library_server, *library_path);
            break;
        }
        case MessageType::ShowMessage: break;
    }

    engine.main_thread_callbacks.Push([&engine, message]() { ActOnMessage(engine, message); });
    engine.host.request_callback(&engine.host);
}

static ErrorCodeOr<void> ReadMessages(Engine& engine, Arena& scratch_arena) {
    auto& state = engine.drops;

    auto it = TRY(dir_iterator::Create(scratch_arena, state.own_messages_folder, {.get_file_size = true}));
    DEFER { dir_iterator::Destroy(it); };

    constexpr usize k_max_messages_per_poll = 16;
    for (auto _ : Range(k_max_messages_per_poll)) {
        auto const entry = TRY(dir_iterator::Next(it, scratch_arena));
        if (!entry) break;
        if (entry->type != FileType::File) continue;
        if (EndsWithSpan(entry->subpath, ".tmp"_s)) continue; // Still being written.

        auto const path = dir_iterator::FullPath(it, *entry, scratch_arena);
        if (!IsOwnedByCurrentUserAndNotLink(path).ValueOr(false)) continue;

        Optional<Message> message {};
        if (entry->file_size <= k_max_json_file_size)
            if (auto const json = ReadEntireFile(path, scratch_arena); json.HasValue())
                message = ParseMessage(json.Value(), scratch_arena);

        auto _ = Delete(path, {.type = DeleteOptions::Type::File, .fail_if_not_exists = false});

        if (!message) {
            LogWarning(ModuleName::DropHandlers, "ignoring a message that we don't understand");
            continue;
        }
        HandleMessage(engine, *message, scratch_arena);
    }
    return k_success;
}

static void WakeHandlersOrGiveUp(Engine& engine, Arena& scratch_arena) {
    auto& state = engine.drops;

    for (usize index = 0; index < state.waiting_drops.size;) {
        auto& waiting = state.waiting_drops[index];

        if (waiting.started.SecondsFromNow() >= k_give_up_seconds) {
            auto _ = Delete(path::Join(scratch_arena, Array {state.drops_folder, (String)waiting.drop_id}),
                            {.type = DeleteOptions::Type::DirectoryRecursively, .fail_if_not_exists = false});
            engine.main_thread_callbacks.Push(
                [&engine, drop_id = waiting.drop_id]() { HandlerDidNotRespond(engine, drop_id); });
            engine.host.request_callback(&engine.host);
            Remove(state.waiting_drops, index);
            continue;
        }

        if (waiting.last_wake.SecondsFromNow() >= k_wake_interval_seconds) {
            waiting.last_wake = TimePoint::Now();
            WakeHandler(waiting.executable);
        }
        ++index;
    }
}

void OnPollThread(Engine& engine) {
    if constexpr (!IS_LINUX) return; // Not implemented.

    auto& state = engine.drops;
    ArenaStartingFixed<4000> scratch_arena {PageAllocator::Instance()};

    if (!state.initialised) Init(engine, scratch_arena);
    if (!state.own_messages_folder.size) return;

    ReadHandlersIfNeeded(state, scratch_arena);
    RunQueuedJobs(engine, scratch_arena);

    if (auto const outcome = ReadMessages(engine, scratch_arena);
        outcome.HasError() && outcome.Error() == FilesystemError::PathDoesNotExist) {
        auto _ = CreateOwnMessagesFolder(state);
    }

    WakeHandlersOrGiveUp(engine, scratch_arena);

    // Other instances delete message folders that look abandoned.
    if (state.last_folder_touch.SecondsFromNow() >= k_folder_touch_interval_seconds) {
        state.last_folder_touch = TimePoint::Now();
        auto _ = SetModifiedTimeToNow(state.own_messages_folder);
    }

    if (state.waiting_drops.size)
        engine.shared_engine_systems.poll_quickly.Store(true, StoreMemoryOrder::Release);
}

// =======================================================================================================
// Tests

TEST_CASE(TestDropHandlerRegistration) {
    auto& arena = tester.scratch_arena;
    constexpr auto k_id = "com.example.handler"_s;

    SUBCASE("valid") {
        auto const handler = ParseHandlerRegistration(R"({
            "format_version": 1,
            "id": "com.example.handler",
            "name": "Example Handler",
            "extensions": ["wav", "FLAC", "aif"],
            "max_files": 3,
            "executable": "/opt/example/handler",
            "something_new": {"ignored": [1, 2]}
        })"_s,
                                                      k_id,
                                                      arena);
        REQUIRE(handler.HasValue());
        CHECK_EQ(handler->id, k_id);
        CHECK_EQ(handler->name, "Example Handler"_s);
        CHECK_EQ(handler->executable, "/opt/example/handler"_s);
        CHECK_EQ(handler->max_files, 3u);
        REQUIRE_EQ(handler->extensions.size, 3u);
        CHECK_EQ(handler->extensions[1], "flac"_s);
        CHECK(handler->Accepts("WAV"_s));
        CHECK(handler->Accepts("flac"_s));
        CHECK(!handler->Accepts("mp3"_s));
    }

    SUBCASE("max_files") {
        auto const with_max_files = [&](String max_files_field) {
            return ParseHandlerRegistration(
                Format(
                    arena,
                    R"({{"format_version":1,"id":"com.example.handler","name":"A","extensions":["wav"],{}"executable":"/a"}})",
                    max_files_field),
                k_id,
                arena);
        };
        CHECK_EQ(with_max_files(""_s).Value().max_files, 1u);
        CHECK_EQ(with_max_files("\"max_files\":100000,"_s).Value().max_files, k_max_files_per_drop);
        CHECK(!with_max_files("\"max_files\":0,"_s));
        CHECK(!with_max_files("\"max_files\":-1,"_s));
        CHECK(!with_max_files("\"max_files\":\"2\","_s));
    }

    SUBCASE("invalid") {
        auto const check_invalid = [&](String json) {
            CAPTURE(json);
            CHECK(!ParseHandlerRegistration(json, k_id, arena));
        };
        check_invalid(""_s);
        check_invalid("[]"_s);
        check_invalid("{}"_s);
        check_invalid("not json"_s);
        // Unknown version.
        check_invalid(
            R"({"format_version":2,"id":"com.example.handler","name":"A","extensions":["wav"],"executable":"/a"})"_s);
        // No version.
        check_invalid(R"({"id":"com.example.handler","name":"A","extensions":["wav"],"executable":"/a"})"_s);
        // ID isn't the file's name.
        check_invalid(
            R"({"format_version":1,"id":"com.example.other","name":"A","extensions":["wav"],"executable":"/a"})"_s);
        // No name.
        check_invalid(
            R"({"format_version":1,"id":"com.example.handler","extensions":["wav"],"executable":"/a"})"_s);
        // Name has a control character.
        check_invalid(
            R"({"format_version":1,"id":"com.example.handler","name":"A\nB","extensions":["wav"],"executable":"/a"})"_s);
        // Name of the wrong type.
        check_invalid(
            R"({"format_version":1,"id":"com.example.handler","name":5,"extensions":["wav"],"executable":"/a"})"_s);
        // No extensions.
        check_invalid(
            R"({"format_version":1,"id":"com.example.handler","name":"A","extensions":[],"executable":"/a"})"_s);
        check_invalid(R"({"format_version":1,"id":"com.example.handler","name":"A","executable":"/a"})"_s);
        // Extensions that aren't plain.
        check_invalid(
            R"({"format_version":1,"id":"com.example.handler","name":"A","extensions":[".wav"],"executable":"/a"})"_s);
        check_invalid(
            R"({"format_version":1,"id":"com.example.handler","name":"A","extensions":["a/b"],"executable":"/a"})"_s);
        check_invalid(
            R"({"format_version":1,"id":"com.example.handler","name":"A","extensions":["wav", 3],"executable":"/a"})"_s);
        // No executable, or not a full path.
        check_invalid(R"({"format_version":1,"id":"com.example.handler","name":"A","extensions":["wav"]})"_s);
        check_invalid(
            R"({"format_version":1,"id":"com.example.handler","name":"A","extensions":["wav"],"executable":"handler"})"_s);
        check_invalid(
            R"({"format_version":1,"id":"com.example.handler","name":"A","extensions":["wav"],"executable":"../a"})"_s);
        // Trailing text.
        check_invalid(
            R"({"format_version":1,"id":"com.example.handler","name":"A","extensions":["wav"],"executable":"/a"} x)"_s);
    }

    SUBCASE("IDs") {
        CHECK(IsValidHandlerId("com.example.handler-2_b"_s));
        CHECK(!IsValidHandlerId(""_s));
        CHECK(!IsValidHandlerId(".hidden"_s));
        CHECK(!IsValidHandlerId("a/b"_s));
        CHECK(!IsValidHandlerId("a b"_s));
        CHECK(!IsValidHandlerId(".."_s));
    }

    return k_success;
}

TEST_CASE(TestDropHandlerForFiles) {
    CHECK_EQ(DroppedFileExtension("/a/Kick 909.wav"_s), "wav"_s);
    CHECK_EQ(DroppedFileExtension("/a/Kick.909.WAV"_s), "WAV"_s);
    CHECK_EQ(DroppedFileExtension("/a/Kick"_s), ""_s);
    CHECK_EQ(DroppedFileExtension("/a/.wav"_s), ""_s);
    CHECK_EQ(DroppedFileExtension("/a.wav/Kick"_s), ""_s);
    CHECK_EQ(DroppedFileExtension("/a/Kick.w v"_s), ""_s);
    CHECK_EQ(DroppedFileExtension("/a/Kick."_s), ""_s);

    HandlerList handlers {};
    {
        Handler audio {};
        audio.id = "a.audio";
        Append(audio.extensions, "wav");
        Append(audio.extensions, "flac");
        Append(handlers, audio);

        Handler everything {};
        everything.id = "b.everything";
        Append(everything.extensions, "wav");
        Append(everything.extensions, "mid");
        Append(handlers, everything);
    }

    auto const handler_id = [&](Span<String const> paths) -> String {
        auto const handler = HandlerForFiles(handlers, paths);
        return handler ? (String)handler->id : ""_s;
    };
    CHECK_EQ(handler_id(Array {"/a/Kick.wav"_s}), "a.audio"_s);
    CHECK_EQ(handler_id(Array {"/a/Kick.WAV"_s, "/a/Snare.flac"_s}), "a.audio"_s);
    CHECK_EQ(handler_id(Array {"/a/Tune.mid"_s}), "b.everything"_s);
    CHECK_EQ(handler_id(Array {"/a/Kick.wav"_s, "/a/Tune.mid"_s}), "b.everything"_s);
    CHECK_EQ(handler_id(Array {"/a/Snare.flac"_s, "/a/Tune.mid"_s}), ""_s);
    CHECK_EQ(handler_id(Array {"/a/Kick.mp3"_s}), ""_s);
    CHECK_EQ(handler_id(Array {"/a/Kick"_s}), ""_s);
    CHECK_EQ(handler_id({}), ""_s);

    return k_success;
}

struct DropJsonForTest {
    s64 format_version;
    String handler;
    String floe_id;
    s64 layer;
    BoundedArray<String, 8> file_keys_and_values;
    u32 num_keys;
};

// Reads it as a handler would.
static VoidOrError<json::ReadError> ReadDropJsonForTest(String json, Arena& arena, DropJsonForTest& out) {
    json::ReadContext ctx {.text = json, .scratch = arena};
    TRY(json::BeginObject(ctx));
    while (auto const key = TRY(json::NextKey(ctx))) {
        ++out.num_keys;
        if (*key == "format_version"_s) {
            out.format_version = TRY(json::ReadInt(ctx));
        } else if (*key == "handler"_s) {
            out.handler = TRY(json::ReadString(ctx));
        } else if (*key == "floe_id"_s) {
            out.floe_id = TRY(json::ReadString(ctx));
        } else if (*key == "layer"_s) {
            out.layer = TRY(json::ReadInt(ctx));
        } else if (*key == "files"_s) {
            TRY(json::BeginArray(ctx));
            while (TRY(json::NextElement(ctx))) {
                TRY(json::BeginObject(ctx));
                while (auto const file_key = TRY(json::NextKey(ctx))) {
                    if (out.file_keys_and_values.size + 2 > out.file_keys_and_values.Capacity())
                        return json::ReadError {"Too many files"_s, ctx.pos};
                    Append(out.file_keys_and_values, *file_key);
                    Append(out.file_keys_and_values, TRY(json::ReadString(ctx)));
                }
            }
        } else {
            return json::ReadError {"Unexpected key"_s, ctx.pos};
        }
    }
    TRY(json::ExpectEnd(ctx));
    return k_success;
}

TEST_CASE(TestDropJson) {
    auto& arena = tester.scratch_arena;

    AllocatingWriter json {arena};
    TRY(WriteDropJson(json.writer,
                      {
                          .handler_id = "com.example.handler"_s,
                          .files =
                              Array {
                                  DropFile {"1.wav"_s, "Kick \"909\".wav"_s},
                                  DropFile {"2.flac"_s, "Snare\\é.flac"_s},
                              },
                          .floe_id = "5f0c2a9e41d7b836"_s,
                          .layer_index = 1,
                      }));

    DropJsonForTest read {};
    REQUIRE(ReadDropJsonForTest(json.WrittenString(), arena, read).Succeeded());
    CHECK_EQ(read.num_keys, 5u);
    CHECK_EQ(read.format_version, 1);
    CHECK_EQ(read.handler, "com.example.handler"_s);
    CHECK_EQ(read.floe_id, "5f0c2a9e41d7b836"_s);
    CHECK_EQ(read.layer, 2);
    REQUIRE_EQ(read.file_keys_and_values.size, 8u);
    CHECK_EQ(read.file_keys_and_values[0], "file"_s);
    CHECK_EQ(read.file_keys_and_values[1], "1.wav"_s);
    CHECK_EQ(read.file_keys_and_values[2], "original_name"_s);
    CHECK_EQ(read.file_keys_and_values[3], "Kick \"909\".wav"_s);
    CHECK_EQ(read.file_keys_and_values[5], "2.flac"_s);
    CHECK_EQ(read.file_keys_and_values[7], "Snare\\é.flac"_s);

    auto const id = MakeRandomId();
    CHECK_EQ(id.size, 16u);
    CHECK(IsValidHandlerId(id));
    CHECK_NEQ(id, MakeRandomId());

    return k_success;
}

TEST_CASE(TestDropMessages) {
    auto& arena = tester.scratch_arena;

    SUBCASE("load_instrument") {
        auto const message = ParseMessage(R"({
            "format_version": 1,
            "type": "load_instrument",
            "library_file": "My Samples/floe.lua",
            "library_id": "My Samples",
            "instrument_id": "Kick 909 #a1b2c3d4e5f60718",
            "layer": 2,
            "drop_id": "8c4957da435d48e1",
            "unknown": null
        })"_s,
                                          arena);
        REQUIRE(message.HasValue());
        CHECK(message->type == MessageType::LoadInstrument);
        CHECK_EQ(message->library_file, "My Samples/floe.lua"_s);
        CHECK_EQ(message->library_id, "My Samples"_s);
        CHECK_EQ(message->instrument_id, "Kick 909 #a1b2c3d4e5f60718"_s);
        CHECK_EQ(message->layer_index.Value(), 1);
        CHECK_EQ(message->drop_id, "8c4957da435d48e1"_s);
    }

    SUBCASE("load_instrument without a drop") {
        auto const message = ParseMessage(
            R"({"format_version":1,"type":"load_instrument","library_file":"a/floe.lua","library_id":"A","instrument_id":"B","layer":3})"_s,
            arena);
        REQUIRE(message.HasValue());
        CHECK_EQ(message->drop_id.size, 0u);
        CHECK_EQ(message->layer_index.Value(), 2);
    }

    SUBCASE("show_message") {
        auto const message = ParseMessage(R"({
            "format_version": 1,
            "type": "show_message",
            "text": "That file couldn't be read.",
            "layer": 2,
            "drop_id": "8c4957da435d48e1",
            "offer_open": true
        })"_s,
                                          arena);
        REQUIRE(message.HasValue());
        CHECK(message->type == MessageType::ShowMessage);
        CHECK_EQ(message->text, "That file couldn't be read."_s);
        CHECK(message->offer_open);
        CHECK_EQ(message->drop_id, "8c4957da435d48e1"_s);

        auto const minimal =
            ParseMessage(R"({"format_version":1,"type":"show_message","text":"Hi"})"_s, arena);
        REQUIRE(minimal.HasValue());
        CHECK(!minimal->offer_open);
        CHECK(!minimal->layer_index);
        CHECK_EQ(minimal->drop_id.size, 0u);
    }

    SUBCASE("text length") {
        auto const with_text_size = [&](usize size) {
            auto const text = arena.Alloc<char>(size);
            FillMemory(text.data, 'a', size);
            return ParseMessage(
                Format(arena, R"({{"format_version":1,"type":"show_message","text":"{}"}})", (String)text),
                arena);
        };
        CHECK(with_text_size(k_max_message_text_size).HasValue());
        CHECK(!with_text_size(k_max_message_text_size + 1));
        CHECK(!with_text_size(0));
    }

    SUBCASE("invalid") {
        auto const check_invalid = [&](String json) {
            CAPTURE(json);
            CHECK(!ParseMessage(json, arena));
        };
        check_invalid(""_s);
        check_invalid("{}"_s);
        check_invalid(R"({"format_version":1})"_s);
        check_invalid(R"({"format_version":1,"type":"something_else"})"_s);
        check_invalid(R"({"format_version":2,"type":"show_message","text":"Hi"})"_s);
        check_invalid(R"({"type":"show_message","text":"Hi"})"_s);
        check_invalid(R"({"format_version":1,"type":"show_message"})"_s);
        check_invalid(R"({"format_version":1,"type":"show_message","text":7})"_s);
        check_invalid(R"({"format_version":1,"type":"show_message","text":"a\tb"})"_s);
        check_invalid(R"({"format_version":1,"type":"show_message","text":"Hi","layer":0})"_s);
        check_invalid(R"({"format_version":1,"type":"show_message","text":"Hi","layer":4})"_s);
        check_invalid(R"({"format_version":1,"type":"show_message","text":"Hi","offer_open":"yes"})"_s);
        check_invalid(R"({"format_version":1,"type":"show_message","text":"Hi","drop_id":"../x"})"_s);
        // No layer.
        check_invalid(
            R"({"format_version":1,"type":"load_instrument","library_file":"a/floe.lua","library_id":"A","instrument_id":"B"})"_s);
        // No instrument.
        check_invalid(
            R"({"format_version":1,"type":"load_instrument","library_file":"a/floe.lua","library_id":"A","layer":1})"_s);
        // Paths that lead outside the Libraries folder.
        check_invalid(
            R"({"format_version":1,"type":"load_instrument","library_file":"../a/floe.lua","library_id":"A","instrument_id":"B","layer":1})"_s);
        check_invalid(
            R"({"format_version":1,"type":"load_instrument","library_file":"/etc/floe.lua","library_id":"A","instrument_id":"B","layer":1})"_s);
        check_invalid(
            R"({"format_version":1,"type":"load_instrument","library_file":"a/../../floe.lua","library_id":"A","instrument_id":"B","layer":1})"_s);
    }

    SUBCASE("relative paths") {
        CHECK(IsSafeRelativePath("My Samples/floe.lua"_s));
        CHECK(IsSafeRelativePath("floe.lua"_s));
        CHECK(IsSafeRelativePath("a/b/c/..d/floe.lua"_s));
        CHECK(!IsSafeRelativePath(""_s));
        CHECK(!IsSafeRelativePath("/a/floe.lua"_s));
        CHECK(!IsSafeRelativePath("a//floe.lua"_s));
        CHECK(!IsSafeRelativePath("a/./floe.lua"_s));
        CHECK(!IsSafeRelativePath("a/../floe.lua"_s));
        CHECK(!IsSafeRelativePath(".."_s));
        CHECK(!IsSafeRelativePath("a/"_s));
        CHECK(!IsSafeRelativePath("a\\..\\floe.lua"_s));
        CHECK(!IsSafeRelativePath("C:/floe.lua"_s));
        CHECK(!IsSafeRelativePath("a/\xff.lua"_s));
    }

    return k_success;
}

TEST_CASE(TestDropLibraryPathStaysInLibraries) {
    auto& arena = tester.scratch_arena;
    auto const root = tests::TempFolderUnique(tester);

    State state {};
    state.libraries_folder = path::Join(arena, Array {root, "Libraries"_s});
    String const library_folder = path::Join(arena, Array {state.libraries_folder, "Mine"_s});
    String const outside_folder = path::Join(arena, Array {root, "Outside"_s});
    TRY(CreateDirectory(library_folder, {.create_intermediate_directories = true}));
    TRY(CreateDirectory(outside_folder, {.create_intermediate_directories = true}));
    TRY(WriteFile(path::Join(arena, Array {library_folder, "floe.lua"_s}), ""_s));
    TRY(WriteFile(path::Join(arena, Array {library_folder, "notes.txt"_s}), ""_s));
    TRY(WriteFile(path::Join(arena, Array {outside_folder, "floe.lua"_s}), ""_s));

    auto const path_for = [&](String library_file) {
        Message message {};
        AssignTruncating(message.library_file, library_file);
        return LibraryPathForMessage(state, message, arena);
    };

    CHECK_EQ(path_for("Mine/floe.lua"_s).Value(), path::Join(arena, Array {library_folder, "floe.lua"_s}));
    CHECK(!path_for("Mine/missing.floe.lua"_s));
    CHECK(!path_for("Mine/notes.txt"_s)); // Not a library.
    CHECK(!path_for("../Outside/floe.lua"_s));

#if !IS_WINDOWS
    {
        // A link inside Libraries that leads out of it.
        NullTerminatedPathBuffer link_buffer;
        NullTerminatedPathBuffer target_buffer;
        auto const link = path::Join(arena, Array {state.libraries_folder, "Link"_s});
        REQUIRE(symlink(TRY(NullTerminatedPath(outside_folder, target_buffer)),
                        TRY(NullTerminatedPath(link, link_buffer))) == 0);
        CHECK(!path_for("Link/floe.lua"_s));
    }
#endif

    return k_success;
}

TEST_CASE(TestDropFolderHelpers) {
#if !IS_WINDOWS
    auto& arena = tester.scratch_arena;
    auto const root = tests::TempFolderUnique(tester);
    String const folder = path::Join(arena, Array {root, "folder"_s});
    String const file = path::Join(arena, Array {folder, "file"_s});
    String const link = path::Join(arena, Array {root, "link"_s});
    TRY(CreateDirectory(folder));
    TRY(WriteFile(file, "text"_s));

    CHECK(TRY(IsOwnedByCurrentUserAndNotLink(folder)));
    CHECK(TRY(IsOwnedByCurrentUserAndNotLink(file)));
    CHECK(IsOwnedByCurrentUserAndNotLink(path::Join(arena, Array {root, "missing"_s})).HasError());

    NullTerminatedPathBuffer link_buffer;
    NullTerminatedPathBuffer target_buffer;
    REQUIRE(symlink(TRY(NullTerminatedPath(file, target_buffer)),
                    TRY(NullTerminatedPath(link, link_buffer))) == 0);
    CHECK(!TRY(IsOwnedByCurrentUserAndNotLink(link)));

    TRY(MakePrivateToCurrentUser(folder));
    TRY(MakePrivateToCurrentUser(file));
    struct stat info;
    NullTerminatedPathBuffer path_buffer;
    REQUIRE(stat(TRY(NullTerminatedPath(folder, path_buffer)), &info) == 0);
    CHECK_EQ((u32)(info.st_mode & 0777), 0700u);
    REQUIRE(stat(TRY(NullTerminatedPath(file, path_buffer)), &info) == 0);
    CHECK_EQ((u32)(info.st_mode & 0777), 0600u);

    // Folders can be given a new modified time, and it can be read back.
    TRY(SetModifiedTimeToNow(folder));
    auto const age_ns = NanosecondsSinceEpoch() - TRY(LastModifiedTimeNsSinceEpoch(folder));
    CHECK(age_ns >= 0);
    CHECK(age_ns < (s128)60 * 1'000'000'000);
#endif
    return k_success;
}

TEST_CASE(TestStartDetachedProcess) {
#if IS_LINUX
    auto& arena = tester.scratch_arena;
    auto const folder = tests::TempFolderUnique(tester);
    auto const script = path::Join(arena, Array {folder, "handler.sh"_s});
    auto const output = path::Join(arena, Array {folder, "output.txt"_s});
    TRY(WriteFile(
        script,
        Format(arena, "#!/bin/sh\necho \"ran $1\" > '{}.tmp'\nmv '{}.tmp' '{}'\n", output, output, output)));

    // Not executable yet.
    CHECK(StartDetachedProcess(script, Array {"--background"_s}).HasError());
    CHECK(StartDetachedProcess("handler.sh"_s, {}).HasError());

    NullTerminatedPathBuffer script_buffer;
    REQUIRE(chmod(TRY(NullTerminatedPath(script, script_buffer)), 0700) == 0);
    TRY(StartDetachedProcess(script, Array {"--background"_s}));

    Optional<String> written {};
    for (auto _ : Range(200)) {
        if (auto const o = ReadEntireFile(output, arena); o.HasValue()) {
            written = o.Value();
            break;
        }
        SleepThisThread(10);
    }
    REQUIRE(written.HasValue());
    CHECK_EQ(*written, "ran --background\n"_s);
#else
    CHECK(StartDetachedProcess("/bin/sh"_s, {}).HasError());
#endif

    return k_success;
}

} // namespace drops

TEST_REGISTRATION(RegisterDropHandlerTests) {
    REGISTER_TEST(drops::TestDropHandlerRegistration);
    REGISTER_TEST(drops::TestDropHandlerForFiles);
    REGISTER_TEST(drops::TestDropJson);
    REGISTER_TEST(drops::TestDropMessages);
    REGISTER_TEST(drops::TestDropLibraryPathStaysInLibraries);
    REGISTER_TEST(drops::TestDropFolderHelpers);
    REGISTER_TEST(drops::TestStartDetachedProcess);
}
