// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "base/foundation/foundation.hpp"
#include "base/os/threading.hpp"

// About logging:
// - Debug logs are for debugging on a developer's machine. Use them however you want. They are off by default
//   in production builds.
// - All other log types are for production use. We have a strict policy: log about the state of the program,
//   and only ever non-personal external state. For example, never log a filepath. It could contain a
//   username. On the other hand, information about the CPU is fine because it's not personal.

enum class LogLevel : u8 { Debug, Info, Warning, Error };

struct WriteLogLineOptions {
    bool ansi_colors = false;
    bool no_info_prefix = false;
    bool timestamp = false;
    bool thread = false;
    bool instance = false;
    bool newline = true;
};

struct LogRingBuffer {
    static constexpr usize k_buffer_size = 1 << 13; // must be a power of 2
    static constexpr usize k_max_message_size = LargestRepresentableValue<u8>();

    struct Message {
        u64 seconds_since_epoch {};
        String message;
    };

    struct Snapshot {
        Optional<Message> Next(usize& pos) const;
        BoundedArray<u8, k_buffer_size> buffer;
    };

    void Write(String message);
    void Reset();
    [[nodiscard]] Snapshot TakeSnapshot();

    // Signal-safe. Gives up if the buffer stays locked, since it could be our own thread that was interrupted
    // while holding the lock.
    [[nodiscard]] bool TryTakeSnapshot(Snapshot& out);

    Array<u8, k_buffer_size> buffer;
    MutexThin mutex {};
    u16 write {};
    u16 read {};
};

enum class ModuleName : u8 {
    Global,
    Main,
    Package,
    Gui,
    ErrorReporting,
    Filesystem,
    SampleLibrary,
    Clap,
    SampleLibraryServer,
    Preferences,
    Standalone,
    PresetServer,
    PersistentStore,
    DropHandlers,
};

// Plain text so that logs are easy to search.
constexpr String ModuleNameString(ModuleName module_name) {
    switch (module_name) {
        case ModuleName::Global: return "global"_s;
        case ModuleName::Main: return "main"_s;
        case ModuleName::Package: return "package"_s;
        case ModuleName::Gui: return "gui"_s;
        case ModuleName::ErrorReporting: return "error-reporting"_s;
        case ModuleName::Filesystem: return "filesystem"_s;
        case ModuleName::SampleLibrary: return "library"_s;
        case ModuleName::Clap: return "clap"_s;
        case ModuleName::SampleLibraryServer: return "library-server"_s;
        case ModuleName::Preferences: return "preferences"_s;
        case ModuleName::Standalone: return "standalone"_s;
        case ModuleName::PresetServer: return "preset-server"_s;
        case ModuleName::PersistentStore: return "persistent-store"_s;
        case ModuleName::DropHandlers: return "drop-handlers"_s;
    }
}

using MessageWriteFunction = FunctionRef<ErrorCodeOr<void>(Writer&)>;

ErrorCodeOr<void> WriteLogLine(Writer& writer,
                               ModuleName module_name,
                               LogLevel level,
                               MessageWriteFunction write_message,
                               WriteLogLineOptions options);

struct LogConfig {
    LogLevel min_level_allowed = PRODUCTION_BUILD ? LogLevel::Info : LogLevel::Debug;

    // Logging only adds to a buffer in memory, and WriteQueuedLogMessages() does the file writing. When
    // developing, we write each message straight away so that nothing is missing after a crash.
    bool queue_file_messages = PRODUCTION_BUILD;
};

ErrorCodeOr<void> CleanupOldLogFilesIfNeeded(Arena& scratch_arena);

// Messages go to a file in LogFolder(), and to stderr too unless it's a production build. Info and above also
// go to a small in-memory buffer that's included in Sentry reports.
//
// IMPORTANT: never log file paths or anything that could be deemed personal information at info or above.
// Recent log files are also sent along with user feedback, without their debug messages.
//
// IMPORTANT: never log regularly from the audio thread: this locks, and writes to a file when developing.

void Log(ModuleName module_name, LogLevel level, FunctionRef<ErrorCodeOr<void>(Writer&)> write_message);

void LogErased(ModuleName module_name, LogLevel level, String format, Span<FormatArg const> args);

template <typename... Args>
void Log(ModuleName module_name, LogLevel level, String format, Args const&... args) {
    LogErased(module_name, level, format, ERASED_FORMAT_ARGS(args));
}

// thread-safe, not signal-safe
// Returns log message strings in the order they were written.
LogRingBuffer::Snapshot GetLatestLogMessages();

// thread-safe, signal-safe
[[nodiscard]] bool TryGetLatestLogMessages(LogRingBuffer::Snapshot& out);

// Marks every message that this thread logs during the scope as coming from the given plugin instance.
// Without one, messages are from code that's shared by all instances.
struct ScopedLogInstance {
    explicit ScopedLogInstance(u16 instance_index);
    ~ScopedLogInstance();
    NON_COPYABLE_AND_MOVEABLE(ScopedLogInstance);

    Optional<u16> const previous;
};

// The FLOE_LOG_LEVEL environment variable overrides the config's level. It works in production builds too,
// and is the only way to set the level when Floe is a plugin.
void InitLogger(LogConfig);
void ShutdownLogger();

struct WriteQueuedLogMessagesOptions {
    bool close_file = false; // Messages after this go to a new file.
};

// Call regularly from a background thread. Doesn't touch the filesystem if nothing has been logged. Does
// nothing if LogConfig::queue_file_messages is false.
void WriteQueuedLogMessages(WriteQueuedLogMessagesOptions options = {});

// Set once at startup before spawning threads.
void SetLogLevel(LogLevel level);
LogLevel GetLogLevel();

constexpr Optional<LogLevel> ParseLogLevelName(String name) {
    if (IsEqualToCaseInsensitiveAscii(name, "debug"_s)) return LogLevel::Debug;
    if (IsEqualToCaseInsensitiveAscii(name, "info"_s)) return LogLevel::Info;
    if (IsEqualToCaseInsensitiveAscii(name, "warning"_s)) return LogLevel::Warning;
    if (IsEqualToCaseInsensitiveAscii(name, "error"_s)) return LogLevel::Error;
    return k_nullopt;
}

void Trace(ModuleName module_name, String message = {}, SourceLocation loc = SourceLocation::Current());

// A macro unfortunately seems the best way to avoid repeating the same code while keep template
// instantiations low (needed for fast compile times)
#define DECLARE_LOG_FUNCTION(level)                                                                          \
    template <typename... Args>                                                                              \
    void Log##level(ModuleName module_name, String format, Args const&... args) {                            \
        if constexpr (sizeof...(args) == 0) {                                                                \
            Log(module_name, LogLevel::level, [&](Writer& writer) { return writer.WriteChars(format); });    \
        } else {                                                                                             \
            LogErased(module_name, LogLevel::level, format, ERASED_FORMAT_ARGS(args));                       \
        }                                                                                                    \
    }

DECLARE_LOG_FUNCTION(Debug)
DECLARE_LOG_FUNCTION(Info)
DECLARE_LOG_FUNCTION(Error)
DECLARE_LOG_FUNCTION(Warning)

#define DBG_PRINT_EXPR(x)     LogDebug({}, "{}: {} = {}", __FUNCTION__, #x, x)
#define DBG_PRINT_EXPR2(x, y) LogDebug({}, "{}: {} = {}, {} = {}", __FUNCTION__, #x, x, #y, y)
#define DBG_PRINT_EXPR3(x, y, z)                                                                             \
    LogDebug({}, "{}: {} = {}, {} = {}, {} = {}", __FUNCTION__, #x, x, #y, y, #z, z)
#define DBG_PRINT_STRUCT(x) LogDebug({}, "{}: {} = {}", __FUNCTION__, #x, DumpStruct(x))
