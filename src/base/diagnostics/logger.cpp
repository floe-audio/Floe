// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "logger.hpp"

#include "base/foundation/foundation.hpp"
#include "base/os/filesystem.hpp"
#include "base/os/misc.hpp"
#include "base/testing/test_framework.hpp"

static u32 Mask(u32 val) { return val & (LogRingBuffer::k_buffer_size - 1); }

void LogRingBuffer::Write(String message) {
    // We allow indexes to grow continuously until they naturally wrap around. These are the requirements
    // to make this work.
    static_assert(IsPowerOfTwo(k_buffer_size));
    static_assert(UnsignedInt<decltype(write)>);
    static_assert(Same<decltype(write), decltype(read)>);
    // The maximum capacity can only be half the range of the index data types. (So 2^31-1 when using 32
    // bit unsigned integers)
    static_assert(k_buffer_size <= ((1 << ((sizeof(write) * 8) - 1)) - 1));

    if (message.size > k_max_message_size) [[unlikely]]
        message.size = FindUtf8TruncationPoint(message, k_max_message_size);

    if (!mutex.Lock(2000u)) throw PanicException {};
    DEFER { mutex.Unlock(); };

    constexpr usize k_prefix_bytes = 1 + sizeof(u64);

    // if there's no room for this message, we remove the oldest messages until there is room
    while (true) {
        auto const used = (decltype(write))(write - read);
        ASSERT_HOT(used <= buffer.size);
        auto const remaining = buffer.size - used;

        if (remaining >= (message.size + k_prefix_bytes))
            // There's enough space.
            break;

        // Advance the read pointer to remove the oldest message.
        auto const tail_message_size = buffer[Mask(read)];
        read += 1; // message size byte
        read += sizeof(u64); // timestamp
        read += tail_message_size;
    }

    // Write the message size.
    buffer[Mask(write++)] = (u8)message.size;

    // Write the bytes of the u64 timestamp.
    auto const seconds_since_epoch = (u64)MicrosecondsSinceEpoch() / 1'000'000;
    for (usize i = 0; i < sizeof(u64); i++)
        buffer[Mask(write++)] = (u8)(seconds_since_epoch >> (i * 8));

    // Write the message.
    for (auto c : message)
        buffer[Mask(write++)] = (u8)c;
}

static void CopyRingBuffer(LogRingBuffer const& ring, LogRingBuffer::Snapshot& out) {
    out.buffer.size = 0;

    // The cast is needed because u16 subtraction is done as int, which goes negative once 'write' has
    // wrapped.
    auto const size = (decltype(ring.write))(ring.write - ring.read);

    // We might be handling a crash that was caused by corrupted memory, so we don't assert.
    if (size > ring.buffer.size) return;

    // We copy it so that there is no ring-buffer wrap-around issues.
    for (auto const index : Range<u32>(size))
        out.buffer.data[index] = ring.buffer[Mask((u32)ring.read + index)];
    out.buffer.size = size;
}

LogRingBuffer::Snapshot LogRingBuffer::TakeSnapshot() {
    mutex.Lock();
    DEFER { mutex.Unlock(); };

    Snapshot snapshot {};
    CopyRingBuffer(*this, snapshot);
    return snapshot;
}

bool LogRingBuffer::TryTakeSnapshot(Snapshot& out) {
    constexpr u32 k_max_attempts = 1000;
    for (auto _ : Range(k_max_attempts)) {
        if (!mutex.TryLock()) continue;
        DEFER { mutex.Unlock(); };
        CopyRingBuffer(*this, out);
        return true;
    }
    return false;
}

Optional<LogRingBuffer::Message> LogRingBuffer::Snapshot::Next(usize& pos) const {
    constexpr usize k_prefix_bytes = 1 + sizeof(u64);
    if (pos + k_prefix_bytes > buffer.size) return k_nullopt;

    auto const message_size = (u8)buffer[pos++];
    u64 seconds_since_epoch = 0;
    for (usize i = 0; i < sizeof(u64); i++)
        seconds_since_epoch |= ((u64)buffer[pos++]) << (i * 8);

    auto const message_start = pos;
    if (message_start + message_size > buffer.size) return k_nullopt;
    pos += message_size;

    return LogRingBuffer::Message {
        .seconds_since_epoch = seconds_since_epoch,
        .message = String {(char const*)(u8 const*)buffer.data + message_start, message_size},
    };
}

void LogRingBuffer::Reset() {
    mutex.Lock();
    DEFER { mutex.Unlock(); };
    write = 0;
    read = 0;
}

static thread_local Optional<u16> g_log_instance_index {};

ScopedLogInstance::ScopedLogInstance(u16 instance_index)
    : previous(Exchange(g_log_instance_index, instance_index)) {}
ScopedLogInstance::~ScopedLogInstance() { g_log_instance_index = previous; }

ErrorCodeOr<void> WriteLogLine(Writer& writer,
                               ModuleName module_name,
                               LogLevel level,
                               MessageWriteFunction write_message,
                               WriteLogLineOptions options) {
    bool needs_space = false;
    bool needs_open_bracket = true;

    auto const begin_prefix_item = [&]() -> ErrorCodeOr<void> {
        char buf[2];
        usize len = 0;
        if (Exchange(needs_open_bracket, false)) buf[len++] = '[';
        if (Exchange(needs_space, true)) buf[len++] = ' ';
        if (len) TRY(writer.WriteChars({buf, len}));
        return k_success;
    };

    if (options.timestamp) {
        TRY(begin_prefix_item());
        TRY(FormatAppendRaw(writer, LocalTimeFromNanosecondsSinceEpoch(NanosecondsSinceEpoch())));
    }

    TRY(begin_prefix_item());
    TRY(writer.WriteChars(ModuleNameString(module_name)));

    if (!(options.no_info_prefix && level == LogLevel::Info)) {
        TRY(begin_prefix_item());
        TRY(writer.WriteChars(({
            String s;
            switch (level) {
                case LogLevel::Debug:
                    s = options.ansi_colors ? String(ANSI_COLOUR_FOREGROUND_BLUE("debug")) : "debug";
                    break;
                case LogLevel::Info: s = "info"; break;
                case LogLevel::Warning:
                    s = options.ansi_colors ? String(ANSI_COLOUR_FOREGROUND_YELLOW("warning")) : "warning";
                    break;
                case LogLevel::Error:
                    s = options.ansi_colors ? String(ANSI_COLOUR_FOREGROUND_RED("error")) : "error";
            }
            s;
        })));
    }

    if (options.thread) {
        TRY(begin_prefix_item());
        Array<char, k_max_thread_name_size> thread_name_buffer;
        if (auto const thread_name = ThreadName(thread_name_buffer, false))
            TRY(writer.WriteChars(*thread_name));
        else
            TRY(FormatToWriter(writer, "{x}", CurrentThreadId()));
    }

    if (options.instance && g_log_instance_index) {
        TRY(begin_prefix_item());
        TRY(FormatToWriter(writer, "#{}", *g_log_instance_index));
    }

    auto const prefix_was_written = !needs_open_bracket;

    if (prefix_was_written) TRY(writer.WriteChars("] "));
    TRY(write_message(writer));
    if (options.newline) TRY(writer.WriteChar('\n'));
    return k_success;
}

void Trace(ModuleName module_name, String message, SourceLocation loc) {
    Log(module_name, LogLevel::Debug, [&](Writer& writer) -> ErrorCodeOr<void> {
        TRY(FormatToWriter(writer,
                           "trace: {}({}): {}",
                           FromNullTerminated(loc.file),
                           loc.line,
                           loc.function));
        if (message.size) TRY(FormatToWriter(writer, ": {}", message));
        return k_success;
    });
}

constexpr auto k_log_extension = ".log"_ca;

// Starts with the time so that files are in order when sorted by name. Other processes can be making log
// files at the same time, so the time isn't enough to be unique.
static BoundedString<48> LogFilename(DateAndTime const& time, u32 unique_number) {
    BoundedString<48> name;
    FormatAdvance(name,
                  "{}-{02}-{02}_{02}-{02}-{02}_",
                  time.year,
                  time.months_since_jan + 1,
                  time.day_of_month,
                  time.hour,
                  time.minute,
                  time.second);
    Array<char, 16> number_buffer;
    auto const number_size =
        IntToString(unique_number, number_buffer.data, {.base = IntToStringOptions::Base::Base32});
    WriteAdvance(name, String {number_buffer.data, number_size});
    WriteAdvance(name, k_log_extension);
    return name;
}

ErrorCodeOr<void> CleanupOldLogFilesIfNeeded(Arena& scratch_arena) {
    InitLogFolderIfNeeded();

    constexpr usize k_max_log_files = 30;

    auto const entries =
        TRY(FindEntriesInFolder(scratch_arena,
                                *LogFolder(),
                                {
                                    .options =
                                        {
                                            .wildcard = ConcatArrays("*"_ca, k_log_extension),
                                        },
                                    .recursive = false,
                                    .only_file_type = FileType::File,
                                }));
    if (entries.size <= k_max_log_files) return k_success;

    struct Entry {
        dir_iterator::Entry const* entry;
        s128 last_modified;
    };
    auto entries_with_last_modified = scratch_arena.Alloc<Entry>(entries.size);
    usize num_entries_with_last_modified = 0;

    for (auto const& entry : entries) {
        auto const full_path = path::Join(scratch_arena, Array {*LogFolder(), entry.subpath});
        DEFER { scratch_arena.Free(full_path.ToByteSpan()); };

        // We don't use the time in the filename because a file from a long-running process might still be in
        // use. Another process might have just deleted this file.
        auto const last_modified = TRY_OR(LastModifiedTimeNsSinceEpoch(full_path), continue);

        entries_with_last_modified[num_entries_with_last_modified++] = Entry {&entry, last_modified};
    }
    entries_with_last_modified.size = num_entries_with_last_modified;

    if (entries_with_last_modified.size <= k_max_log_files) return k_success;

    Sort(entries_with_last_modified,
         [](Entry const& a, Entry const& b) { return a.last_modified < b.last_modified; });

    for (auto i : Range(entries_with_last_modified.size - k_max_log_files)) {
        auto const entry = entries_with_last_modified[i];
        auto const full_path = path::Join(scratch_arena, Array {*LogFolder(), entry.entry->subpath});
        DEFER { scratch_arena.Free(full_path.ToByteSpan()); };
        LogDebug(ModuleName::Global, "deleting old log file: {}"_s, full_path);
        auto _ = Delete(full_path, {.type = DeleteOptions::Type::File});
    }

    return k_success;
}

static CountedInitFlag g_counted_init_flag {};

// Guards the log file: opening, writing and closing. Recursive because a message can log or panic while it's
// being written.
static MutexThinRecursive g_file_mutex {};
static bool g_file_open_attempted = false;
[[clang::no_destroy]] static Optional<File> g_file {};
static usize g_queued_bytes_in_file = 0;

// Messages wait here for a background thread to write them. There's 2 buffers so that threads can carry on
// logging while the other buffer is being written to the file.
struct LogFileQueue {
    struct Taken {
        String messages;
        u32 num_dropped;
    };

    void Push(String message) {
        mutex.Lock();
        DEFER { mutex.Unlock(); };
        auto& buffer = buffers[active_buffer];
        if (message.size > buffer.size - size) {
            ++num_dropped;
            return;
        }
        CopyMemory(buffer.data + size, message.data, message.size);
        size += message.size;
    }

    // The result is valid until the next call. Only one thread can be using this at a time.
    Taken Take() {
        mutex.Lock();
        DEFER { mutex.Unlock(); };
        auto const& buffer = buffers[active_buffer];
        active_buffer ^= 1;
        return {
            .messages = {buffer.data, Exchange(size, 0uz)},
            .num_dropped = Exchange(num_dropped, 0u),
        };
    }

    MutexThin mutex {};
    u8 active_buffer = 0;
    usize size = 0;
    u32 num_dropped = 0;
    Array<Array<char, Kb(32)>, 2> buffers;
};

static LogFileQueue g_file_queue {};

static LogConfig g_config {};
static LogRingBuffer g_message_ring_buffer {};

void InitLogger(LogConfig config) {
    ZoneScoped;
    CountedInit(g_counted_init_flag, [&]() {
        g_config = config;

        ArenaStartingFixed<64> arena {PageAllocator::Instance()};
        if (auto const level_name = GetEnvironmentVariable("FLOE_LOG_LEVEL", arena);
            level_name && level_name->size) {
            if (auto const level = ParseLogLevelName(*level_name))
                g_config.min_level_allowed = *level;
            else
                LogWarning(ModuleName::Global,
                           "FLOE_LOG_LEVEL is invalid, it should be debug, info, warning or error");
        }
    });
}

void SetLogLevel(LogLevel level) { g_config.min_level_allowed = level; }
LogLevel GetLogLevel() { return g_config.min_level_allowed; }

void ShutdownLogger() {
    ZoneScoped;
    CountedDeinit(g_counted_init_flag, []() {
        g_file_mutex.Lock();
        DEFER { g_file_mutex.Unlock(); };
        g_file.Clear();
        g_file_open_attempted = false;
        g_queued_bytes_in_file = 0;
    });
}

LogRingBuffer::Snapshot GetLatestLogMessages() { return g_message_ring_buffer.TakeSnapshot(); }

bool TryGetLatestLogMessages(LogRingBuffer::Snapshot& out) {
    return g_message_ring_buffer.TryTakeSnapshot(out);
}

static void
LogToStderr(ModuleName module_name, LogLevel level, FunctionRef<ErrorCodeOr<void>(Writer&)> write_message) {
    constexpr WriteLogLineOptions k_config {
        .ansi_colors = true,
        .no_info_prefix = false,
        .timestamp = true,
        .thread = true,
        .instance = true,
    };
    auto& mutex = StdStreamMutex(StdStream::Err);
    mutex.Lock();
    DEFER { mutex.Unlock(); };

    Array<u8, Kb(4)> buffer;
    auto writer = StdWriter(StdStream::Err, buffer);
    DEFER { writer.FlushOrDiscard(); };

    auto _ = WriteLogLine(writer, module_name, level, write_message, k_config);
}

static Optional<File> OpenLogFile() {
    InitLogFolderIfNeeded();

    auto seed = RandomSeed();
    ArenaStartingFixed<500> arena {PageAllocator::Instance()};

    auto const log_folder = *LogFolder();
    if constexpr (!IS_LINUX) ASSERT(IsValidUtf8(log_folder));

    for (auto _ : Range(10)) {
        auto const path =
            path::Join(arena, Array {log_folder, (String)LogFilename(LocalTimeNow(), (u32)RandomU64(seed))});
        auto file_outcome =
            OpenFile(path,
                     {
                         .capability = FileMode::Capability::Append,
                         .win32_share = FileMode::Share::DeleteRename | FileMode::Share::ReadWrite,
                         .creation = FileMode::Creation::CreateNew,
                     });
        if (file_outcome.HasValue()) return file_outcome.ReleaseValue();
        if (file_outcome.Error() == FilesystemError::PathAlreadyExists) continue;

        StdPrintFLocked(StdStream::Err,
                        "{} failed to open log file: {}\n",
                        CurrentThreadId(),
                        file_outcome.Error());
        return k_nullopt;
    }

    StdPrintFLocked(StdStream::Err, "{} failed to open log file: too many attempts\n", CurrentThreadId());
    return k_nullopt;
}

static void
LogToFile(ModuleName module_name, LogLevel level, FunctionRef<ErrorCodeOr<void>(Writer&)> write_message) {
    g_file_mutex.Lock();
    DEFER { g_file_mutex.Unlock(); };

    if (!Exchange(g_file_open_attempted, true)) g_file = OpenLogFile();
    if (!g_file) return;

    Array<u8, Kb(4)> buffer;
    auto writer = g_file->Writer(buffer);
    DEFER {
        auto outcome = writer.Flush();
        if (outcome.HasError()) {
            LogToStderr(ModuleName::Global, LogLevel::Error, [outcome](Writer& writer) {
                return FormatToWriter(writer, "defer flush failed to write log file: {}"_s, outcome.Error());
            });
        }
        // We've done what we can with the outcome, let's not trigger any assertion.
        writer.DiscardBuffered();
    };

    auto o = WriteLogLine(writer,
                          module_name,
                          level,
                          write_message,
                          {
                              .ansi_colors = false,
                              .no_info_prefix = false,
                              .timestamp = true,
                              .thread = true,
                              .instance = true,
                          });
    if (o.HasError()) {
        LogToStderr(ModuleName::Global, LogLevel::Error, [o](Writer& writer) {
            return FormatToWriter(writer, "failed to write log file: {}"_s, o.Error());
        });
    }
}

static void
QueueForFile(ModuleName module_name, LogLevel level, FunctionRef<ErrorCodeOr<void>(Writer&)> write_message) {
    Array<char, Kb(4)> buffer;
    FixedWriter message {Span<char> {buffer}.SubSpan(0, buffer.size - 1)};
    auto _ = WriteLogLine(message.writer,
                          module_name,
                          level,
                          write_message,
                          {
                              .timestamp = true,
                              .thread = true,
                              .instance = true,
                              .newline = false,
                          });
    auto const size = message.WrittenString().size;
    buffer[size] = '\n';
    g_file_queue.Push({buffer.data, size + 1});
}

void WriteQueuedLogMessages(WriteQueuedLogMessagesOptions options) {
    if (!g_config.queue_file_messages) return;

    g_file_mutex.Lock();
    DEFER { g_file_mutex.Unlock(); };

    if (auto const taken = g_file_queue.Take(); taken.messages.size) {
        // We move on to a new file when it gets big, so that old files can be cleaned up even if something
        // logs endlessly.
        constexpr usize k_max_bytes_per_file = Kb(256);
        if (g_queued_bytes_in_file >= k_max_bytes_per_file) {
            g_file = OpenLogFile();
            g_queued_bytes_in_file = 0;
            ArenaStartingFixed<2000> scratch_arena {PageAllocator::Instance()};
            auto _ = CleanupOldLogFilesIfNeeded(scratch_arena);
        } else if (!Exchange(g_file_open_attempted, true)) {
            g_file = OpenLogFile();
        }

        if (g_file) {
            auto _ = g_file->Write(taken.messages.ToByteSpan());
            if (taken.num_dropped)
                auto _ = g_file->Write(
                    FormatInline<64>("({} messages dropped)\n", taken.num_dropped).Items().ToByteSpan());
            g_queued_bytes_in_file += taken.messages.size;
        }
    }

    if (options.close_file) {
        g_file.Clear();
        g_file_open_attempted = false;
        g_queued_bytes_in_file = 0;
    }
}

void LogErased(ModuleName module_name, LogLevel level, String format, Span<FormatArg const> args) {
    Log(module_name, level, [&](Writer& writer) { return FormatArgsToWriter(writer, format, args); });
}

void Log(ModuleName module_name, LogLevel level, FunctionRef<ErrorCodeOr<void>(Writer&)> write_message) {
    if (level < g_config.min_level_allowed) return;

    // Info, warnings and errors should be added to the ring buffer. We can access these when we report errors
    // online.
    if (level > LogLevel::Debug) {
        Array<char, LogRingBuffer::k_max_message_size> message_storage;
        FixedWriter message {message_storage};
        auto _ = WriteLogLine(message.writer,
                              module_name,
                              level,
                              write_message,
                              {
                                  .ansi_colors = false,
                                  .no_info_prefix = true,
                                  .timestamp = false,
                                  .thread = true,
                                  .instance = true,
                                  .newline = false,
                              });
        g_message_ring_buffer.Write(message.WrittenString());
    }

    if (level == LogLevel::Debug) {
        Array<char, Kb(8)> message_storage;
        FixedWriter message {message_storage};
        auto const o = write_message(message.writer);
        if (o.Succeeded()) TracyMessage(message.WrittenString().data, message.WrittenString().size);
    }

    // In production, stderr belongs to the host.
    if constexpr (!PRODUCTION_BUILD) LogToStderr(module_name, level, write_message);
    if (g_config.queue_file_messages)
        QueueForFile(module_name, level, write_message);
    else
        LogToFile(module_name, level, write_message);
}

TEST_CASE(TestLogFileQueue) {
    auto& queue = *tester.scratch_arena.New<LogFileQueue>();

    CHECK_EQ(queue.Take().messages.size, 0u);

    queue.Push("a\n");
    queue.Push("b\n");
    auto const first = queue.Take();
    queue.Push("c\n");
    CHECK_EQ(first.messages, "a\nb\n"_s);
    CHECK_EQ(queue.Take().messages, "c\n"_s);
    CHECK_EQ(queue.Take().messages.size, 0u);

    // When it's full, what's already there is kept.
    auto const big = tester.scratch_arena.Alloc<char>(Kb(20));
    FillMemory(big.data, 'x', big.size);
    queue.Push("start\n");
    for (auto _ : Range(3))
        queue.Push(big);
    auto const full = queue.Take();
    CHECK_EQ(full.messages.size, big.size + 6);
    CHECK(StartsWithSpan(full.messages, "start\n"_s));
    CHECK_EQ(full.num_dropped, 2u);
    CHECK_EQ(queue.Take().num_dropped, 0u);

    return k_success;
}

TEST_CASE(TestLogFilename) {
    DateAndTime const time {
        .year = 2027,
        .months_since_jan = 0,
        .day_of_month = 2,
        .hour = 3,
        .minute = 4,
        .second = 5,
    };
    CHECK_EQ(LogFilename(time, 7), "2027-01-02_03-04-05_7.log"_s);
    auto const longest = LogFilename(time, LargestRepresentableValue<u32>());
    CHECK(StartsWithSpan(longest.Items(), "2027-01-02_03-04-05_"_s));
    CHECK(EndsWithSpan(longest.Items(), ".log"_s));
    return k_success;
}

TEST_CASE(TestLogLine) {
    auto const log_line = [&]() -> String {
        AllocatingWriter writer {tester.scratch_arena};
        MUST(WriteLogLine(writer.writer,
                          ModuleName::Gui,
                          LogLevel::Info,
                          [](Writer& message_writer) { return message_writer.WriteChars("message"); },
                          {.instance = true, .newline = false}));
        return tester.scratch_arena.Clone(writer.WrittenString());
    };

    CHECK_EQ(log_line(), "[gui info] message"_s);
    {
        ScopedLogInstance const outer {3};
        CHECK_EQ(log_line(), "[gui info #3] message"_s);
        {
            // A host can call into one instance from inside a call to another.
            ScopedLogInstance const inner {12};
            CHECK_EQ(log_line(), "[gui info #12] message"_s);
        }
        CHECK_EQ(log_line(), "[gui info #3] message"_s);
    }
    CHECK_EQ(log_line(), "[gui info] message"_s);
    return k_success;
}

TEST_CASE(TestLogRingBuffer) {
    LogRingBuffer ring;
    LogRingBuffer::Snapshot snapshot;
    usize count = 0;
    usize pos = 0;

    SUBCASE("basics") {
        snapshot = ring.TakeSnapshot();
        CHECK_EQ(snapshot.buffer.size, 0u);

        ring.Write("hello");
        snapshot = ring.TakeSnapshot();
        count = 0;
        pos = 0;
        while (true) {
            auto const message = snapshot.Next(pos);
            if (!message) break;
            CHECK_EQ(message->message, "hello"_s);
            ++count;
        }
        CHECK_EQ(count, 1u);

        ring.Reset();
        snapshot = ring.TakeSnapshot();
        CHECK_EQ(snapshot.buffer.size, 0u);

        ring.Write("world");
        snapshot = ring.TakeSnapshot();
        count = 0;
        pos = 0;
        while (true) {
            auto const message = snapshot.Next(pos);
            if (!message) break;
            CHECK_EQ(message->message, "world"_s);
            ++count;
        }
        CHECK_EQ(count, 1u);

        ring.Write("hello");
        count = 0;
        pos = 0;
        snapshot = ring.TakeSnapshot();
        while (true) {
            auto const message = snapshot.Next(pos);
            if (!message) break;
            switch (count) {
                case 0: CHECK_EQ(message->message, "world"_s); break;
                case 1: CHECK_EQ(message->message, "hello"_s); break;
                default: CHECK(false);
            }
            ++count;
        }
        CHECK_EQ(count, 2u);
    }

    SUBCASE("wrap") {
        for (auto _ : Range(1000))
            ring.Write("abcdefghijklmnopqrstuvwxyz");
        snapshot = ring.TakeSnapshot();
        while (true) {
            auto const message = snapshot.Next(pos);
            if (!message) break;
            CHECK_EQ(message->message, "abcdefghijklmnopqrstuvwxyz"_s);
        }
    }

    SUBCASE("snapshot when the indexes have wrapped") {
        // Enough to take the u16 write index just past its limit while the read index is still below it.
        constexpr String k_message = "abcdefghijklmnopqrstuvwxyz";
        for (auto _ : Range(2000))
            ring.Write(k_message);
        REQUIRE(ring.write < ring.read);
        snapshot = ring.TakeSnapshot();
        while (auto const message = snapshot.Next(pos)) {
            CHECK_EQ(message->message, k_message);
            ++count;
        }
        CHECK_EQ(count, LogRingBuffer::k_buffer_size / (k_message.size + 1 + sizeof(u64)));
    }

    SUBCASE("try take snapshot") {
        ring.Write("hello");

        ring.mutex.Lock();
        CHECK(!ring.TryTakeSnapshot(snapshot));
        ring.mutex.Unlock();

        REQUIRE(ring.TryTakeSnapshot(snapshot));
        auto const message = snapshot.Next(pos);
        REQUIRE(message.HasValue());
        CHECK_EQ(message->message, "hello"_s);
        CHECK(!snapshot.Next(pos));
    }

    SUBCASE("corrupted indexes give an empty snapshot") {
        ring.Write("hello");
        ring.write = LogRingBuffer::k_buffer_size * 2;
        REQUIRE(ring.TryTakeSnapshot(snapshot));
        CHECK_EQ(snapshot.buffer.size, 0u);
    }

    SUBCASE("randomly add strings") {
        u64 seed = RandomSeed();
        for (auto _ : Range(1000)) {
            BoundedString<32> string;
            string.size = RandomIntInRange<u32>(seed, 1, string.Capacity() - 1);
            for (auto& c : string)
                c = RandomIntInRange<char>(seed, 'a', 'z');
            ring.Write(string);
        }
        snapshot = ring.TakeSnapshot();
    }

    SUBCASE("add too long string") {
        auto const str = tester.arena.Alloc<char>(LogRingBuffer::k_max_message_size + 1);
        FillMemory(str.data, 'a', str.size);
        ring.Write({str.data, str.size});
        snapshot = ring.TakeSnapshot();
        while (true) {
            auto const message = snapshot.Next(pos);
            if (!message) break;
            CHECK_EQ(message->message.size, LogRingBuffer::k_max_message_size);
        }
    }

    return k_success;
}

TEST_REGISTRATION(RegisterLoggerTests) {
    REGISTER_TEST(TestLogFileQueue);
    REGISTER_TEST(TestLogFilename);
    REGISTER_TEST(TestLogLine);
    REGISTER_TEST(TestLogRingBuffer);
}
