// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "base/cli/cli_arg_parse.hpp"
#include "base/foundation/foundation.hpp"
#include "base/os/threading.hpp"
#include "base/testing/benchmark_framework.hpp"

#include "shared/app/global.hpp"

// X-macro list of benchmark registration functions.
#define BENCHMARK_REGISTER_FUNCTIONS                                                                         \
    X(RegisterAllocatorBenchmarks)                                                                           \
    X(RegisterAudioFileBenchmarks)                                                                           \
    X(RegisterBandlimitedOscillatorBenchmarks)                                                               \
    X(RegisterFormatBenchmarks)                                                                              \
    X(RegisterResonatorBenchmarks)                                                                           \
    X(RegisterSampleProcessingBenchmarks)                                                                    \
    X(RegisterLayoutBenchmarks)                                                                              \
    X(RegisterDrawListBenchmarks)                                                                            \
    X(RegisterFontsBenchmarks)                                                                               \
    X(RegisterGuiStateBenchmarks) X(RegisterDistortionBenchmarks) X(RegisterPluginProcessingBenchmarks)

// Declare the registration functions.
#define X(fn) void fn(benchmarks::Benchmarker&);
BENCHMARK_REGISTER_FUNCTIONS
#undef X

ErrorCodeOr<int> Main(ArgsCstr args) {
    GlobalInit({
        .init_error_reporting = false,
        .set_main_thread = true,
        // Benchmarks are timed as whole processes, so startup cost would distort every result.
        .init_stacktraces = false,
        .panic_response = PanicResponse::Abort,
    });
    DEFER { GlobalDeinit({.shutdown_error_reporting = false, .shutdown_stacktraces = false}); };

    benchmarks::Benchmarker benchmarker;

    enum class CommandLineArgId : u8 {
        Filter,
        List,
        Arg,
        Count,
    };

    auto constexpr k_cli_arg_defs = MakeCommandLineArgDefs<CommandLineArgId>({
        {
            .id = (u32)CommandLineArgId::Filter,
            .key = "filter",
            .description =
                "Only run the benchmarks whose name contains this text, ignoring case. With a '*' or '?' wildcard it must instead match the whole name exactly. Repeat the option to run more benchmarks.",
            .value_type = "pattern",
            .required = false,
            .num_values = -1,
        },
        {
            .id = (u32)CommandLineArgId::List,
            .key = "list",
            .description = "List available benchmarks and exit",
            .value_type = "flag",
            .required = false,
            .num_values = 0,
        },
        {
            .id = (u32)CommandLineArgId::Arg,
            .key = "arg",
            .description =
                "Values passed to the benchmark; their meaning depends on the benchmark. Takes every value that follows it, so give it last",
            .value_type = "value",
            .required = false,
            .num_values = -1,
        },
    });

    ArenaStartingFixed<1000> arena {PageAllocator::Instance()};
    auto const cli_args = TRY(ParseCommandLineArgsStandard(arena,
                                                           args,
                                                           k_cli_arg_defs,
                                                           {
                                                               .handle_help_option = true,
                                                               .print_usage_on_error = true,
                                                               .version = FLOE_VERSION_STRING,
                                                           }))
                              .args;

    // Register the benchmark functions.
#define X(fn) fn(benchmarker);
    BENCHMARK_REGISTER_FUNCTIONS
#undef X

    return benchmarks::RunBenchmarks(benchmarker,
                                     {
                                         .filter_patterns = cli_args[ToInt(CommandLineArgId::Filter)].values,
                                         .args = cli_args[ToInt(CommandLineArgId::Arg)].values,
                                         .list_only = cli_args[ToInt(CommandLineArgId::List)].was_provided,
                                     });
}

int main(int argc, char** argv) {
    auto _ = EnterLogicalMainThread();
    auto const result = Main({argc, argv});
    if (result.HasError()) {
        StdPrintF(StdStream::Err, "Error: {}", result.Error());
        return 1;
    }
    return result.Value();
}
