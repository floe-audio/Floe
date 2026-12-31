// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "base/diagnostics/debug.hpp"
#include "base/diagnostics/logger.hpp"
#include "base/foundation/container/array_list.hpp"
#include "base/foundation/container/span.hpp"
#include "base/foundation/utils/maths.hpp"
#include "base/foundation/utils/string.hpp"
#include "base/os/filesystem.hpp"
#include "base/os/misc.hpp"

#include "config.h"

// Overview:
// - In general, it's similar to Catch2 or doctest
// - For each system you want to test:
//   - Create test functions using the TEST_CASE macro
//   - Register each TEST_CASE using REGISTER_TEST
// - Doesn't use global state; test cases have to be manually registered
// - SUBCASEs work the same as Catch2/doctest: the test case is repeatidly called, with each time a different
//   branch of SUBCASEs are executed.
// - You can install fixtures; these are persistent for every iteration of a test case.
//
// Example of how the SUBCASE system repeatidly calls the test case:
// (based on doctest's example)
// clang-format off
// ---------------------------------------------------------------------------
// Example:                                                     |   Output:
// ---------------------------------------------------------------------------              
//                                                              |   root
//                                                              |   1
//                                                              |   1.1
//  TEST_CASE(MyTest) {                                         |          
//      printf("root\n");                                       |   root
//      SUBCASE("") {                                           |   2
//          printf("1\n");                                      |   2.1
//          SUBCASE("") { printf("1.1\n"); }                    |          
//      }                                                       |   root
//      SUBCASE("") {                                           |   2
//          printf("2\n");                                      |   2.2
//          SUBCASE("") { printf("2.1\n"); }                    |   2.2.1
//          SUBCASE("") {                                       |   2.2.1.1
//              printf("2.2\n");                                |          
//              SUBCASE("") {                                   |   root
//                  printf("2.2.1\n");                          |   2
//                  SUBCASE("") { printf("2.2.1.1\n"); }        |   2.2
//                  SUBCASE("") { printf("2.2.1.2\n"); }        |   2.2.1
//              }                                               |   2.2.1.2
//          }                                                   |          
//          SUBCASE("") { printf("2.3\n"); }                    |   root
//          SUBCASE("") { printf("2.4\n"); }                    |   2
//      }                                                       |   2.3
//  }                                                           |          
//                                                              |   root
//                                                              |   2
//                                                              |   2.4    
// ---------------------------------------------------------------------------
// clang-format on

template <typename FloatType>
constexpr bool ApproxEqual(FloatType a, FloatType b, FloatType epsilon) {
    return Abs(a - b) < epsilon;
}

namespace tests {

// this-repo/test_files/<folder>
constexpr auto k_preset_test_files_subdir = "presets"_s;
constexpr auto k_libraries_test_files_subdir = "libraries"_s;
constexpr auto k_extra_libraries_test_files_subdir = "libraries_extra"_s;

struct Result {
    __attribute__((noinline)) Result(ErrorCode ec)
        : stacktrace(CurrentStacktrace(StacktraceFrames {2}))
        , outcome(ec) {}
    Result(SuccessType s) : outcome(s) { stacktrace = StacktraceStack {}; }
    Optional<StacktraceStack> stacktrace;
    ErrorCodeOr<void> outcome;
};

struct Tester;
struct CaptureScope;
using TestFunction = Result (*)(Tester&);
using CreateFixturePointer = void* (*)(Allocator&, Tester&);
using DeleteFixturePointer = void (*)(void*, Allocator&);

struct TestCase {
    TestFunction f;
    String title;
    String file;
    bool failed = false;
};

struct SubcaseSignature {
    BoundedString<128> name;
    String file;
    int line;
};

struct Subcase {
    Subcase(Tester& tester,
            String name,
            String file = FromNullTerminated(__builtin_FILE()),
            int line = __builtin_LINE());
    ~Subcase();
    operator bool() const { return entered; }

    Tester& tester;
    bool entered;
};

enum class FailureAction : u8 { FailAndExitTest, FailAndContinue, LogWarningAndContinue };

struct TestFailure {
    enum class Kind : u8 { Check, Require, Warning, ReturnedError, Panic, Exception };
    Kind kind;
    String message;
    String file;
    int line; // 0 if unknown
    Span<String const> subcases; // outermost first
    Span<String const> captures; // oldest first
};

class PassedSubcaseStacks {
  public:
    PassedSubcaseStacks(Allocator& a) : m_allocator(a) {}
    void Clear() { ::Clear(m_hashes); }
    void Add(ArrayList<SubcaseSignature> const& v) { Append(m_hashes, m_allocator, Hash(v)); }
    bool Contains(ArrayList<SubcaseSignature> const& v) const { return ::Contains(m_hashes, Hash(v)); }

  private:
    static u64 Hash(ArrayList<SubcaseSignature> const& v) {
        u64 hash = HashInit();
        for (auto const& s : v) {
            HashUpdate(hash, s.name.Items());
            HashUpdate(hash, s.file);
            HashUpdate(hash, Span {&s.line, 1});
        }
        return hash;
    }

    Allocator& m_allocator;
    ArrayList<u64> m_hashes {};
};

struct Tester {
    struct TestLogger {
        TestLogger(Tester& tester) : tester(tester) {}

        template <typename... Args>
        void Debug(String format, Args const&... args) {
            Log(LogLevel::Debug, format, args...);
        }
        template <typename... Args>
        void Info(String format, Args const&... args) {
            Log(LogLevel::Info, format, args...);
        }
        template <typename... Args>
        void Warning(String format, Args const&... args) {
            Log(LogLevel::Warning, format, args...);
        }
        template <typename... Args>
        void Error(String format, Args const&... args) {
            Log(LogLevel::Error, format, args...);
        }

        template <typename... Args>
        void Log(LogLevel level, String format, Args const&... args) {
            // The captured output of a test has every level, so that a quiet run still has it all.
            auto const print = level >= max_level_allowed;
            if (!print && !output_writer) return;

            auto write = [&](Writer& writer, bool ansi_colours) {
                if (tester.current_test_case)
                    auto _ = FormatToWriter(writer, "[ {} ] ", tester.current_test_case->title);
                if (ansi_colours && level == LogLevel::Error)
                    auto _ = writer.WriteChars(ANSI_COLOUR_SET_FOREGROUND_RED);
                if constexpr (sizeof...(args) == 0)
                    auto _ = writer.WriteChars(format);
                else
                    auto _ = FormatToWriter(writer, format, args...);
                if (ansi_colours && level == LogLevel::Error) auto _ = writer.WriteChars(ANSI_COLOUR_RESET);
                auto _ = writer.WriteChar('\n');
            };

            if (print) {
                constexpr auto k_stream = StdStream::Err;

                Array<u8, Kb(4)> buffer;
                auto writer = StdWriter(k_stream, buffer);
                DEFER { writer.FlushOrDiscard(); };

                StdStreamMutex(k_stream).Lock();
                DEFER { StdStreamMutex(k_stream).Unlock(); };
                write(writer, true);
            }

            if (output_writer) write(*output_writer, false);
        }

        Writer* output_writer = nullptr; // Optional.
        Tester& tester;
        LogLevel max_level_allowed = GetLogLevel();
    };

    // public
    TestLogger log {*this};
    Arena scratch_arena {PageAllocator::Instance()};
    Arena capture_arena {PageAllocator::Instance()};
    CaptureScope* last_capture {};
    u64 random_seed = RandomSeed();
    String clap_plugin_path {};
    bool allow_windows_on_screen {}; // If false, skip tests that open real windows.

    // private
    Arena arena {PageAllocator::Instance()};
    ArrayList<TestCase> test_cases {};
    ArrayList<SubcaseSignature> subcases_stack {};
    PassedSubcaseStacks subcases_passed {arena};
    usize subcases_current_max_level {};
    bool should_reenter {};
    TestCase* current_test_case {};
    usize current_test_num_assertions = 0;
    ArrayList<TestFailure> current_test_failures {};
    usize num_warnings = 0;
    Optional<String> temp_folder {};
    Optional<String> test_files_folder {};
    Optional<String> human_checkable_output_files_folder {};
    Arena fixture_arena {PageAllocator::Instance()};
    void* fixture_pointer {};
    DeleteFixturePointer delete_fixture {};
    u16 repeat_tests = 1;
    Optional<File> gha_annotations_out {};
};

struct CaptureScope {
    NON_COPYABLE_AND_MOVEABLE(CaptureScope);
    CaptureScope(Tester& tester, String text) : tester(tester), text(text), previous(tester.last_capture) {
        tester.last_capture = this;
    }
    ~CaptureScope() { tester.last_capture = previous; }
    Tester& tester;
    String text;
    CaptureScope* previous;
};

void RegisterTest(Tester& tester,
                  TestFunction f,
                  String title,
                  String file = FromNullTerminated(__builtin_FILE()));

// A filter is matched with MatchNameFilter against the test's name and its source file's name. No filters
// means every test.
bool TestMatchesFilters(TestCase const& test_case, Span<String const> filter_patterns);

// Prints an error and returns false if any filter matches no test, since that's most likely a typo.
bool CheckFiltersMatchTests(Tester const& tester, Span<String const> filter_patterns);

struct RunTestConfig {
    Span<String> filter_patterns;
    Optional<String> junit_xml_output_path;
    Optional<String> json_output_path; // "-" for stdout
    Optional<String> gha_annotations_output_path;
    Optional<String> test_files_folder;
    Optional<String> clap_plugin_path;
    bool allow_windows_on_screen;
};
int RunAllTests(Tester& tester, RunTestConfig const& config);
void Check(Tester& tester,
           bool expression,
           String message,
           FailureAction failure_action,
           String file = FromNullTerminated(__builtin_FILE()),
           int line = __builtin_LINE());

// The top-level temp folder for this run. It exists, is writable, is unique, and is cleaned up by runner at
// program exit.
String TempFolder(Tester& tester);

// Get a created, writable, private subfolder inside the runner's temp folder. You don't need to delete this,
// it will cleanup up after the program exits.
String TempFolderUnique(Tester& tester);

// Get a unique name inside a TempFolderUnique(). It doesn't exist but it's in a folder that does.
String TempFilename(Tester& tester);

String TestFilesFolder(Tester& tester); // this repo's folder that contains test files
String HumanCheckableOutputFilesFolder(Tester& tester); // place to put files that need manually checking

// Create some data that persists for all SUBCASEs rather than being created and destroyed every iteration.
// You can only have one of these; create a struct with ctor+dtor if you want to wrap multiple objects into
// one: struct Fixture {
//     Fixture(TestTester &tester) { /* ... */ }
//     ~Fixture() { /* ... */ }
// };
void* CreateOrFetchFixturePointer(Tester& tester,
                                  CreateFixturePointer create_fixture,
                                  DeleteFixturePointer delete_fixture);

template <typename Type>
Type& CreateOrFetchFixtureObject(Tester& tester) {
    auto ptr = CreateOrFetchFixturePointer(
        tester,
        [](Allocator& a, Tester& tester) { return (void*)a.New<Type>(tester); },
        [](void* ptr, Allocator& a) {
            auto t = (Type*)ptr;
            a.Delete(t);
        });
    return *(Type*)ptr;
}

} // namespace tests

#define REQUIRE_APPROX_EQ_HELPER(a, b, epsilon, level)                                                       \
    do {                                                                                                     \
        auto x_req = a;                                                                                      \
        auto y_req = b;                                                                                      \
        const bool condition = ApproxEqual(x_req, y_req, epsilon);                                           \
        tests::Check(tester,                                                                                 \
                     condition,                                                                              \
                     condition ? MutableString {}                                                            \
                               : ::Format(tester.scratch_arena,                                              \
                                          "Expected: {} ~ {}\n          {} ~ {}",                            \
                                          #a,                                                                \
                                          #b,                                                                \
                                          x_req,                                                             \
                                          y_req),                                                            \
                     tests::FailureAction::level);                                                           \
    } while (0)

#define REQUIRE_HELPER(a, b, op, level)                                                                      \
    do {                                                                                                     \
        auto x_req = a;                                                                                      \
        auto y_req = b;                                                                                      \
        const bool condition = x_req op y_req;                                                               \
        tests::Check(tester,                                                                                 \
                     condition,                                                                              \
                     condition ? MutableString {}                                                            \
                               : ::Format(tester.scratch_arena,                                              \
                                          "Expected: {} {} {}\n          {} {} {}",                          \
                                          #a,                                                                \
                                          #op,                                                               \
                                          #b,                                                                \
                                          x_req,                                                             \
                                          #op,                                                               \
                                          y_req),                                                            \
                     tests::FailureAction::level);                                                           \
        if constexpr (tests::FailureAction::level == tests::FailureAction::FailAndExitTest)                  \
            if (!condition) PanicIfReached();                                                                \
    } while (0)

#define REQUIRE(...)                                                                                         \
    tests::Check(tester, !!(__VA_ARGS__), #__VA_ARGS__, tests::FailureAction::FailAndExitTest)
#define REQUIRE_OP()                     REQUIRE_HELPER(a, p, op, FailAndExitTest)
#define REQUIRE_EQ(a, b)                 REQUIRE_HELPER(a, b, ==, FailAndExitTest)
#define REQUIRE_NEQ(a, b)                REQUIRE_HELPER(a, b, !=, FailAndExitTest)
#define REQUIRE_LT(a, b)                 REQUIRE_HELPER(a, b, <, FailAndExitTest)
#define REQUIRE_LTE(a, b)                REQUIRE_HELPER(a, b, <=, FailAndExitTest)
#define REQUIRE_GT(a, b)                 REQUIRE_HELPER(a, b, >, FailAndExitTest)
#define REQUIRE_GTE(a, b)                REQUIRE_HELPER(a, b, >=, FailAndExitTest)
#define REQUIRE_APPROX_EQ(a, b, epsilon) REQUIRE_APPROX_EQ_HELPER(a, b, epsilon, FailAndExitTest)
#define REQUIRE_UNWRAP(expr)                                                                                 \
    ({                                                                                                       \
        auto outcome = expr;                                                                                 \
        if (outcome.HasError())                                                                              \
            tests::Check(tester,                                                                             \
                         false,                                                                              \
                         ::Format(tester.scratch_arena, "ErrorCodeOr has an error: {}", outcome.Error()),    \
                         tests::FailureAction::FailAndExitTest);                                             \
        outcome.ReleaseValue();                                                                              \
    })
#define REQUIRE_DEREF(ptr)                                                                                   \
    ({                                                                                                       \
        auto ptr_require_deref = ptr;                                                                        \
        if (!ptr_require_deref) {                                                                            \
            tests::Check(tester, false, #ptr " is null", tests::FailureAction::FailAndExitTest);             \
        }                                                                                                    \
        *ptr_require_deref;                                                                                  \
    })

#define CHECK(...) tests::Check(tester, !!(__VA_ARGS__), #__VA_ARGS__, tests::FailureAction::FailAndContinue)
#define CHECK_OP(a, op, b)             REQUIRE_HELPER(a, b, op, FailAndContinue)
#define CHECK_EQ(a, b)                 REQUIRE_HELPER(a, b, ==, FailAndContinue)
#define CHECK_NEQ(a, b)                REQUIRE_HELPER(a, b, !=, FailAndContinue)
#define CHECK_LT(a, b)                 REQUIRE_HELPER(a, b, <, FailAndContinue)
#define CHECK_LTE(a, b)                REQUIRE_HELPER(a, b, <=, FailAndContinue)
#define CHECK_GT(a, b)                 REQUIRE_HELPER(a, b, >, FailAndContinue)
#define CHECK_GTE(a, b)                REQUIRE_HELPER(a, b, >=, FailAndContinue)
#define CHECK_APPROX_EQ(a, b, epsilon) REQUIRE_APPROX_EQ_HELPER(a, b, epsilon, FailAndContinue)

#define CHECK_PANICS(...)                                                                                    \
    {                                                                                                        \
        auto initial_panic_hook = GetPanicHook();                                                            \
        SetPanicHook([](const char*, SourceLocation, uintptr) {});                                           \
        bool panicked = false;                                                                               \
        try {                                                                                                \
            __VA_ARGS__;                                                                                     \
        } catch (PanicException) {                                                                           \
            panicked = true;                                                                                 \
            ResetPanic();                                                                                    \
        }                                                                                                    \
        SetPanicHook(initial_panic_hook);                                                                    \
        tests::Check(tester, panicked, "Expected to panic", tests::FailureAction::FailAndContinue);          \
    }

#define TEST_FAILED(format, ...)                                                                             \
    tests::Check(tester,                                                                                     \
                 false,                                                                                      \
                 ::Format(tester.scratch_arena, format, ##__VA_ARGS__),                                      \
                 tests::FailureAction::FailAndExitTest)

#define LOG_WARNING(...)                                                                                     \
    tests::Check(tester,                                                                                     \
                 false,                                                                                      \
                 ::Format(tester.scratch_arena, __VA_ARGS__),                                                \
                 tests::FailureAction::LogWarningAndContinue)

// The name doesn't have to be a string literal, it any runtime string.
#define SUBCASE(name) if (auto CONCAT(subcase_, __COUNTER__) = tests::Subcase(tester, name))

// The text is formatted when CAPTURE runs and is printed for any failure while the capture is in scope.
#define CAPTURE(value_to_capture)                                                                            \
    tests::CaptureScope CONCAT(capture_scope_, __COUNTER__) {                                                \
        tester, ::Format(tester.capture_arena, "{} := {}", #value_to_capture, value_to_capture)              \
    }

#if !PRODUCTION_BUILD

#define REGISTER_TEST(func)     tests::RegisterTest(tester, func, #func)
#define TEST_REGISTRATION(name) void name([[maybe_unused]] tests::Tester& tester)

// clang-format off
#define TEST_CASE(func) \
    static tests::Result func([[maybe_unused]] tests::Tester &tester)
// clang-format on
//
#define TEST_CASE2(func) static tests::Result func(tests::Tester& tester)

#else

#define REGISTER_TEST(func)
#define TEST_REGISTRATION(name)                                                                              \
    template <typename Unused>                                                                               \
    void name(tests::Tester&)

#define TEST_CASE(func)                                                                                      \
    __attribute__((unused)) static tests::Result func([[maybe_unused]] tests::Tester& tester)

#endif
