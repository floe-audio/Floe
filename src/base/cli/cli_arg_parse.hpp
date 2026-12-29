// Copyright 2018-2025 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "base/diagnostics/logger.hpp"
#include "base/foundation/foundation.hpp"
#include "base/os/misc.hpp"

struct CommandLineArgDefinition {
    u32 id; // normally an enum, used for lookup
    String key; // long form, used as --key
    String description;
    String value_type; // for --help, e.g. path, time, num, depth
    bool required;
    int num_values; // 0 for no value, -1 for unlimited (repeats accumulate), else exact number (last one
                    // wins)
    char short_key {}; // optional single-character alias, used as -x. 0 means unset.
};

// Options that the parser handles itself, for every program and command. Not part of any tool's arg list.
constexpr CommandLineArgDefinition k_log_level_arg_def {
    .id = 0,
    .key = "log-level"_s,
    .description = "Minimum log level to print: debug, info, warning, error"_s,
    .value_type = "level"_s,
    .required = false,
    .num_values = 1,
};
constexpr CommandLineArgDefinition k_help_arg_def {
    .key = "help"_s,
    .description = "Print help and exit"_s,
    .short_key = 'h',
};
constexpr CommandLineArgDefinition k_version_arg_def {
    .key = "version"_s,
    .description = "Print the version and exit"_s,
};
constexpr auto k_implicit_arg_defs = Array {k_log_level_arg_def, k_help_arg_def, k_version_arg_def};

struct CommandLineArg {
    Optional<String> Value() const {
        ASSERT_EQ(info.num_values, 1);
        return was_provided && values.size ? Optional<String> {values[0]} : k_nullopt;
    }
    CommandLineArgDefinition const& info;
    Span<String> values; // empty if no values given
    bool was_provided;
};

// args straight from main()
struct ArgsCstr {
    int size;
    char const* const* args; // remember the first arg is the program name
};

struct PositionalArgDefinition {
    String name; // e.g. "output-dir"
    String description;
    bool required = true; // optional ones must come after all required ones
    bool repeats = false; // takes every remaining positional, so must be last
};

struct ParsedCommandLine {
    Span<CommandLineArg> args; // same size and order as the definitions, was_provided = false if not given
    Span<String> positionals; // in the order given; every required one is present
};

constexpr usize k_help_width = 100;

// Breaks lines at spaces to fit k_help_width, indenting all but the first line; the caller has already
// written up to the indent on that one. Ends with a newline.
ErrorCodeOr<void> PrintWrapped(Writer& writer, String text, usize indent);

ErrorCodeOr<void> PrintUsage(Writer& writer,
                             String exe_name,
                             String description,
                             Span<CommandLineArgDefinition const> args,
                             Span<CommandLineArgDefinition const> implicit_args = {},
                             Span<PositionalArgDefinition const> positionals = {});

Span<String> ArgsToStringsSpan(Arena& arena, ArgsCstr args, bool include_program_name);

namespace detail {

enum class ArgType : u8 { Short, Long, None };

PUBLIC constexpr bool IsHelpKey(String key) { return key == "help"_s || key == "h"_s; }

struct KeyVal {
    String key;
    String value;
};

} // namespace detail

// Supports things like:
// "-a", "-a=value", "--arg value", "--arg=value", "--arg value1 value2"
// Positional args (non-flag args appearing before any flag) are collected into positionals_out if non-null,
// and silently dropped otherwise. Positional args appearing after a flag are consumed as that flag's values,
// since flags greedily collect values until the next flag; callers wanting positionals must therefore place
// them before any flag on the command line. (This function is arity-unaware; ParseCommandLineArgs supports
// GNU-style mixing of positionals and flags.)
HashTable<String, Span<String>>
ArgsToKeyValueTable(Arena& arena, Span<String const> args, ArrayList<String>* positionals_out = nullptr);

HashTable<String, Span<String>>
ArgsToKeyValueTable(Arena& arena, ArgsCstr args, ArrayList<String>* positionals_out = nullptr);

enum class CliError : u8 {
    InvalidArguments,
    HelpRequested,
    VersionRequested,
};
extern ErrorCodeCategory const g_cli_error_code_category;
PUBLIC ErrorCodeCategory const& ErrorCategoryForEnum(CliError) { return g_cli_error_code_category; }

struct ImplicitArgDefsOptions {
    bool log_level;
    bool help;
    bool version;
};

struct ParseCommandLineArgsOptions {
    bool handle_help_option = true;
    bool print_usage_on_error = true;
    bool handle_log_level_option = true; // intercepts --log-level and calls SetLogLevel
    String description {};
    String version {}; // if present will be printed on --version
    Span<PositionalArgDefinition const> positionals {};
};

ErrorCodeOr<ParsedCommandLine> ParseCommandLineArgs(Writer& writer,
                                                    Arena& arena,
                                                    String program_name,
                                                    Span<String const> args,
                                                    Span<CommandLineArgDefinition const> arg_defs,
                                                    ParseCommandLineArgsOptions options = {});

ErrorCodeOr<ParsedCommandLine> ParseCommandLineArgs(Writer& writer,
                                                    Arena& arena,
                                                    ArgsCstr args,
                                                    Span<CommandLineArgDefinition const> arg_defs,
                                                    ParseCommandLineArgsOptions options = {});

ValueOrError<ParsedCommandLine, int>
ParseCommandLineArgsStandard(Arena& arena,
                             ArgsCstr args,
                             Span<CommandLineArgDefinition const> arg_defs,
                             ParseCommandLineArgsOptions options = {
                                 .handle_help_option = true,
                                 .print_usage_on_error = true,
                             });

// Subcommand support.
//
// Layered on top of ParseCommandLineArgs without modifying it. The first non-flag arg is treated
// as the verb; everything after it is forwarded to the per-verb arg defs unchanged. Each verb is
// parsed by an unmodified call into ParseCommandLineArgs, so per-verb `--help`, `--version`,
// `--log-level`, positionals, and validation all behave exactly as for a flat CLI.
//
// Help routing:
//   <exe>                 -> error with a usage hint, returns InvalidArguments (missing command),
//                            unless there's a default_command
//   <exe> --help          -> top-level help, returns HelpRequested. Also: -h, help
//   <exe> <verb> --help   -> per-verb help, returns HelpRequested. Also: <verb> -h, help <verb>
//   <exe> --version       -> prints version, returns VersionRequested
//
// The options that the parser handles itself (k_implicit_arg_defs) are accepted before the verb too.
struct CommandLineSubcommand {
    u32 id; // normally an enum, matches the verb's index
    String name; // verb token, e.g. "inspect"
    String description; // one-liner shown in top-level help; also used as the per-verb help description
    Span<CommandLineArgDefinition const> args; // built with MakeCommandLineArgDefs
    Span<PositionalArgDefinition const> positionals {};
};

constexpr String k_help_command_name = "help"_s;

struct ParsedSubcommand {
    u32 id;
    Span<CommandLineArg> args;
    Span<String> positionals;
};

struct ParseSubcommandsOptions {
    String description {}; // top-level (printed above the command list)
    String version {};
    bool handle_log_level_option = true;
    bool print_usage_on_error = true;
    String default_command {}; // name of the command to use when none is given, else one is required
};

ErrorCodeOr<void> PrintSubcommandsUsage(Writer& writer,
                                        String exe_name,
                                        String description,
                                        Span<CommandLineSubcommand const> subs,
                                        Span<CommandLineArgDefinition const> implicit_args = {},
                                        String default_command = {});

ErrorCodeOr<ParsedSubcommand> ParseCommandLineSubcommands(Writer& writer,
                                                          Arena& arena,
                                                          ArgsCstr argv,
                                                          Span<CommandLineSubcommand const> subs,
                                                          ParseSubcommandsOptions options = {});

ValueOrError<ParsedSubcommand, int>
ParseCommandLineSubcommandsStandard(Arena& arena,
                                    ArgsCstr argv,
                                    Span<CommandLineSubcommand const> subs,
                                    ParseSubcommandsOptions options = {});

// Typed access to an option that takes one value: k_nullopt if it wasn't given, or an exit code if its value
// isn't valid (after writing a message).

ValueOrError<Optional<s64>, int>
IntArgValue(CommandLineArg const& arg, s64 min, s64 max, Writer writer = StdWriter(StdStream::Err));

ValueOrError<Optional<f64>, int>
FloatArgValue(CommandLineArg const& arg, f64 min, f64 max, Writer writer = StdWriter(StdStream::Err));

// Returns the index of the choice.
ValueOrError<Optional<usize>, int> ChoiceArgValue(CommandLineArg const& arg,
                                                  Span<String const> choices,
                                                  Writer writer = StdWriter(StdStream::Err));

// Compile-time helper that ensures command line arg definitions exactly match an enum. Allowing for easy
// lookup.
template <EnumWithCount EnumType, usize N>
consteval Array<CommandLineArgDefinition, N> MakeCommandLineArgDefs(CommandLineArgDefinition (&&a)[N]) {
    auto args = ArrayT(a);

    if (args.size != ToInt(EnumType::Count))
        throw "MakeCommandLineArgDefs: size of array doesn't match enum count";

    for (auto const [arg_index, arg] : Enumerate(args)) {
        if (arg.id != (u32)arg_index) throw "MakeCommandLineArgDefs: id is out of order with enum value";
        if (!arg.key.size) throw "MakeCommandLineArgDefs: key is empty";
        if (!arg.description.size) throw "MakeCommandLineArgDefs: description is empty";
        if (arg.num_values != 0 && !arg.value_type.size) throw "MakeCommandLineArgDefs: value_type is empty";
        if (detail::IsHelpKey(arg.key) || arg.short_key == 'h')
            throw "MakeCommandLineArgDefs: 'help' and 'h' are reserved";
        if (arg.short_key && !IsAlpha(arg.short_key))
            throw "MakeCommandLineArgDefs: short_key must be a letter, so that negative numbers are values";

        for (auto const& other_arg : args) {
            if (&arg == &other_arg) continue;
            if (arg.key == other_arg.key) throw "MakeCommandLineArgDefs: duplicate key";
            if (arg.short_key && arg.short_key == other_arg.short_key)
                throw "MakeCommandLineArgDefs: duplicate short_key";
        }
    }

    return args;
}

template <EnumWithCount EnumType, usize N>
consteval Array<CommandLineSubcommand, N> MakeSubcommands(CommandLineSubcommand (&&a)[N]) {
    auto subs = ArrayT(a);

    if (subs.size != ToInt(EnumType::Count)) throw "MakeSubcommands: size of array doesn't match enum count";

    for (auto const [sub_index, sub] : Enumerate(subs)) {
        if (sub.id != (u32)sub_index) throw "MakeSubcommands: id is out of order with enum value";
        if (!sub.name.size) throw "MakeSubcommands: name is empty";
        if (!sub.description.size) throw "MakeSubcommands: description is empty";
        if (sub.name[0] == '-') throw "MakeSubcommands: name looks like an option";
        if (sub.name == k_help_command_name) throw "MakeSubcommands: 'help' is reserved";

        for (auto const [positional_index, positional] : Enumerate(sub.positionals)) {
            if (!positional_index) continue;
            auto const& previous = sub.positionals[positional_index - 1];
            if (previous.repeats) throw "MakeSubcommands: only the last positional can repeat";
            if (!previous.required && positional.required)
                throw "MakeSubcommands: required positionals must come before optional ones";
        }

        for (auto const& other : subs) {
            if (&sub == &other) continue;
            if (sub.name == other.name) throw "MakeSubcommands: duplicate name";
        }
    }

    return subs;
}

// NOTE: not necessary if you created args with MakeCommandLineArgDefs - you can just use array indexing
PUBLIC constexpr CommandLineArg const* LookupArg(Span<CommandLineArg const> args, auto id) {
    auto index = FindIf(args, [&](auto const& arg) { return arg.info.id == (u32)id; });
    if (index) return &args[*index];
    return nullptr;
}
