// Copyright 2018-2025 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "test_framework.hpp"

#include <valgrind/valgrind.h>

#include "base/diagnostics/debug.hpp"
#include "base/foundation/memory/allocators.hpp"
#include "base/foundation/utils/format.hpp"
#include "base/json/json_writer.hpp"
#include "base/os/filesystem.hpp"
#include "base/os/misc.hpp"

namespace tests {

struct TestFailed {};

void RegisterTest(Tester& tester, TestFunction f, String title, String file) {
    Append(tester.test_cases, tester.arena, TestCase {.f = f, .title = title, .file = file});
}

static bool TestMatchesFilter(TestCase const& test_case, String pattern) {
    return MatchNameFilter(pattern, test_case.title) ||
           MatchNameFilter(pattern, path::Filename(test_case.file));
}

bool TestMatchesFilters(TestCase const& test_case, Span<String const> filter_patterns) {
    if (!filter_patterns.size) return true;
    for (auto const& pattern : filter_patterns)
        if (TestMatchesFilter(test_case, pattern)) return true;
    return false;
}

static usize LongestCommonSubstringSize(String a, String b) {
    usize longest = 0;
    for (auto const a_start : Range(a.size)) {
        for (auto const b_start : Range(b.size)) {
            usize size = 0;
            while (a_start + size < a.size && b_start + size < b.size &&
                   ToLowercaseAscii(a[a_start + size]) == ToLowercaseAscii(b[b_start + size]))
                ++size;
            longest = Max(longest, size);
        }
    }
    return longest;
}

// Names sharing a long run of characters with the filter, which catches most typos.
static void PrintSimilarTestNames(Tester const& tester, String pattern) {
    constexpr usize k_min_shared_chars = 5;
    constexpr usize k_max_names = 5;

    usize most_shared_chars = 0;
    for (auto const& test_case : tester.test_cases)
        most_shared_chars = Max(most_shared_chars, LongestCommonSubstringSize(pattern, test_case.title));
    if (most_shared_chars < k_min_shared_chars || most_shared_chars * 2 < pattern.size) return;

    usize num_printed = 0;
    for (auto const& test_case : tester.test_cases) {
        if (LongestCommonSubstringSize(pattern, test_case.title) != most_shared_chars) continue;
        StdPrintF(StdStream::Err, "{}{}", num_printed ? ", "_s : "Similar: "_s, test_case.title);
        if (++num_printed == k_max_names) break;
    }
    StdPrintF(StdStream::Err, "\n");
}

bool CheckFiltersMatchTests(Tester const& tester, Span<String const> filter_patterns) {
    for (auto const& pattern : filter_patterns) {
        auto const matches = [&](TestCase const& test_case) { return TestMatchesFilter(test_case, pattern); };
        if (FindIf(tester.test_cases, matches)) continue;

        StdPrintF(StdStream::Err, "Error: no tests match --filter '{}'\n", pattern);
        PrintSimilarTestNames(tester, pattern);
        StdPrintF(StdStream::Err, "Use --list to see the names of all the tests.\n");
        return false;
    }
    return true;
}

String TempFolder(Tester& tester) {
    if (!tester.temp_folder) {
        Array<u8, Kb(4)> buffer;
        auto error_log = StdWriter(StdStream::Err, buffer);
        DEFER { error_log.FlushOrDiscard(); };
        tester.temp_folder =
            KnownDirectoryWithSubdirectories(tester.arena,
                                             KnownDirectoryType::Temporary,
                                             Array {(String)UniqueFilename("Floe-", "", tester.random_seed)},
                                             k_nullopt,
                                             {
                                                 .create = true,
                                                 .error_log = &error_log,
                                             });
        auto _ = StdPrint(StdStream::Err,
                          Format(tester.scratch_arena, "Test output folder: {}\n", *tester.temp_folder));
    }
    return *tester.temp_folder;
}

static auto UniqueFilename(Tester& tester) { return ::UniqueFilename("tmp-", "", tester.random_seed); }

String TempFolderUnique(Tester& tester) {
    auto const folder = TempFolder(tester);
    auto const filename = UniqueFilename(tester);
    auto const path = path::Join(tester.scratch_arena, Array {folder, filename});
    auto const result =
        CreateDirectory(path, {.create_intermediate_directories = true, .fail_if_exists = true});
    CHECK(result.Succeeded());
    return path;
}

String TempFilename(Tester& tester) {
    auto const folder = TempFolderUnique(tester);
    auto const filename = UniqueFilename(tester);
    return path::Join(tester.scratch_arena, Array {folder, filename});
}

// A folder only counts as the test files folder if it has this subfolder, so an unrelated folder that happens
// to have the same name is never used.
constexpr auto k_test_files_marker_subdir = k_preset_test_files_subdir;

static bool IsTestFilesFolder(Tester& tester, String folder) {
    auto const marker = path::Join(tester.scratch_arena, Array {folder, k_test_files_marker_subdir});
    auto const type = GetFileType(marker);
    return type.HasValue() && type.Value() == FileType::Directory;
}

static Optional<String> SearchUpwardsFromExeForTestFilesFolder(Tester& tester) {
    auto const exe_path = CurrentBinaryPath(tester.scratch_arena);
    if (exe_path.HasError()) {
        tester.log.Error("failed to get the current exe path: {}", exe_path.Error());
        return k_nullopt;
    }

    auto const marker_subpath =
        path::Join(tester.scratch_arena, Array {"test_files"_s, k_test_files_marker_subdir});
    auto const marker = SearchForExistingFolderUpwards(exe_path.Value(), marker_subpath, tester.arena);
    if (!marker) return k_nullopt;
    return path::Directory(*marker);
}

String TestFilesFolder(Tester& tester) {
    if (!tester.test_files_folder) {
        Check(tester,
              false,
              "no test_files folder: pass --test-files-folder-path or set FLOE_TEST_FILES_FOLDER_PATH",
              FailureAction::FailAndExitTest);
        return "ERROR"_s;
    }
    return *tester.test_files_folder;
}

String HumanCheckableOutputFilesFolder(Tester& tester) {
    if (!tester.human_checkable_output_files_folder) {
        auto const output_dir = String(path::Join(
            tester.arena,
            Array {String(KnownDirectory(tester.arena, KnownDirectoryType::UserData, {.create = true})),
                   "Floe",
                   "Test-Output-Files"}));
        auto const outcome = CreateDirectory(output_dir, {.create_intermediate_directories = true});
        if (outcome.HasError()) {
            Check(tester, false, "failed to create output directory", FailureAction::FailAndExitTest);
            tester.human_checkable_output_files_folder = "ERROR";
        } else {
            tester.human_checkable_output_files_folder = output_dir;
        }
        tester.log.Info("Human checkable output files folder: {}",
                        *tester.human_checkable_output_files_folder);
    }
    return *tester.human_checkable_output_files_folder;
}

void* CreateOrFetchFixturePointer(Tester& tester,
                                  CreateFixturePointer create,
                                  DeleteFixturePointer delete_fixture) {
    if (!tester.fixture_pointer) {
        tester.fixture_pointer = create(tester.fixture_arena, tester);
        ASSERT(tester.fixture_pointer, "create function should return a fixture");
    }
    if (!tester.delete_fixture) tester.delete_fixture = delete_fixture;
    return tester.fixture_pointer;
}

struct TestResults {
    struct Case {
        enum class Result : u8 { Passed, Failed, Error };
        String name;
        String classname;
        String file;
        usize num_assertions;
        f64 time_seconds;
        String log_content;
        Span<TestFailure const> failures;
        Result result;
    };

    struct Suite {
        String name;
        usize num_tests;
        usize num_failures;
        usize num_errors;
        usize num_assertions;
        f64 time_seconds;
        DateAndTime timestamp;
        ArrayList<Case> test_cases;
    };

    Span<Suite> suites;
};

static String EscapeXmlAttribute(Arena& arena, String input) {
    AllocatingWriter result {arena};
    for (auto const& c : input) {
        auto const escaped = ({
            String e {&c, 1};
            switch (c) {
                case '<': e = "&lt;"_s; break;
                case '>': e = "&gt;"_s; break;
                case '&': e = "&amp;"_s; break;
                case '"': e = "&quot;"_s; break;
                case '\'': e = "&apos;"_s; break;
                default: break;
            }
            e;
        });
        result.Append(escaped);
    }
    return result.ToOwnedString();
}

static String StripAnsiCodes(Arena& arena, String input) {
    AllocatingWriter result {arena};
    for (usize i = 0; i < input.size; ++i) {
        if (input[i] == '\x1b' && i + 1 < input.size && input[i + 1] == '[') {
            // Skip ANSI escape sequence
            i += 2;
            while (i < input.size && input[i] != 'm')
                ++i;
        } else {
            result.AppendChar(input[i]);
        }
    }
    return result.ToOwnedString();
}

// A CDATA section can't contain "]]>", so it's split across 2 sections.
static ErrorCodeOr<void> WriteXmlCData(Writer& writer, String text) {
    constexpr auto k_cdata_end = "]]>"_s;
    TRY(writer.WriteChars("<![CDATA["));
    while (auto const end_index = FindSpan(text, k_cdata_end)) {
        TRY(writer.WriteChars(text.SubSpan(0, *end_index)));
        TRY(writer.WriteChars("]]]]><![CDATA[>"));
        text = text.SubSpan(*end_index + k_cdata_end.size);
    }
    TRY(writer.WriteChars(text));
    TRY(writer.WriteChars("]]>"));
    return k_success;
}

static String FailureKindName(TestFailure::Kind kind) {
    switch (kind) {
        case TestFailure::Kind::Check: return "check"_s;
        case TestFailure::Kind::Require: return "require"_s;
        case TestFailure::Kind::Warning: return "warning"_s;
        case TestFailure::Kind::ReturnedError: return "returned-error"_s;
        case TestFailure::Kind::Panic: return "panic"_s;
        case TestFailure::Kind::Exception: return "exception"_s;
    }
}

static TestResults::Case::Result ResultFromFailures(Span<TestFailure const> failures) {
    auto result = TestResults::Case::Result::Passed;
    for (auto const& failure : failures) {
        switch (failure.kind) {
            case TestFailure::Kind::Warning: break;
            case TestFailure::Kind::Check:
            case TestFailure::Kind::Require:
            case TestFailure::Kind::ReturnedError: result = TestResults::Case::Result::Failed; break;
            case TestFailure::Kind::Panic:
            case TestFailure::Kind::Exception: return TestResults::Case::Result::Error;
        }
    }
    return result;
}

static ErrorCodeOr<void> WriteFailureAsText(Writer& writer, TestFailure const& failure) {
    TRY(FormatToWriter(writer, "{}: {}\n", FailureKindName(failure.kind), failure.message));
    if (failure.line)
        TRY(FormatToWriter(writer, "  File      {}:{}\n", failure.file, failure.line));
    else
        TRY(FormatToWriter(writer, "  File      {}\n", failure.file));
    for (auto const& subcase : failure.subcases)
        TRY(FormatToWriter(writer, "  SUBCASE   {}\n", subcase));
    for (auto const& capture : failure.captures)
        TRY(FormatToWriter(writer, "  With {}\n", capture));
    return k_success;
}

static ErrorCodeOr<void>
WriteJUnitXmlTestCase(Arena& scratch_arena, Writer& writer, TestResults::Case const& test_case) {
    TRY(FormatToWriter(writer,
                       "    <testcase name=\"{}\" classname=\"{}\" file=\"{}\" "
                       "assertions=\"{}\" time=\"{.6}\"",
                       EscapeXmlAttribute(scratch_arena, test_case.name),
                       EscapeXmlAttribute(scratch_arena, test_case.classname),
                       EscapeXmlAttribute(scratch_arena, test_case.file),
                       test_case.num_assertions,
                       test_case.time_seconds));

    if (test_case.result == TestResults::Case::Result::Passed && !test_case.log_content.size)
        return writer.WriteChars(" />\n");

    TRY(writer.WriteChars(">\n"));

    // JUnit allows one failure or error per test case, so its attributes describe the first failure and its
    // text lists them all.
    auto const element_name = ({
        Optional<String> n {};
        switch (test_case.result) {
            case TestResults::Case::Result::Passed: break;
            case TestResults::Case::Result::Failed: n = "failure"_s; break;
            case TestResults::Case::Result::Error: n = "error"_s; break;
        }
        n;
    });
    if (element_name) {
        AllocatingWriter text {scratch_arena};
        TestFailure const* first_failure = nullptr;
        for (auto const& failure : test_case.failures) {
            if (failure.kind == TestFailure::Kind::Warning) continue;
            if (!first_failure) first_failure = &failure;
            TRY(WriteFailureAsText(text.writer, failure));
        }
        ASSERT(first_failure);

        TRY(FormatToWriter(writer,
                           "      <{} type=\"{}\" message=\"{}\">",
                           *element_name,
                           FailureKindName(first_failure->kind),
                           EscapeXmlAttribute(scratch_arena, first_failure->message)));
        TRY(WriteXmlCData(writer, text.WrittenString()));
        TRY(FormatToWriter(writer, "</{}>\n", *element_name));
    }

    if (test_case.log_content.size) {
        TRY(writer.WriteChars("      <system-err>"));
        TRY(WriteXmlCData(writer, StripAnsiCodes(scratch_arena, test_case.log_content)));
        TRY(writer.WriteChars("</system-err>\n"));
    }

    return writer.WriteChars("    </testcase>\n");
}

static ErrorCodeOr<void>
WriteJUnitXmlTestResults(Tester& tester, Writer& writer, TestResults const& results) {
    TRY(writer.WriteChars("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"));

    // Calculate totals across all suites
    usize total_tests = 0;
    usize total_failures = 0;
    usize total_errors = 0;
    usize total_assertions = 0;
    f64 total_time = 0;

    for (auto const& suite : results.suites) {
        total_tests += suite.num_tests;
        total_failures += suite.num_failures;
        total_errors += suite.num_errors;
        total_assertions += suite.num_assertions;
        total_time += suite.time_seconds;
    }

    auto const now = UtcTimeNow();

    // Write testsuites root element
    TRY(writer.WriteChars(Format(tester.scratch_arena,
                                 "<testsuites name=\"Floe Tests\" tests=\"{}\" failures=\"{}\" "
                                 "errors=\"{}\" assertions=\"{}\" "
                                 "time=\"{.6}\" timestamp=\"{t}\">\n",
                                 total_tests,
                                 total_failures,
                                 total_errors,
                                 total_assertions,
                                 total_time,
                                 now)));
    DEFER { auto _ = writer.WriteChars("</testsuites>\n"); };

    for (auto const& suite : results.suites) {
        // Write testsuite element
        // IMPROVE: Add file="" attribute when we track source file locations
        TRY(writer.WriteChars(Format(tester.scratch_arena,
                                     "  <testsuite name=\"{}\" tests=\"{}\" failures=\"{}\" "
                                     "errors=\"{}\" assertions=\"{}\" "
                                     "time=\"{.6}\" timestamp=\"{t}\">\n",
                                     suite.name,
                                     suite.num_tests,
                                     suite.num_failures,
                                     suite.num_errors,
                                     suite.num_assertions,
                                     suite.time_seconds,
                                     suite.timestamp)));
        DEFER { auto _ = writer.WriteChars("  </testsuite>\n"); };

        // Write properties
        TRY(writer.WriteChars("    <properties>\n"));
        TRY(writer.WriteChars(Format(tester.scratch_arena,
                                     "      <property name=\"floe_version\" value=\"{}\" />\n",
                                     FLOE_VERSION_STRING)));

        // Add system information
        auto const os_info = GetOsInfo();
        auto const& system_stats = CachedSystemStats();

        TRY(writer.WriteChars(Format(tester.scratch_arena,
                                     "      <property name=\"os_name\" value=\"{}\" />\n",
                                     EscapeXmlAttribute(tester.scratch_arena, os_info.name))));
        if (os_info.version.size) {
            TRY(writer.WriteChars(Format(tester.scratch_arena,
                                         "      <property name=\"os_version\" value=\"{}\" />\n",
                                         EscapeXmlAttribute(tester.scratch_arena, os_info.version))));
        }
        if (os_info.pretty_name.size) {
            TRY(writer.WriteChars(Format(tester.scratch_arena,
                                         "      <property name=\"os_pretty_name\" value=\"{}\" />\n",
                                         EscapeXmlAttribute(tester.scratch_arena, os_info.pretty_name))));
        }
        TRY(writer.WriteChars(Format(tester.scratch_arena,
                                     "      <property name=\"arch\" value=\"{}\" />\n",
                                     SystemStats::Arch())));
        TRY(writer.WriteChars(Format(tester.scratch_arena,
                                     "      <property name=\"cpu_count\" value=\"{}\" />\n",
                                     system_stats.num_logical_cpus)));
        if (system_stats.cpu_name.size) {
            TRY(writer.WriteChars(Format(tester.scratch_arena,
                                         "      <property name=\"cpu_name\" value=\"{}\" />\n",
                                         EscapeXmlAttribute(tester.scratch_arena, system_stats.cpu_name))));
        }

        // Separate line otherwise we get clang-tidy warnings.
        auto const running_on_valgrind = (bool)RUNNING_ON_VALGRIND;

        TRY(writer.WriteChars(Format(tester.scratch_arena,
                                     "      <property name=\"thread_sanitizer\" value=\"{}\" />\n"
                                     "      <property name=\"valgrind\" value=\"{}\" />\n"
                                     "      <property name=\"production_build\" value=\"{}\" />\n"
                                     "      <property name=\"optimised_build\" value=\"{}\" />\n"
                                     "      <property name=\"runtime_safety_checks\" value=\"{}\" />\n",
                                     k_running_with_thread_sanitizer,
                                     running_on_valgrind,
                                     k_production_build,
                                     k_optimised_build,
                                     k_runtime_safety_checks)));

        TRY(writer.WriteChars("    </properties>\n"));

        for (auto const& test_case : suite.test_cases)
            TRY(WriteJUnitXmlTestCase(tester.scratch_arena, writer, test_case));
    }

    return k_success;
}

static String ResultName(TestResults::Case::Result result) {
    switch (result) {
        case TestResults::Case::Result::Passed: return "passed"_s;
        case TestResults::Case::Result::Failed: return "failed"_s;
        case TestResults::Case::Result::Error: return "error"_s;
    }
}

enum class FailureSeverity : u8 { Failure, Warning };

static ErrorCodeOr<void> WriteJsonFailures(json::WriteContext& ctx,
                                           String key,
                                           Span<TestFailure const> failures,
                                           FailureSeverity severity) {
    TRY(json::WriteKeyArrayBegin(ctx, key));
    for (auto const& failure : failures) {
        auto const failure_severity =
            failure.kind == TestFailure::Kind::Warning ? FailureSeverity::Warning : FailureSeverity::Failure;
        if (failure_severity != severity) continue;

        TRY(json::WriteObjectBegin(ctx));
        TRY(json::WriteKeyValue(ctx, "kind", FailureKindName(failure.kind)));
        TRY(json::WriteKeyValue(ctx, "message", failure.message));
        TRY(json::WriteKeyValue(ctx, "file", failure.file));
        if (failure.line) TRY(json::WriteKeyValue(ctx, "line", failure.line));
        TRY(json::WriteKeyValue(ctx, "subcases", failure.subcases));
        TRY(json::WriteKeyValue(ctx, "captures", failure.captures));
        TRY(json::WriteObjectEnd(ctx));
    }
    return json::WriteArrayEnd(ctx);
}

// The JSON output is a line for each test as it finishes, then a summary line. A crash loses neither the
// tests that already finished nor the name of the last one that did.
static ErrorCodeOr<void> WriteJsonTestCaseLine(Arena& scratch_arena,
                                               Writer& writer,
                                               TestResults::Case const& test_case,
                                               usize run_number) {
    json::WriteContext ctx {.out = writer, .add_whitespace = false};
    TRY(json::WriteObjectBegin(ctx));
    TRY(json::WriteKeyValue(ctx, "type", "test"));
    TRY(json::WriteKeyValue(ctx, "name", test_case.name));
    TRY(json::WriteKeyValue(ctx, "file", test_case.file));
    TRY(json::WriteKeyValue(ctx, "run", run_number));
    TRY(json::WriteKeyValue(ctx, "status", ResultName(test_case.result)));
    TRY(json::WriteKeyValue(ctx, "duration_seconds", test_case.time_seconds));
    TRY(json::WriteKeyValue(ctx, "assertions", test_case.num_assertions));
    TRY(WriteJsonFailures(ctx, "failures", test_case.failures, FailureSeverity::Failure));
    TRY(WriteJsonFailures(ctx, "warnings", test_case.failures, FailureSeverity::Warning));
    switch (test_case.result) {
        case TestResults::Case::Result::Passed: break;
        case TestResults::Case::Result::Failed:
        case TestResults::Case::Result::Error:
            TRY(json::WriteKeyValue(ctx, "log", StripAnsiCodes(scratch_arena, test_case.log_content)));
            break;
    }
    TRY(json::WriteObjectEnd(ctx));
    return writer.WriteChar('\n');
}

struct TestRunSummary {
    usize num_tests_run;
    usize num_tests_total;
    usize num_failed;
    usize num_warnings;
    usize num_assertions;
    f64 time_seconds;
};

static ErrorCodeOr<void> WriteJsonSummaryLine(Writer& writer, TestRunSummary const& summary) {
    json::WriteContext ctx {.out = writer, .add_whitespace = false};
    TRY(json::WriteObjectBegin(ctx));
    TRY(json::WriteKeyValue(ctx, "type", "summary"));
    TRY(json::WriteKeyValue(ctx, "status", summary.num_failed ? "failed"_s : "passed"_s));
    TRY(json::WriteKeyValue(ctx, "tests_run", summary.num_tests_run));
    TRY(json::WriteKeyValue(ctx, "tests_total", summary.num_tests_total));
    TRY(json::WriteKeyValue(ctx, "failed", summary.num_failed));
    TRY(json::WriteKeyValue(ctx, "warnings", summary.num_warnings));
    TRY(json::WriteKeyValue(ctx, "assertions", summary.num_assertions));
    TRY(json::WriteKeyValue(ctx, "duration_seconds", summary.time_seconds));
    TRY(json::WriteObjectEnd(ctx));
    return writer.WriteChar('\n');
}

static void RecordFailure(Tester& tester, TestFailure const& failure) {
    Append(tester.current_test_failures, tester.arena, failure);
    switch (failure.kind) {
        case TestFailure::Kind::Warning: ++tester.num_warnings; break;
        case TestFailure::Kind::Check:
        case TestFailure::Kind::Require:
        case TestFailure::Kind::ReturnedError:
        case TestFailure::Kind::Panic:
        case TestFailure::Kind::Exception:
            tester.should_reenter = false;
            tester.current_test_case->failed = true;
            break;
    }
}

static ErrorCodeOr<void> WriteThisBinaryConfigName(Writer& writer) {
    TRY(writer.WriteChars("tests"));
    if (k_production_build) TRY(writer.WriteChars("-production"));
    if (k_optimised_build) TRY(writer.WriteChars("-optimised"));
    if (k_running_with_thread_sanitizer) TRY(writer.WriteChars("-tsan"));
    if (RUNNING_ON_VALGRIND) TRY(writer.WriteChars("-valgrind"));
    TRY(writer.WriteChars(IS_WINDOWS ? "-windows"_s : IS_MACOS ? "-macos" : "-linux"));
    return k_success;
}

int RunAllTests(Tester& tester, RunTestConfig const& config) {
    if (!CheckFiltersMatchTests(tester, config.filter_patterns)) return 1;

    DEFER {
        if (tester.temp_folder)
            auto _ = Delete(*tester.temp_folder, {.type = DeleteOptions::Type::DirectoryRecursively});
    };

    // Setup
    {
        if (config.test_files_folder.HasValue()) {
            tester.test_files_folder = *config.test_files_folder;
        } else if (auto const path = GetEnvironmentVariable("FLOE_TEST_FILES_FOLDER_PATH", tester.arena);
                   path.HasValue()) {
            tester.test_files_folder = path.Value();
        }
        if (tester.test_files_folder) {
            tester.test_files_folder = TRY_OR(AbsolutePath(tester.arena, *tester.test_files_folder), {
                tester.log.Error("failed to get absolute path of test files folder {}: {}",
                                 *tester.test_files_folder,
                                 error);
                return 1;
            });
            if (!IsTestFilesFolder(tester, *tester.test_files_folder)) {
                tester.log.Error("{} is not the test files folder: it has no '{}' subfolder",
                                 *tester.test_files_folder,
                                 k_test_files_marker_subdir);
                return 1;
            }
        } else {
            tester.test_files_folder = SearchUpwardsFromExeForTestFilesFolder(tester);
        }

        tester.allow_windows_on_screen = config.allow_windows_on_screen;

        if (config.clap_plugin_path.HasValue()) {
            tester.clap_plugin_path = *config.clap_plugin_path;
        } else if (auto const path = GetEnvironmentVariable("FLOE_CLAP_PLUGIN_PATH", tester.arena);
                   path.HasValue()) {
            tester.clap_plugin_path = path.Value();
        }
        if (tester.clap_plugin_path.size)
            tester.clap_plugin_path = TRY_OR(AbsolutePath(tester.arena, tester.clap_plugin_path), {
                tester.log.Error("failed to get absolute path of CLAP plugin {}: {}",
                                 tester.clap_plugin_path,
                                 error);
                return 1;
            });

        if (config.gha_annotations_output_path.HasValue()) {
            auto const path = config.gha_annotations_output_path.Value();
            if (auto const dir = path::Directory(path))
                auto _ = CreateDirectory(*dir, {.create_intermediate_directories = true});
            tester.gha_annotations_out = TRY_OR(OpenFile(path, FileMode::Write()), {
                tester.log.Error("failed to open GitHub Actions annotations output file {}: {}", path, error);
                return 1;
            });
        }
    }

    Optional<File> json_file {};
    Optional<Writer> json_out {};
    if (config.json_output_path.HasValue()) {
        auto const path = config.json_output_path.Value();
        if (path == "-"_s) {
            json_out = StdWriter(StdStream::Out);
        } else {
            json_file = TRY_OR(OpenFile(path, FileMode::Write()), {
                tester.log.Error("failed to open JSON output file {}: {}", path, error);
                return 1;
            });
            json_out = json_file->Writer();
        }
    }
    bool json_write_failed = false;
    auto const write_json_line = [&](auto const& write_line) {
        if (!json_out) return;
        AllocatingWriter line {tester.scratch_arena};
        auto outcome = write_line(line.writer);
        if (outcome.Succeeded()) outcome = json_out->WriteChars(line.WrittenString());
        if (outcome.HasError() && !json_write_failed) {
            json_write_failed = true;
            tester.log.Error("failed to write JSON output: {}", outcome.Error());
        }
    };

    TestResults test_results {.suites = tester.arena.NewMultiple<TestResults::Suite>(tester.repeat_tests)};

    tester.log.Info("Running tests ...");
    tester.log.Info("Valgrind: {}", RUNNING_ON_VALGRIND);
    tester.log.Info("Thread Sanitizer: {}", k_running_with_thread_sanitizer);
    tester.log.Info("Optimised: {}", k_optimised_build);
    tester.log.Info("Repeat tests: {}", tester.repeat_tests);
    tester.log.Info("Filter patterns: {}", config.filter_patterns);
    tester.log.Info("CLAP plugin path: {}", tester.clap_plugin_path);
    tester.log.Info("Test files folder: {}",
                    tester.test_files_folder ? *tester.test_files_folder
                                             : "not found (searched upwards from the executable)"_s);
    tester.log.Info("JUnitXML output path: {}",
                    config.junit_xml_output_path.HasValue() ? *config.junit_xml_output_path : "none"_s);
    tester.log.Info("JSON output path: {}",
                    config.json_output_path.HasValue() ? *config.json_output_path : "none"_s);
    tester.log.Info("GitHub Actions annotations output path: {}",
                    config.gha_annotations_output_path.HasValue() ? *config.gha_annotations_output_path
                                                                  : "none"_s);

    Stopwatch const overall_stopwatch;

    for (auto const run_index : Range(tester.repeat_tests)) {
        Stopwatch const run_stopwatch;
        auto const suite = &test_results.suites[run_index];
        suite->name = Format(tester.arena, "Floe Tests Run {}", run_index + 1);
        suite->timestamp = UtcTimeNow();
        DEFER { suite->time_seconds = run_stopwatch.SecondsElapsed(); };

        for (auto& test_case : tester.test_cases) {
            if (!TestMatchesFilters(test_case, config.filter_patterns)) continue;
            ++suite->num_tests;

            tester.current_test_case = &test_case;
            tester.log.Debug("Running ...");

            tester.subcases_passed.Clear();
            tester.fixture_pointer = nullptr;
            tester.delete_fixture = nullptr;
            tester.current_test_num_assertions = 0;
            Clear(tester.current_test_failures);
            tester.fixture_arena.Reset();

            Stopwatch const stopwatch;
            AllocatingWriter output_writer {tester.arena};
            tester.log.output_writer = &output_writer.writer;

            bool run_test = true;
            do {
                ASSERT(tester.last_capture == nullptr);
                tester.capture_arena.Reset();
                tester.scratch_arena.Reset();
                tester.should_reenter = false;
                tester.subcases_current_max_level = 0;
                Clear(tester.subcases_stack);

                try {
                    auto const result = test_case.f(tester);
                    if (result.outcome.HasError()) {
                        RecordFailure(tester,
                                      {
                                          .kind = TestFailure::Kind::ReturnedError,
                                          .message = Format(tester.arena, "{}", result.outcome.Error()),
                                          .file = test_case.file,
                                      });
                        tester.log.Error("Failed: test returned an error:\n{}", result.outcome.Error());
                        if (result.stacktrace.HasValue()) {
                            ASSERT(result.stacktrace.Value().size);
                            auto const str =
                                StacktraceString(result.stacktrace.Value(), tester.scratch_arena);
                            tester.log.Info("Stacktrace:\n{}", str);
                        }
                    }
                } catch (TestFailed const& _) {
                } catch (PanicException) {
                    RecordFailure(tester,
                                  {
                                      .kind = TestFailure::Kind::Panic,
                                      .message = "test panicked"_s,
                                      .file = test_case.file,
                                  });
                    tester.log.Error("Failed: test panicked");
                } catch (...) {
                    RecordFailure(tester,
                                  {
                                      .kind = TestFailure::Kind::Exception,
                                      .message = "an exception was thrown"_s,
                                      .file = test_case.file,
                                  });
                    tester.log.Error("Failed: an exception was thrown");
                }

                if (!tester.should_reenter) run_test = false;
            } while (run_test);

            tester.log.output_writer = nullptr;

            auto const failures = tester.arena.Clone(tester.current_test_failures);
            Append(suite->test_cases,
                   tester.arena,
                   TestResults::Case {
                       .name = test_case.title,
                       .classname = "Tests"_s,
                       .file = test_case.file,
                       .num_assertions = tester.current_test_num_assertions,
                       .time_seconds = stopwatch.SecondsElapsed(),
                       .log_content = output_writer.ToOwnedString(),
                       .failures = failures,
                       .result = ResultFromFailures(failures),
                   });
            switch (Last(suite->test_cases).result) {
                case TestResults::Case::Result::Passed: break;
                case TestResults::Case::Result::Failed: ++suite->num_failures; break;
                case TestResults::Case::Result::Error: ++suite->num_errors; break;
            }

            write_json_line([&](Writer& writer) {
                return WriteJsonTestCaseLine(tester.scratch_arena,
                                             writer,
                                             Last(suite->test_cases),
                                             run_index + 1);
            });

            if (tester.delete_fixture) tester.delete_fixture(tester.fixture_pointer, tester.fixture_arena);

            if (!test_case.failed)
                tester.log.Debug(ANSI_COLOUR_FOREGROUND_GREEN("Passed") " ({})\n", stopwatch);
            else
                tester.log.Error("Failed\n");

            suite->num_assertions += tester.current_test_num_assertions;
        }
    }
    tester.current_test_case = nullptr;

    tester.log.Info("Summary");
    tester.log.Info("--------");
    TestRunSummary const summary {
        .num_tests_run =
            CountIf(tester.test_cases,
                    [&](TestCase const& t) { return TestMatchesFilters(t, config.filter_patterns); }),
        .num_tests_total = tester.test_cases.size,
        .num_failed = CountIf(tester.test_cases, [](TestCase const& t) { return t.failed; }),
        .num_warnings = tester.num_warnings,
        .num_assertions = ({
            usize total = 0;
            for (auto const& s : test_results.suites)
                total += s.num_assertions;
            total;
        }),
        .time_seconds = overall_stopwatch.SecondsElapsed(),
    };
    auto const num_failed = summary.num_failed;
    write_json_line([&](Writer& writer) { return WriteJsonSummaryLine(writer, summary); });

    tester.log.Info("Assertions: {}", summary.num_assertions);
    if (summary.num_tests_run == summary.num_tests_total)
        tester.log.Info("Tests: {}", summary.num_tests_run);
    else
        tester.log.Info("Tests: {} of {}", summary.num_tests_run, summary.num_tests_total);
    tester.log.Info("Time taken: {.2}s", summary.time_seconds);

    if (tester.num_warnings == 0)
        tester.log.Info("Warnings: " ANSI_COLOUR_FOREGROUND_GREEN("0"));
    else
        tester.log.Info("Warnings: " ANSI_COLOUR_FOREGROUND_RED("{}"), tester.num_warnings);

    if (num_failed == 0) {
        tester.log.Info("Failed: " ANSI_COLOUR_FOREGROUND_GREEN("0"));
        tester.log.Info("Result: " ANSI_COLOUR_FOREGROUND_GREEN("Success"));
    } else {
        AllocatingWriter failed_test_names {tester.scratch_arena};
        for (auto& test_case : tester.test_cases) {
            if (test_case.failed) {
                FormatAppend(failed_test_names,
                             " ({}{})",
                             test_case.title,
                             num_failed == 1 ? "" : " and others");
                break;
            }
        }

        tester.log.Info("Failed: " ANSI_COLOUR_FOREGROUND_RED("{}") "{}",
                        num_failed,
                        failed_test_names.WrittenString());
        tester.log.Info("Result: " ANSI_COLOUR_FOREGROUND_RED("Failure"));
    }

    if (config.junit_xml_output_path) {
        auto file = TRY_OR(OpenFile(*config.junit_xml_output_path, FileMode::Write()), {
            tester.log.Error("Failed to open JUnit XML output file {}: {}",
                             *config.junit_xml_output_path,
                             error);
            return 1;
        });

        Array<u8, Kb(4)> buffer;
        auto writer = file.Writer(buffer);
        DEFER { writer.FlushOrDiscard(); };

        TRY_OR(WriteJUnitXmlTestResults(tester, writer, test_results), {
            tester.log.Error("Failed to write JUnit XML test results: {}", error);
            return 1;
        });
    }

    return (num_failed || json_write_failed) ? 1 : 0;
}

static void LogCapturesOldestFirst(Tester& tester, CaptureScope const* capture) {
    if (!capture) return;
    LogCapturesOldestFirst(tester, capture->previous);
    tester.log.Error("  With {}", capture->text);
}

__attribute__((noinline)) void
Check(Tester& tester, bool expression, String message, FailureAction failure_action, String file, int line) {
    ++tester.current_test_num_assertions;
    if (!expression) {
        String pretext = "REQUIRE failed";
        if (failure_action == FailureAction::FailAndContinue)
            pretext = "CHECK failed";
        else if (failure_action == FailureAction::LogWarningAndContinue)
            pretext = "WARNING issued";

        tester.log.Error("{}: {}", pretext, message);
        tester.log.Error("  File      {}:{}", file, line);
        for (auto const& s : tester.subcases_stack)
            tester.log.Error("  SUBCASE   {}", s.name);

        LogCapturesOldestFirst(tester, tester.last_capture);

        auto _ = PrintCurrentStacktrace(StdStream::Err, {}, ProgramCounter {CALL_SITE_PROGRAM_COUNTER});

        if (tester.gha_annotations_out) {
            Array<u8, Kb(4)> buffer;
            auto writer = tester.gha_annotations_out->Writer(buffer);
            DEFER { writer.FlushOrDiscard(); };

            String type = "error";
            if (failure_action == FailureAction::LogWarningAndContinue) type = "warning";
            auto _ = FormatToWriter(writer, "::{} file={},line={}::", type, file, line);

            // Write the 'message' portion.
            auto _ = FormatToWriter(writer, "{} ", tester.current_test_case->title);

            auto _ = FormatToWriter(writer, "{} (", pretext);
            auto _ = WriteThisBinaryConfigName(writer);
            auto _ = writer.WriteChars("): ");

            for (auto c : message) {
                if (c == '\n' || c == '\r') c = ' ';
                auto _ = writer.WriteChar(c);
            }

            auto _ = writer.WriteChar('\n');
        }

        auto const subcases = tester.arena.Alloc<String>(tester.subcases_stack.size);
        for (auto const subcase_index : Range(subcases.size))
            subcases[subcase_index] = tester.arena.Clone(tester.subcases_stack[subcase_index].name.Items());

        usize num_captures = 0;
        for (auto capture = tester.last_capture; capture; capture = capture->previous)
            ++num_captures;
        auto const captures = tester.arena.Alloc<String>(num_captures);
        for (auto capture = tester.last_capture; capture; capture = capture->previous)
            captures[--num_captures] = tester.arena.Clone(capture->text);

        RecordFailure(tester,
                      {
                          .kind = ({
                              TestFailure::Kind k {};
                              switch (failure_action) {
                                  case FailureAction::FailAndExitTest: k = TestFailure::Kind::Require; break;
                                  case FailureAction::FailAndContinue: k = TestFailure::Kind::Check; break;
                                  case FailureAction::LogWarningAndContinue:
                                      k = TestFailure::Kind::Warning;
                                      break;
                              }
                              k;
                          }),
                          .message = tester.arena.Clone(message),
                          .file = file,
                          .line = line,
                          .subcases = subcases,
                          .captures = captures,
                      });
        if (failure_action == FailureAction::FailAndExitTest) throw TestFailed();
    }
}

Subcase::Subcase(Tester& tester, String name, String file, int line) : tester(tester), entered(false) {
    // if a Subcase on the same level has already been entered
    if (tester.subcases_stack.size < tester.subcases_current_max_level) {
        tester.should_reenter = true;
        return;
    }

    // push the current signature to the stack so we can check if the
    // current stack + the current new subcase have been traversed
    Append(tester.subcases_stack, tester.arena, SubcaseSignature {.name {name}, .file = file, .line = line});
    if (tester.subcases_passed.Contains(tester.subcases_stack)) {
        // pop - revert to previous stack since we've already passed this
        Pop(tester.subcases_stack);
        return;
    }

    tester.subcases_current_max_level = tester.subcases_stack.size;
    entered = true;

    AllocatingWriter buf {tester.scratch_arena};
    for (auto const& subcase : tester.subcases_stack) {
        FormatAppend(buf, "\"{}\"", subcase.name);
        if (&subcase != &Last(tester.subcases_stack)) buf.Append(" -> "_s);
    }
    tester.log.Debug(buf.WrittenString());
}

Subcase::~Subcase() {
    if (entered) {
        // only mark the subcase stack as passed if no subcases have been skipped
        if (tester.should_reenter == false) tester.subcases_passed.Add(tester.subcases_stack);
        Pop(tester.subcases_stack);
    }
}

} // namespace tests

TEST_CASE(TestFilteringTests) {
    tests::TestCase const test_case {.title = "TestParseJson", .file = "src/base/json/json_reader.cpp"};

    CHECK(tests::TestMatchesFilters(test_case, {}));
    CHECK(tests::TestMatchesFilters(test_case, Array {"json"_s}));
    CHECK(tests::TestMatchesFilters(test_case, Array {"TestParse*"_s}));
    CHECK(tests::TestMatchesFilters(test_case, Array {"json_reader"_s}));
    CHECK(tests::TestMatchesFilters(test_case, Array {"json_*.cpp"_s}));
    CHECK(tests::TestMatchesFilters(test_case, Array {"nothing"_s, "PARSE"_s}));

    CHECK(!tests::TestMatchesFilters(test_case, Array {"Parse*"_s}));
    CHECK(!tests::TestMatchesFilters(test_case, Array {"src/base"_s}));
    CHECK(!tests::TestMatchesFilters(test_case, Array {"nothing"_s}));
    return k_success;
}

TEST_CASE(TestXmlCData) {
    auto const cdata = [&](String text) {
        AllocatingWriter output {tester.scratch_arena};
        REQUIRE(tests::WriteXmlCData(output.writer, text).Succeeded());
        return output.ToOwnedString();
    };

    CHECK_EQ(cdata(""), "<![CDATA[]]>"_s);
    CHECK_EQ(cdata("a < b"), "<![CDATA[a < b]]>"_s);
    CHECK_EQ(cdata("a]]>b"), "<![CDATA[a]]]]><![CDATA[>b]]>"_s);
    CHECK_EQ(cdata("]]>]]>"), "<![CDATA[]]]]><![CDATA[>]]]]><![CDATA[>]]>"_s);
    return k_success;
}

TEST_CASE(TestJUnitXmlTestCase) {
    using Case = tests::TestResults::Case;

    auto const xml = [&](Case const& test_case) {
        AllocatingWriter output {tester.scratch_arena};
        REQUIRE(tests::WriteJUnitXmlTestCase(tester.scratch_arena, output.writer, test_case).Succeeded());
        return output.ToOwnedString();
    };

    SUBCASE("passed") {
        CHECK_EQ(
            xml({.name = "TestFoo", .classname = "Tests", .file = "src/foo.cpp", .num_assertions = 2}),
            "    <testcase name=\"TestFoo\" classname=\"Tests\" file=\"src/foo.cpp\" assertions=\"2\" time=\"0.000000\" />\n"_s);
    }

    SUBCASE("failed") {
        Array const subcases {"outer"_s, "inner"_s};
        Array const captures {"index := 3"_s};
        Array const failures {
            tests::TestFailure {.kind = tests::TestFailure::Kind::Warning, .message = "slow"},
            tests::TestFailure {
                .kind = tests::TestFailure::Kind::Check,
                .message = "a < \"b\"",
                .file = "src/foo.cpp",
                .line = 12,
                .subcases = subcases,
                .captures = captures,
            },
            tests::TestFailure {
                .kind = tests::TestFailure::Kind::ReturnedError,
                .message = "file not found",
                .file = "src/foo.cpp",
            },
        };
        REQUIRE(tests::ResultFromFailures(failures) == Case::Result::Failed);

        CHECK_EQ(
            xml({
                .name = "TestFoo",
                .classname = "Tests",
                .file = "src/foo.cpp",
                .log_content = "log",
                .failures = failures,
                .result = Case::Result::Failed,
            }),
            "    <testcase name=\"TestFoo\" classname=\"Tests\" file=\"src/foo.cpp\" assertions=\"0\" time=\"0.000000\">\n"
            "      <failure type=\"check\" message=\"a &lt; &quot;b&quot;\"><![CDATA[check: a < \"b\"\n"
            "  File      src/foo.cpp:12\n"
            "  SUBCASE   outer\n"
            "  SUBCASE   inner\n"
            "  With index := 3\n"
            "returned-error: file not found\n"
            "  File      src/foo.cpp\n"
            "]]></failure>\n"
            "      <system-err><![CDATA[log]]></system-err>\n"
            "    </testcase>\n"_s);
    }

    SUBCASE("JSON lines") {
        Array const subcases {"outer"_s};
        Array const failures {
            tests::TestFailure {.kind = tests::TestFailure::Kind::Warning,
                                .message = "slow",
                                .file = "a.cpp"},
            tests::TestFailure {
                .kind = tests::TestFailure::Kind::Require,
                .message = "a == \"b\"",
                .file = "src/foo.cpp",
                .line = 12,
                .subcases = subcases,
            },
        };

        AllocatingWriter output {tester.scratch_arena};
        REQUIRE(tests::WriteJsonTestCaseLine(tester.scratch_arena,
                                             output.writer,
                                             {
                                                 .name = "TestFoo",
                                                 .file = "src/foo.cpp",
                                                 .num_assertions = 3,
                                                 .time_seconds = 0.5,
                                                 .log_content = "\x1b[31mred\x1b[0m\n",
                                                 .failures = failures,
                                                 .result = Case::Result::Failed,
                                             },
                                             2)
                    .Succeeded());
        REQUIRE(tests::WriteJsonTestCaseLine(tester.scratch_arena,
                                             output.writer,
                                             {.name = "TestBar", .file = "src/bar.cpp", .log_content = "log"},
                                             1)
                    .Succeeded());
        REQUIRE(tests::WriteJsonSummaryLine(output.writer,
                                            {
                                                .num_tests_run = 2,
                                                .num_tests_total = 10,
                                                .num_failed = 1,
                                                .num_warnings = 1,
                                                .num_assertions = 3,
                                                .time_seconds = 0.5,
                                            })
                    .Succeeded());

        CHECK_EQ(
            output.WrittenString(),
            "{\"type\":\"test\",\"name\":\"TestFoo\",\"file\":\"src/foo.cpp\",\"run\":2,\"status\":\"failed\","
            "\"duration_seconds\":0.5,\"assertions\":3,"
            "\"failures\":[{\"kind\":\"require\",\"message\":\"a == \\\"b\\\"\",\"file\":\"src/foo.cpp\","
            "\"line\":12,\"subcases\":[\"outer\"],\"captures\":[]}],"
            "\"warnings\":[{\"kind\":\"warning\",\"message\":\"slow\",\"file\":\"a.cpp\","
            "\"subcases\":[],\"captures\":[]}],\"log\":\"red\\n\"}\n"
            "{\"type\":\"test\",\"name\":\"TestBar\",\"file\":\"src/bar.cpp\",\"run\":1,\"status\":\"passed\","
            "\"duration_seconds\":0,\"assertions\":0,\"failures\":[],\"warnings\":[]}\n"
            "{\"type\":\"summary\",\"status\":\"failed\",\"tests_run\":2,\"tests_total\":10,\"failed\":1,"
            "\"warnings\":1,\"assertions\":3,\"duration_seconds\":0.5}\n"_s);
    }

    SUBCASE("results") {
        CHECK(tests::ResultFromFailures({}) == Case::Result::Passed);
        CHECK(tests::ResultFromFailures(Array {
                  tests::TestFailure {.kind = tests::TestFailure::Kind::Warning}}) == Case::Result::Passed);
        CHECK(tests::ResultFromFailures(Array {
                  tests::TestFailure {.kind = tests::TestFailure::Kind::Panic},
                  tests::TestFailure {.kind = tests::TestFailure::Kind::Check},
              }) == Case::Result::Error);
    }

    return k_success;
}

TEST_REGISTRATION(RegisterTestFrameworkTests) {
    REGISTER_TEST(TestFilteringTests);
    REGISTER_TEST(TestJUnitXmlTestCase);
    REGISTER_TEST(TestXmlCData);
}
