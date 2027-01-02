// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "base/cli/cli_arg_parse.hpp"
#include "base/diagnostics/tracy_wrapped.hpp"
#include "base/foundation/foundation.hpp"
#include "base/os/threading.hpp"
#include "base/testing/test_framework.hpp"

#include "shared/app/global.hpp"

#if defined(__linux__) && __has_feature(thread_sanitizer)
// Without this, TSan initialises lazily on its first intercepted call, which is too late when a shared
// library constructor (libX11's) calls malloc during dynamic-loader startup: the test exe segfaults before
// main.
// NOLINTNEXTLINE(readability-identifier-naming, bugprone-reserved-identifier)
extern "C" void __tsan_init();
__attribute__((section(".preinit_array"), used)) static void (*g_tsan_preinit)() = __tsan_init;
#endif

#define TEST_REGISTER_FUNCTIONS                                                                              \
    X(RegisterAlgorithmTests)                                                                                \
    X(RegisterAllocatorTests)                                                                                \
    X(RegisterAppWindowSizeTests)                                                                            \
    X(RegisterArpeggiatorTests)                                                                              \
    X(RegisterArrayListTests)                                                                                \
    X(RegisterAssertFTests)                                                                                  \
    X(RegisterAtomicQueueTests)                                                                              \
    X(RegisterAtomicRefListTests)                                                                            \
    X(RegisterAtomicSwapBufferTests)                                                                         \
    X(RegisterAudioFileTests)                                                                                \
    X(RegisterAudioUtilsTests)                                                                               \
    X(RegisterAutosaveTests)                                                                                 \
    X(RegisterBandlimitedOscillatorTests)                                                                    \
    X(RegisterBitCrushTests)                                                                                 \
    X(RegisterBitsetTests)                                                                                   \
    X(RegisterBoundedListTests)                                                                              \
    X(RegisterBrowsePlaceTests)                                                                              \
    X(RegisterChecksumFileTests)                                                                             \
    X(RegisterCircularBufferTests)                                                                           \
    X(RegisterCliArgParseTests)                                                                              \
    X(RegisterCompressorTests)                                                                               \
    X(RegisterDebugTests)                                                                                    \
    X(RegisterDefaultPresetTests)                                                                            \
    X(RegisterDistortionTests)                                                                               \
    X(RegisterDropHandlerTests)                                                                              \
    X(RegisterDroppedFilesTests)                                                                             \
    X(RegisterUndoHistoryTests)                                                                              \
    X(RegisterEncryptedPackageTests)                                                                         \
    X(RegisterEngineTests)                                                                                   \
    X(RegisterErrorCodeTests)                                                                                \
    X(RegisterErrorNotificationsTests)                                                                       \
    X(RegisterFavouriteItemsTests)                                                                           \
    X(RegisterFilesystemTests)                                                                               \
    X(RegisterBoundedStringTests)                                                                            \
    X(RegisterFolderNodeTests)                                                                               \
    X(RegisterFormatTests)                                                                                   \
    X(RegisterFunctionQueueTests)                                                                            \
    X(RegisterFunctionTests)                                                                                 \
    X(RegisterGeometryTests)                                                                                 \
    X(RegisterGlobalTests)                                                                                   \
    X(RegisterHashTableTests)                                                                                \
    X(RegisterGuiFrameTests)                                                                                 \
    X(RegisterGuiPrefsTests)                                                                                 \
    X(RegisterPreferenceDescriptorsTests)                                                                    \
    X(RegisterRememberedStateTests)                                                                          \
    X(RegisterHostingTests)                                                                                  \
    X(RegisterImageTests)                                                                                    \
    X(RegisterDrawListTests)                                                                                 \
    X(RegisterFontsTests)                                                                                    \
    X(RegisterImguiTests)                                                                                    \
    X(RegisterItemPreviewsTests)                                                                             \
    X(RegisterJsonReaderTests)                                                                               \
    X(RegisterJsonWriterTests)                                                                               \
    X(RegisterLayerProcessorTests)                                                                           \
    X(RegisterLayoutTests)                                                                                   \
    X(RegisterLfoTests)                                                                                      \
    X(RegisterLicenseTests)                                                                                  \
    X(RegisterLibraryTests)                                                                                  \
    X(RegisterLibraryDumpTests)                                                                              \
    X(RegisterLibraryLuaTests)                                                                               \
    X(RegisterLibraryMdataTests)                                                                             \
    X(RegisterLimiterTests)                                                                                  \
    X(RegisterLinkedListTests)                                                                               \
    X(RegisterLoggerTests)                                                                                   \
    X(RegisterLoudnessMeterTests)                                                                            \
    X(RegisterMacrosTests)                                                                                   \
    X(RegisterMathsTests)                                                                                    \
    X(RegisterMemoryTests)                                                                                   \
    X(RegisterMidiNoteStateTests)                                                                            \
    X(RegisterMiscTests)                                                                                     \
    X(RegisterNativeRendererTests)                                                                           \
    X(RegisterMpeTests)                                                                                      \
    X(RegisterOfflineRenderTests)                                                                            \
    X(RegisterOptionalTests)                                                                                 \
    X(RegisterOwnedSpanTests)                                                                                \
    X(RegisterPackageFormatTests)                                                                            \
    X(RegisterPackageInstallationTests)                                                                      \
    X(RegisterParamDescriptorTests)                                                                          \
    X(RegisterParamActivityTests)                                                                            \
    X(RegisterParamTests)                                                                                    \
    X(RegisterPathPoolTests)                                                                                 \
    X(RegisterPathTests)                                                                                     \
    X(RegisterPathsTests)                                                                                    \
    X(RegisterPeakMeterTests)                                                                                \
    X(RegisterPersistentStoreTests)                                                                          \
    X(RegisterPerformanceProfileTests)                                                                       \
    X(RegisterPreferencesTests)                                                                              \
    X(RegisterPresetBankInfoTests)                                                                           \
    X(RegisterPresetDescriptionTests)                                                                        \
    X(RegisterPresetLuaCodecTests)                                                                           \
    X(RegisterPresetRenderTests)                                                                             \
    X(RegisterPresetServerTests)                                                                             \
    X(RegisterResonatorTests)                                                                                \
    X(RegisterRenamePresetDialogTests)                                                                       \
    X(RegisterRandomTests)                                                                                   \
    X(RegisterSampleLibraryServerTests)                                                                      \
    X(RegisterScanFoldersTests)                                                                              \
    X(RegisterScopedFloatingPointEnvironmentTests)                                                           \
    X(RegisterSamplePreviewTests)                                                                            \
    X(RegisterSamplePlayheadTests)                                                                           \
    X(RegisterSentryTests)                                                                                   \
    X(RegisterLegacyParamLogicTests)                                                                         \
    X(RegisterSpectrumTests)                                                                                 \
    X(RegisterSavePresetPanelTests)                                                                          \
    X(RegisterSectionMenuTests)                                                                              \
    X(RegisterSectionPresetTests)                                                                            \
    X(RegisterStateCodingTests)                                                                              \
    X(RegisterStringTests)                                                                                   \
    X(RegisterTaggedUnionTests)                                                                              \
    X(RegisterTestFrameworkTests)                                                                            \
    X(RegisterThreadPoolTests)                                                                               \
    X(RegisterAsyncOperationTests)                                                                           \
    X(RegisterThreadingTests)                                                                                \
    X(RegisterTruePeakDetectorTests)                                                                         \
    X(RegisterVersionTests)                                                                                  \
    X(RegisterVoiceTests)                                                                                    \
    X(RegisterVolumeFadeTests)                                                                               \
    X(RegisterWaveformImagesTests)                                                                           \
    X(RegisterWebTests)                                                                                      \
    X(RegisterWriterTests)

#define WINDOWS_FP_TEST_REGISTER_FUNCTIONS X(RegisterWindowsSpecificTests)
#define LINUX_TEST_REGISTER_FUNCTIONS      X(RegisterX11WindowingTests)

// Declare the test functions
#define X(fn) void fn(tests::Tester&);
TEST_REGISTER_FUNCTIONS
#if _WIN32
WINDOWS_FP_TEST_REGISTER_FUNCTIONS
#endif
#if __linux__
LINUX_TEST_REGISTER_FUNCTIONS
#endif
#undef X

ErrorCodeOr<int> Main(ArgsCstr args) {
    GlobalInit({
        .init_error_reporting = false,
        .set_main_thread = true,
        .panic_response = PanicResponse::Abort,
    });
    DEFER { GlobalDeinit({.shutdown_error_reporting = false}); };

    ZoneScoped;

    tests::Tester tester;

    enum class CommandLineArgId : u8 {
        Filter,
        List,
        Repeats,
        JUnitXmlOutputPath,
        JsonOutputPath,
        GithubActionsAnnotationsOutputPath,
        TestFilesFolderPath,
        ClapPluginPath,
        AllowWindowsOnScreen,
        Count,
    };

    auto constexpr k_cli_arg_defs = MakeCommandLineArgDefs<CommandLineArgId>({
        {
            .id = (u32)CommandLineArgId::Filter,
            .key = "filter",
            .description =
                "Only run the tests whose name, or source file name, contains this text, ignoring case: '--filter=json' or '--filter=string.cpp'. With a '*' or '?' wildcard it must instead match the whole name exactly: '--filter=TestJson*'. Repeat the option to run more tests.",
            .value_type = "pattern",
            .required = false,
            .num_values = -1,
        },
        {
            .id = (u32)CommandLineArgId::List,
            .key = "list",
            .description = "List available tests and exit",
            .value_type = "flag",
            .required = false,
            .num_values = 0,
        },
        {
            .id = (u32)CommandLineArgId::Repeats,
            .key = "repeats",
            .description = "Number of times to repeat the tests",
            .value_type = "count",
            .required = false,
            .num_values = 1,
        },
        {
            .id = (u32)CommandLineArgId::JUnitXmlOutputPath,
            .key = "junit-xml-output-path",
            .description = "Path to write JUnit XML test results to",
            .value_type = "path",
            .required = false,
            .num_values = 1,
        },
        {
            .id = (u32)CommandLineArgId::JsonOutputPath,
            .key = "json-output-path",
            .description =
                "Path to write test results to as JSON, or '-' for stdout. It's a line for each test as it finishes, then a summary line.",
            .value_type = "path",
            .required = false,
            .num_values = 1,
        },
        {
            .id = (u32)CommandLineArgId::GithubActionsAnnotationsOutputPath,
            .key = "gha-annotations-output-path",
            .description = "Path to write GitHub Actions annotations to",
            .value_type = "path",
            .required = false,
            .num_values = 1,
        },
        {
            .id = (u32)CommandLineArgId::TestFilesFolderPath,
            .key = "test-files-folder-path",
            .description =
                "Path to the test_files folder. Alternatively set FLOE_TEST_FILES_FOLDER_PATH env var or let it be found by searching upwards from the exe.",
            .value_type = "path",
            .required = false,
            .num_values = 1,
        },
        {
            .id = (u32)CommandLineArgId::ClapPluginPath,
            .key = "clap-plugin-path",
            .description = "Path to the Floe CLAP plugin. Alternatively set FLOE_CLAP_PLUGIN_PATH env var.",
            .value_type = "path",
            .required = false,
            .num_values = 1,
        },
        {
            .id = (u32)CommandLineArgId::AllowWindowsOnScreen,
            .key = "allow-windows-on-screen",
            .description =
                "Also run the tests that open real windows. They're skipped by default because they get in the way of whoever is using the computer, and need a working display and graphics driver.",
            .value_type = "flag",
            .required = false,
            .num_values = 0,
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

    tester.log.max_level_allowed = GetLogLevel();

    if (auto const repeats =
            TRY(IntArgValue(cli_args[ToInt(CommandLineArgId::Repeats)], 1, LargestRepresentableValue<u16>())))
        tester.repeat_tests = (u16)*repeats;

    // Register the test functions
#define X(fn) fn(tester);
    TEST_REGISTER_FUNCTIONS
#if _WIN32
    WINDOWS_FP_TEST_REGISTER_FUNCTIONS
#endif
#if __linux__
    LINUX_TEST_REGISTER_FUNCTIONS
#endif
#undef X

    if (cli_args[ToInt(CommandLineArgId::List)].was_provided) {
        auto const filter_patterns = cli_args[ToInt(CommandLineArgId::Filter)].values;
        if (!tests::CheckFiltersMatchTests(tester, filter_patterns)) return 1;
        for (auto const& test_case : tester.test_cases)
            if (tests::TestMatchesFilters(test_case, filter_patterns))
                StdPrintF(StdStream::Out, "{}\n", test_case.title);
        return 0;
    }

    return RunAllTests(
        tester,
        {
            .filter_patterns = cli_args[ToInt(CommandLineArgId::Filter)].values,
            .junit_xml_output_path = cli_args[ToInt(CommandLineArgId::JUnitXmlOutputPath)].Value(),
            .json_output_path = cli_args[ToInt(CommandLineArgId::JsonOutputPath)].Value(),
            .gha_annotations_output_path =
                cli_args[ToInt(CommandLineArgId::GithubActionsAnnotationsOutputPath)].Value(),
            .test_files_folder = cli_args[ToInt(CommandLineArgId::TestFilesFolderPath)].Value(),
            .clap_plugin_path = cli_args[ToInt(CommandLineArgId::ClapPluginPath)].Value(),
            .allow_windows_on_screen = cli_args[ToInt(CommandLineArgId::AllowWindowsOnScreen)].was_provided,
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
