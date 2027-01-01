This is the Floe repo, a open source sample library platform (audio plugin) written in C++, using Zig as the build system.
- Linux, Windows, macOS
- CLAP plugin at its core - using clap-wrapper third-party lib for VST3/AU versions
- We manage a nix flake devshell as our build/dev environment
- `develop` is the branch to work from: base branches, worktrees and PRs on it. Almost never `main`

Commands - run via `nix develop --command`:
- Quick compile check: `zb`. (friendly wrapper around zig build)
- Build + run tests: `zig build test`. To run only some, add `-- --filter=json` after it: this matches part of a test's name or source file name, ignoring case, and can be repeated
- Test results as JSON lines: `zig build test -- --json-output-path=out.jsonl`
- Compile for hot-reload: `zig build install:clap`. (when developing, Floe runs as a standalone that hot-reloads the CLAP plugin for instant user testing)
- Format: `zig build script:format`
- Add `-Dtargets=linux` for cross-compilation. (or `windows`, `mac_arm`, `mac_x86` - omit for native OS)

Repo knowledge base:
- Refer to relevant markdown primers in `knowledge/` before doing complex tasks.

C++ style:
- No C++ STL/standard library.
- Minimal comments. Use them for section markers or notes not-evident from reading code. Prefer renaming variables/functions to be clearer/longer over comments.
- Write in a Zig-like style: closer to modern C than C++.
- Headers are for declarations; bodies go in the .cpp unless templated, constexpr, tiny or hot.
- Liberally use ASSERT macros (or ASSERT_HOT if the codepath is known to be hot).
- Prefer plain structs; only use RAII when the win is big
- Naming convention: `.clang-tidy` readability-identifier-naming.
- Enums: use switch statements rather than ifs for compile-time exhaustiveness checking. Avoid 'default' case unless really needed. Specify enum size types (typically ` : u8`).
- Where needed, use Clang/GCC 'statement expressions' to initialise a variable to a const to avoid function-wide mutability and unclear encapsulation.
- Always use `auto` type if possible - also for template function arguments instead of template <typename Type> above.
- Prefer `Range` over C-style for loops: `for (auto index : Range(10))`.
- Prefer names such as `step_index` over `i` or `j`. `mix_01` over `r`.
- Don't use anonymous namespaces, prefer static functions
- Utilise pure functions. Reduce the number of state-mutating functions.
- Consider using the 'options/args/context struct' pattern along with designated initialiser syntax instead of lots of function arguments.
- Avoid: copying around arrays/strings/data needlessly, new/delete & malloc/free - prefer designing systems around group lifetimes and arenas
- Use the minimal data structure that's needed for a task: for instance use plain spans, Array, buffers, arena Alloc() before reaching for ArrayList, OwnedSpan, etc.

Repo overview:
- `src/`: complete Floe code. Libraries stack `base` (nothing Floe-specific) → `shared` (used by the plugin and tools) → `plugin`; includes only point down. Binaries: `standalone`, `tools`, `windows_installer`, `tests`. A folder holds either files or subfolders, not both
- `website/`: Docusaurus website. 2 channels: stable (`versioned_docs` subdir) and beta (regular docs subdir). We run `zig build script:website-promote-beta-to-stable` to transfer everything from beta to stable.

Tests:
Write tests. We use our own test framework (similar to Catch2): src/base/testing/test_framework.hpp. Tests live in the same cpp file as the implementation. Write a test case with TEST_CASE(TestName). Then use TEST_REGISTRATION(RegisterMyTests), inside that use REGISTER_TEST(TestName), finally add this registration function to src/tests/tests_main.cpp.

Logging:
Use `LogDebug`, `LogInfo`, `LogWarning` and `LogError` from `src/base/diagnostics/logger.hpp`, or `ReportError` if we'd want it sent to Sentry.
- Info and above are included in Sentry reports and user feedback: never log file paths, names of things the user made, or other personal information. Debug can have anything; it's off by default in production builds.
- Never log regularly from the audio thread, or every GUI frame.
- Production builds do no file writing on the thread that logs: messages queue in memory and the polling thread writes them about once a second (`WriteQueuedLogMessages`). Development builds write each message straight away.
- Logs go to stderr (not in production builds) and to a file in the Logs folder: `~/.local/state/Floe/Logs`, `~/Library/Logs/Floe` or `%LOCALAPPDATA%\Floe\Logs`. Each process has its own file, named `<date>_<time>_<unique>.log` after when it started. Most recently written: `ls -t ~/.local/state/Floe/Logs/*.log | head -1`. Set `FLOE_HOME=<dir>` to run with a separate `<dir>/Logs`.
- Line format: `[<date> <time> <module> <level> <thread> #<instance>] <message>`. For one plugin instance: `grep '#3\]'`. No `#` means the code is shared by all instances. Module names are in `ModuleNameString`.
- Set the level with `FLOE_LOG_LEVEL=debug|info|warning|error`, which works for plugins and production builds too, or `--log-level` for our command-line tools.

Benchmarks:
`zb install:all -Dbuild-mode=performance_profiling`, then use `hyperfine './zig-out/bin/floe-benchmarks --filter=Name'`. Use `./zig-out/bin/floe-benchmarks --list` to see available benchmarks. Define benchmarks with `BENCHMARK_REGISTRATION`/`REGISTER_BENCHMARK` in the same cpp file as the code, then add the registration function to `src/tests/benchmarks_main.cpp`. API: `src/base/testing/benchmark_framework.hpp`.

Compile times:
`rm -rf .zig-cache/tmp/*.json; zig build install:clap -Dtime-trace` writes Clang `-ftime-trace` JSON for each source file to `.zig-cache/tmp/*.json`. Only files that actually recompile get one. Sum events across files to find hotspots: `Total *` events for overall phases, `Source` (begin/end pairs) for headers, `EvaluateAsInitializer` for constexpr variables. Avoid constexpr tables in widely-included headers: declare them `extern` and define them in a cpp file. `foundation.hpp` is precompiled (`buildFoundationPch` in `build.zig`), except in production builds. `-Dprecompiled-headers=false` turns that off: use it to check that a file includes everything it needs, or when tracing headers.
