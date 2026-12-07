// Copyright 2025-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "global.hpp"

#include <signal.h>
#include <stdlib.h>
#include <valgrind/valgrind.h>

#include "tests/framework.hpp"
#include "utils/debug_info/debug_info.h"

#include "error_reporting.hpp"

static void StartupTracy() {
#ifdef TRACY_ENABLE
    ___tracy_startup_profiler();
#endif
}

static void ShutdownTracy() {
#ifdef TRACY_ENABLE
    ___tracy_shutdown_profiler();
#endif
}

static u32 g_tracy_init = 0;

Atomic<PluginHost> g_plugin_host {PluginHost::Unknown};

static Atomic<PanicResponse> g_panic_response {PanicResponse::Quarantine};

// If another exception handler resumes execution without fixing the cause, the same instruction faults again
// and again. We've seen hundreds of identical reports from a single process this way. Different crashes, or a
// chain of them, are still valuable so we only skip ones we've already reported.
static Atomic<u64> g_reported_crash_hashes[32] {};

static u64 CrashHash(String crash_message, Span<uintptr const> stacktrace) {
    auto hash = HashInit();
    HashUpdate(hash, crash_message);
    HashUpdate(hash, stacktrace);
    if (hash == 0) hash = 1; // 0 marks an empty slot
    return hash;
}

// Returns false if the crash was already reported, or if we've already reported so many different crashes
// that the table is full.
static bool ClaimFirstReportOfCrash(Span<Atomic<u64>> reported_hashes, u64 hash) {
    ASSERT(hash != 0);
    for (auto& slot : reported_hashes) {
        u64 expected = 0;
        if (slot.CompareExchangeStrong(expected,
                                       hash,
                                       RmwMemoryOrder::AcquireRelease,
                                       LoadMemoryOrder::Acquire))
            return true;
        if (expected == hash) return false;
    }
    return false;
}

PanicResponse GetPanicResponse() { return g_panic_response.Load(LoadMemoryOrder::Acquire); }
void SetPanicResponse(PanicResponse response) { g_panic_response.Store(response, StoreMemoryOrder::Release); }

void GlobalInit(GlobalInitOptions options) {
    if constexpr (k_running_with_thread_sanitizer) {
        // Very unstable to run Valgrind with ThreadSanitizer.
        if (RUNNING_ON_VALGRIND) __builtin_abort();
    }

    if (g_tracy_init++ == 0) StartupTracy();

    if (options.set_main_thread) SetThreadName("main", FinalBinaryIsPlugin());

    g_panic_response.Store(options.panic_response, StoreMemoryOrder::Release);

    SetPanicHook([](char const* message_c_str, SourceLocation loc, uintptr loc_pc) {
        // We don't have to be signal-safe here.

        ArenaAllocatorWithInlineStorage<2000> arena {PageAllocator::Instance()};

        auto const stacktrace = CurrentStacktrace(ProgramCounter {loc_pc});
        auto const thread_id = CurrentThreadId();

        // Step 1: log the error for easier local debugging.
        Log(ModuleName::ErrorReporting, LogLevel::Error, [&](Writer& writer) -> ErrorCodeOr<void> {
            TRY(fmt::FormatToWriter(writer,
                                    "[panic] ({}) {} (address: 0x{x}, thread: {})\n",
                                    ToString(g_final_binary_type),
                                    FromNullTerminated(message_c_str),
                                    loc_pc,
                                    thread_id));
            auto _ = FrameInfo::FromSourceLocation(loc, loc_pc, IsAddressInCurrentModule(loc_pc))
                         .Write(0, writer, {});
            if (stacktrace) {
                auto stack = stacktrace->Items();
                if (stack[0] == loc_pc) stack.RemovePrefix(1);
                TRY(WriteStacktrace(stack,
                                    writer,
                                    {
                                        .ansi_colours = false,
                                        .demangle = true,
                                    }));
            }
            return k_success;
        });

        if constexpr (!PRODUCTION_BUILD)
            if (IsRunningUnderDebugger()) __builtin_debugtrap();

        if (g_panic_response.Load(LoadMemoryOrder::Acquire) == PanicResponse::Abort) __builtin_abort();

        // Step 2: send an error report to Sentry.
        {
            auto const thread_name = ThreadName(false);
            sentry::SentryOrFallback sentry {};
            DynamicArray<char> response {arena};
            auto response_writer = dyn::WriterFor(response);
            TRY_OR(sentry::SubmitCrash(*sentry,
                                       stacktrace,
                                       sentry::ErrorEvent::Thread {
                                           .id = thread_id,
                                           .is_main = g_is_logical_main_thread != 0,
                                           .name = thread_name.Transform([](String s) { return s; }),
                                       },
                                       sentry::ErrorEvent::Exception {
                                           .type = "Panic",
                                           .value = FromNullTerminated(message_c_str),
                                       },
                                       "",
                                       arena,
                                       {
                                           .write_to_file_if_needed = true,
                                           .response = &response_writer,
                                           .request_options =
                                               {
                                                   .timeout_seconds = 3,
                                               },
                                       }),
                   {
                       LogError(ModuleName::ErrorReporting,
                                "Failed to submit panic to Sentry: {}, {}",
                                error,
                                response);
                   });
        }
    });

    if (options.init_stacktraces) {
        if (auto const err = InitStacktraceState())
            LogWarning(ModuleName::Global, "Failed to initialize stacktrace state: {}", *err);
    }

    InitLogger({});

    InitLogFolderIfNeeded();

    // after tracy
    BeginCrashDetection([](String crash_message, StacktraceStack const& stacktrace) {
        // This function is async-signal-safe.

        // We might be running as a shared library and the crash could have occurred in a callstack
        // completely unrelated to us. We don't want to write a crash report in that case.
        if (HasAddressesInCurrentModule(stacktrace) == InSelfModule::No) return;

        if (!ClaimFirstReportOfCrash(g_reported_crash_hashes, CrashHash(crash_message, stacktrace))) return;

        if (!PRODUCTION_BUILD && IsRunningUnderDebugger()) __builtin_debugtrap();

        FixedSizeAllocator<4000> allocator {nullptr};

        auto const thread_id = CurrentThreadId();

        // Step 1: dump info to stderr. This is useful for debugging: either us as developers, host
        // developers, or if this code is running in a CLI - the user.
        {
            auto buffered_writer = BufferedWriter<1000> {StdWriter(StdStream::Err)};
            auto writer = buffered_writer.Writer();
            DEFER { buffered_writer.FlushReset(); };

            auto _ = fmt::FormatToWriter(writer,
                                         "\n" ANSI_COLOUR_SET_FOREGROUND_RED
                                         "[crash] ({}) {} (thread: {})" ANSI_COLOUR_RESET "\n",
                                         ToString(g_final_binary_type),
                                         crash_message,
                                         thread_id);
            auto _ = WriteStacktrace(stacktrace,
                                     writer,
                                     {
                                         .ansi_colours = true,
                                         .demangle = IS_WINDOWS,
                                     });
            auto _ = writer.WriteChar('\n');
        }

        // Step 2: write a crash report to a file in the Sentry format.
        {
            auto const log_folder = LogFolder();
            if (!log_folder) {
                auto _ = StdPrint(StdStream::Err, "Log folder is not set, cannot write crash report\n");
                return;
            }

            sentry::SentryOrFallback sentry {};
            auto _ = sentry::WriteCrashToFile(*sentry,
                                              stacktrace,
                                              sentry::ErrorEvent::Thread {
                                                  .id = thread_id,
                                              },
                                              sentry::ErrorEvent::Exception {
                                                  .type = "Crash",
                                                  .value = crash_message,
                                              },
                                              *log_folder,
                                              "",
                                              allocator);
        }
    });

    if (options.init_error_reporting) InitBackgroundErrorReporting({});
}

void GlobalDeinit(GlobalShutdownOptions options) {
    if (options.shutdown_error_reporting) ShutdownBackgroundErrorReporting();

    EndCrashDetection(); // before tracy

    if (options.shutdown_stacktraces) ShutdownStacktraceState();

    ShutdownLogger();

    ASSERT(g_tracy_init);
    if (--g_tracy_init == 0) ShutdownTracy();
}

TEST_CASE(TestClaimFirstReportOfCrash) {
    Atomic<u64> reported_hashes[3] {};

    uintptr const stack_a[] = {0x1000, 0x2000};
    uintptr const stack_b[] = {0x1000, 0x3000};
    auto const hash_a = CrashHash("access violation", stack_a);
    auto const hash_b = CrashHash("access violation", stack_b);
    auto const hash_c = CrashHash("divide by zero", stack_a);
    CHECK_NEQ(hash_a, hash_b);
    CHECK_NEQ(hash_a, hash_c);

    CHECK(ClaimFirstReportOfCrash(reported_hashes, hash_a));
    for (auto _ : Range(100))
        CHECK(!ClaimFirstReportOfCrash(reported_hashes, hash_a));

    CHECK(ClaimFirstReportOfCrash(reported_hashes, hash_b));
    CHECK(ClaimFirstReportOfCrash(reported_hashes, hash_c));
    CHECK(!ClaimFirstReportOfCrash(reported_hashes, hash_b));

    // Table is full.
    CHECK(!ClaimFirstReportOfCrash(reported_hashes, CrashHash("other", stack_a)));
    return k_success;
}

TEST_REGISTRATION(RegisterGlobalTests) { REGISTER_TEST(TestClaimFirstReportOfCrash); }
