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
PUBLIC ErrorCodeOr<void> PrintWrapped(Writer& writer, String text, usize indent) {
    ASSERT(indent < k_help_width);
    auto const max_width = k_help_width - indent;

    auto const line_size = [max_width](String line) {
        if (line.size <= max_width) return line.size;
        auto const leading_spaces = line.size - WhitespaceStrippedStart(line).size;
        for (usize pos = max_width; pos > leading_spaces; --pos)
            if (line[pos] == ' ') return pos;
        return Find(line, ' ', Max(max_width, leading_spaces)).ValueOr(line.size);
    };

    bool is_first_line = true;
    usize cursor = 0;
    while (auto const source_line = SplitWithIterator(text, cursor, '\n')) {
        auto remaining = *source_line;
        do {
            if (!is_first_line) {
                TRY(writer.WriteChar('\n'));
                if (remaining.size) TRY(writer.WriteCharRepeated(' ', indent));
            }
            is_first_line = false;
            auto const size = line_size(remaining);
            TRY(writer.WriteChars(remaining.SubSpan(0, size)));
            remaining = WhitespaceStrippedStart(remaining.SubSpan(size));
        } while (remaining.size);
    }
    return writer.WriteChar('\n');
}

PUBLIC ErrorCodeOr<void>
PrintUsageLine(Writer& writer, String exe_name, Span<PositionalArgDefinition const> positionals = {}) {
    TRY(FormatToWriter(writer, "Usage: {}", exe_name));
    for (auto const& positional : positionals)
        TRY(FormatToWriter(writer,
                           " {}<{}>{}{}",
                           positional.required ? ""_s : "["_s,
                           positional.name,
                           positional.repeats ? "..."_s : ""_s,
                           positional.required ? ""_s : "]"_s));
    TRY(FormatToWriter(writer, " [OPTIONS]\n"));
    return k_success;
}

PUBLIC ErrorCodeOr<void>
PrintSubcommandsUsageLine(Writer& writer, String exe_name, bool has_default_command) {
    return FormatToWriter(writer,
                          "Usage: {} {} [OPTIONS]\n",
                          exe_name,
                          has_default_command ? "[<command>]"_s : "<command>"_s);
}

PUBLIC ErrorCodeOr<void> PrintHelpHint(Writer& writer, String exe_name) {
    return FormatToWriter(writer, "Try '{} --help' for more information.\n", exe_name);
}

PUBLIC ErrorCodeOr<void> CountBytesSink(void* count, Span<u8 const> bytes) {
    *(usize*)count += bytes.size;
    return k_success;
}

PUBLIC ErrorCodeOr<void> PrintArgKeyAndValues(Writer& writer, CommandLineArgDefinition const& arg) {
    if (arg.short_key)
        TRY(FormatToWriter(writer, "  -{}, --{}", arg.short_key, arg.key));
    else
        TRY(FormatToWriter(writer, "      --{}", arg.key));

    if (arg.num_values == -1) return FormatToWriter(writer, " <{}>...", arg.value_type);
    for (auto const _ : Range(arg.num_values))
        TRY(FormatToWriter(writer, " <{}>", arg.value_type));
    return k_success;
}

PUBLIC usize ArgKeyAndValuesSize(CommandLineArgDefinition const& arg) {
    usize size = 0;
    auto writer = WriterForSink<&CountBytesSink>(&size);
    auto _ = PrintArgKeyAndValues(writer, arg);
    return size;
}

PUBLIC usize ArgDescriptionColumn(Span<CommandLineArgDefinition const> args) {
    usize column = 0;
    for (auto const& arg : args)
        column = Max(column, ArgKeyAndValuesSize(arg) + 2);
    return column;
}

PUBLIC ErrorCodeOr<void>
PrintArgDefinition(Writer& writer, CommandLineArgDefinition const& arg, usize description_column) {
    TRY(PrintArgKeyAndValues(writer, arg));
    TRY(writer.WriteCharRepeated(' ', description_column - ArgKeyAndValuesSize(arg)));
    return PrintWrapped(writer, arg.description, description_column);
}

PUBLIC ErrorCodeOr<void> PrintUsage(Writer& writer,
                                    String exe_name,
                                    String description,
                                    Span<CommandLineArgDefinition const> args,
                                    Span<CommandLineArgDefinition const> implicit_args = {},
                                    Span<PositionalArgDefinition const> positionals = {}) {
    if (description.size) {
        TRY(PrintWrapped(writer, description, 0));
        TRY(writer.WriteChar('\n'));
    }

    TRY(PrintUsageLine(writer, exe_name, positionals));

    if (positionals.size) {
        usize max_name_size = 0;
        for (auto const& positional : positionals)
            max_name_size = Max(max_name_size, positional.name.size);

        TRY(FormatToWriter(writer, "\nPositional arguments:\n"));
        for (auto const& positional : positionals) {
            TRY(FormatToWriter(writer, "  <{}>", positional.name));
            TRY(writer.WriteCharRepeated(' ', max_name_size - positional.name.size + 2));
            TRY(PrintWrapped(writer, positional.description, max_name_size + 6));
        }
    }

    auto const description_column = Max(ArgDescriptionColumn(args), ArgDescriptionColumn(implicit_args));

    if (FindIf(args, [](auto const& arg) { return arg.required; })) {
        TRY(FormatToWriter(writer, "\nRequired arguments:\n"));
        for (auto const& arg : args)
            if (arg.required) TRY(PrintArgDefinition(writer, arg, description_column));
    }

    if (implicit_args.size || FindIf(args, [](auto const& arg) { return !arg.required; })) {
        TRY(FormatToWriter(writer, "\nOptional arguments:\n"));
        for (auto const& arg : args)
            if (!arg.required) TRY(PrintArgDefinition(writer, arg, description_column));
        for (auto const& arg : implicit_args)
            TRY(PrintArgDefinition(writer, arg, description_column));
    }

    return k_success;
}

PUBLIC Span<String> ArgsToStringsSpan(Arena& arena, ArgsCstr args, bool include_program_name) {
    ASSERT(args.size > 0);
    auto const argv_start_index = (usize)(include_program_name ? 0 : 1);
    auto const result_size = (usize)args.size - argv_start_index;
    if (!result_size) return {};
    auto result = arena.Alloc<String>(result_size);
    for (auto const result_index : Range(result_size))
        result[result_index] = FromNullTerminated(args.args[result_index + argv_start_index]);
    return result;
}

namespace detail {

enum class ArgType : u8 { Short, Long, None };

PUBLIC ArgType ClassifyArg(String arg) {
    if (arg.size < 2 || arg[0] != '-') return ArgType::None;
    if (arg[1] == '-') return arg.size > 2 ? ArgType::Long : ArgType::None;
    // Anything else is a value, notably negative numbers: "-6", "-.5", "-90dB".
    return IsAlpha(arg[1]) ? ArgType::Short : ArgType::None;
}

PUBLIC usize ArgPrefixSize(ArgType type) {
    switch (type) {
        case ArgType::Short: return 1;
        case ArgType::Long: return 2;
        case ArgType::None: return 0;
    }
    return 0;
}

PUBLIC constexpr bool IsHelpKey(String key) { return key == "help"_s || key == "h"_s; }

struct KeyVal {
    String key;
    String value;
};

PUBLIC KeyVal SplitKeyAndInlineValue(String arg) {
    if (auto const opt_index = Find(arg, '='))
        return KeyVal {arg.SubSpan(0, *opt_index), arg.SubSpan(*opt_index + 1)};
    return KeyVal {arg, ""_s};
}

// Writes a message and returns false if the level isn't valid.
PUBLIC ErrorCodeOr<bool> TrySetLogLevel(Writer& writer, String typed_option, String level_name) {
    if (!level_name.size) {
        TRY(FormatToWriter(writer, "Option {} requires a value\n", typed_option));
        return false;
    }
    auto const level = ParseLogLevelName(level_name);
    if (!level) {
        TRY(FormatToWriter(writer, "Unknown log level: {}\n", level_name));
        return false;
    }
    SetLogLevel(*level);
    return true;
}

} // namespace detail

// Supports things like:
// "-a", "-a=value", "--arg value", "--arg=value", "--arg value1 value2"
// Positional args (non-flag args appearing before any flag) are collected into positionals_out if non-null,
// and silently dropped otherwise. Positional args appearing after a flag are consumed as that flag's values,
// since flags greedily collect values until the next flag; callers wanting positionals must therefore place
// them before any flag on the command line. (This function is arity-unaware; ParseCommandLineArgs supports
// GNU-style mixing of positionals and flags.)
PUBLIC HashTable<String, Span<String>>
ArgsToKeyValueTable(Arena& arena, Span<String const> args, ArrayList<String>* positionals_out = nullptr) {
    DynamicHashTable<String, Span<String>> result {arena};
    String current_key {};
    ArrayList<String> current_values {};

    for (auto const arg_index : Range(args.size)) {
        if (auto const type = detail::ClassifyArg(args[arg_index]); type != detail::ArgType::None) {
            auto const arg = args[arg_index].SubSpan(detail::ArgPrefixSize(type));
            auto const [key, value] = detail::SplitKeyAndInlineValue(arg);

            if (key != current_key) {
                // it's a new key, flush the values of the previous
                if (current_key.size) result.Insert(current_key, ToOwnedSpan(current_values, arena));
                current_key = key;
            }

            if (value.size) Append(current_values, arena, value);
        } else {
            if (current_key.size)
                Append(current_values, arena, args[arg_index]);
            else if (positionals_out)
                Append(*positionals_out, arena, args[arg_index]);
        }
    }

    if (current_key.size) result.Insert(current_key, ToOwnedSpan(current_values, arena));

    return result.ToOwnedTable();
}

PUBLIC HashTable<String, Span<String>>
ArgsToKeyValueTable(Arena& arena, ArgsCstr args, ArrayList<String>* positionals_out = nullptr) {
    return ArgsToKeyValueTable(arena, ArgsToStringsSpan(arena, args, false), positionals_out);
}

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

PUBLIC BoundedArray<CommandLineArgDefinition, 3> ImplicitArgDefs(ImplicitArgDefsOptions options) {
    BoundedArray<CommandLineArgDefinition, 3> result {};
    if (options.log_level) Append(result, k_log_level_arg_def);
    if (options.help) Append(result, k_help_arg_def);
    if (options.version) Append(result, k_version_arg_def);
    return result;
}

struct ParseCommandLineArgsOptions {
    bool handle_help_option = true;
    bool print_usage_on_error = true;
    bool handle_log_level_option = true; // intercepts --log-level and calls SetLogLevel
    String description {};
    String version {}; // if present will be printed on --version
    Span<PositionalArgDefinition const> positionals {};
};

PUBLIC ErrorCodeOr<ParsedCommandLine> ParseCommandLineArgs(Writer& writer,
                                                           Arena& arena,
                                                           String program_name,
                                                           Span<String const> args,
                                                           Span<CommandLineArgDefinition const> arg_defs,
                                                           ParseCommandLineArgsOptions options = {}) {
    auto const implicit_args = ImplicitArgDefs({
        .log_level = options.handle_log_level_option,
        .help = options.handle_help_option,
        .version = options.version.size != 0,
    });

    auto error = [&](CliError e) -> ErrorCode {
        if (options.print_usage_on_error) {
            TRY(PrintUsageLine(writer, program_name, options.positionals));
            TRY(PrintHelpHint(writer, program_name));
        }
        return ErrorCode {e};
    };

    auto result = arena.Alloc<CommandLineArg>(arg_defs.size);
    for (auto const arg_index : Range(arg_defs.size)) {
        PLACEMENT_NEW(&result[arg_index])
        CommandLineArg {
            .info = arg_defs[arg_index],
            .values = {},
            .was_provided = false,
        };
    }

    ArrayList<String> positionals {};
    bool end_of_flags = false; // true after seeing "--"
    usize cursor = 0;
    while (cursor < args.size) {
        auto const cur = args[cursor];

        if (!end_of_flags && cur == "--"_s) {
            end_of_flags = true;
            ++cursor;
            continue;
        }

        auto const type = end_of_flags ? detail::ArgType::None : detail::ClassifyArg(cur);
        if (type == detail::ArgType::None) {
            if (cur.size == 0) {
                TRY(FormatToWriter(writer, "Positional arguments must be non-empty\n"));
                return error(CliError::InvalidArguments);
            }
            Append(positionals, arena, cur);
            ++cursor;
            continue;
        }

        auto const stripped = cur.SubSpan(detail::ArgPrefixSize(type));
        auto const [key, inline_value] = detail::SplitKeyAndInlineValue(stripped);
        auto const typed_option = cur.SubSpan(0, detail::ArgPrefixSize(type) + key.size);
        ++cursor;

        if (options.handle_help_option && detail::IsHelpKey(key)) {
            TRY(PrintUsage(writer,
                           program_name,
                           options.description,
                           arg_defs,
                           implicit_args,
                           options.positionals));
            return ErrorCode {CliError::HelpRequested};
        }

        if (options.version.size && key == "version") {
            TRY(FormatToWriter(writer, "Version {}\n", options.version));
            return ErrorCode {CliError::VersionRequested};
        }

        bool const is_log_level = options.handle_log_level_option && key == k_log_level_arg_def.key;

        Optional<usize> def_index;
        int expected_num_values = 0;
        if (is_log_level) {
            expected_num_values = k_log_level_arg_def.num_values;
        } else {
            def_index = FindIf(arg_defs, [&](auto const& arg) {
                if (arg.key == key) return true;
                if (arg.short_key && key.size == 1 && key[0] == arg.short_key) return true;
                return false;
            });
            if (!def_index) {
                TRY(FormatToWriter(writer, "Unknown option: {}\n", typed_option));
                return error(CliError::InvalidArguments);
            }
            expected_num_values = arg_defs[*def_index].num_values;
        }

        // Collect values
        ArrayList<String> values {};
        if (inline_value.size) Append(values, arena, inline_value);

        if (expected_num_values == -1) {
            // greedy: consume non-flag args until next flag or "--"
            while (cursor < args.size) {
                if (args[cursor] == "--"_s) break;
                if (detail::ClassifyArg(args[cursor]) != detail::ArgType::None) break;
                Append(values, arena, args[cursor]);
                ++cursor;
            }
        } else if (expected_num_values > 0) {
            // consume up to N non-flag args (subtracting any inline value already collected)
            auto needed = (usize)expected_num_values - Min((usize)expected_num_values, values.size);
            while (needed > 0 && cursor < args.size) {
                if (args[cursor] == "--"_s) break;
                if (detail::ClassifyArg(args[cursor]) != detail::ArgType::None) break;
                Append(values, arena, args[cursor]);
                ++cursor;
                --needed;
            }
        }

        if (is_log_level) {
            if (!TRY(detail::TrySetLogLevel(writer, typed_option, values.size ? values[0] : ""_s)))
                return error(CliError::InvalidArguments);
            continue;
        }

        auto const& arg = arg_defs[*def_index];
        if (arg.num_values == 0 && key.size != stripped.size) {
            TRY(FormatToWriter(writer, "Option {} doesn't take a value\n", typed_option));
            return error(CliError::InvalidArguments);
        }
        if (arg.num_values != 0 && !values.size) {
            TRY(FormatToWriter(
                writer,
                "Option {} requires {} value\n",
                typed_option,
                arg.num_values == 1
                    ? "a"_s
                    : ((arg.num_values == -1) ? "at least one"_s : String(IntToString(arg.num_values)))));
            return error(CliError::InvalidArguments);
        }
        if (arg.num_values > 0 && (int)values.size != arg.num_values) {
            TRY(FormatToWriter(writer,
                               "Option {} requires {} value(s), got {}\n",
                               typed_option,
                               arg.num_values,
                               values.size));
            return error(CliError::InvalidArguments);
        }
        if (FindIf(values, [](String value) { return value.size == 0; })) {
            TRY(FormatToWriter(writer, "Option {} requires non-empty values\n", typed_option));
            return error(CliError::InvalidArguments);
        }

        auto& arg_result = result[*def_index];
        if (arg.num_values == -1) PrependSpan(values, arena, arg_result.values);
        arg_result.values = ToOwnedSpan(values, arena);
        arg_result.was_provided = true;
    }

    for (auto const arg_index : Range(arg_defs.size))
        if (arg_defs[arg_index].required && !result[arg_index].was_provided) {
            TRY(FormatToWriter(writer, "Required arg --{} not provided\n", arg_defs[arg_index].key));
            return error(CliError::InvalidArguments);
        }

    auto const positional_defs = options.positionals;
    if (positionals.size < positional_defs.size && positional_defs[positionals.size].required) {
        auto const& missing = positional_defs[positionals.size];
        TRY(FormatToWriter(writer, "Missing argument: <{}>\n", missing.name));
        auto const greedy_index = FindIf(result, [](CommandLineArg const& arg) {
            return arg.was_provided && arg.info.num_values == -1;
        });
        if (greedy_index)
            TRY(FormatToWriter(
                writer,
                "Note: --{} takes every value that follows it. Put <{}> before it, or after '--'.\n",
                result[*greedy_index].info.key,
                missing.name));
        return error(CliError::InvalidArguments);
    }
    bool const is_unlimited = positional_defs.size && Last(positional_defs).repeats;
    if (positionals.size > positional_defs.size && !is_unlimited) {
        TRY(FormatToWriter(writer, "Unexpected argument: {}\n", positionals[positional_defs.size]));
        return error(CliError::InvalidArguments);
    }

    return ParsedCommandLine {.args = result, .positionals = ToOwnedSpan(positionals, arena)};
}

PUBLIC ErrorCodeOr<ParsedCommandLine> ParseCommandLineArgs(Writer& writer,
                                                           Arena& arena,
                                                           ArgsCstr args,
                                                           Span<CommandLineArgDefinition const> arg_defs,
                                                           ParseCommandLineArgsOptions options = {}) {
    return ParseCommandLineArgs(writer,
                                arena,
                                path::Filename(FromNullTerminated(args.args[0])),
                                ArgsToStringsSpan(arena, args, false),
                                arg_defs,
                                options);
}

// Requested output (help, version) goes to stdout, errors go to stderr. Returns the exit code.
PUBLIC int PrintUnparsedOutcome(String output, ErrorCode error) {
    bool const was_requested = error == CliError::HelpRequested || error == CliError::VersionRequested;
    auto _ = StdPrint(was_requested ? StdStream::Out : StdStream::Err, output);
    return was_requested ? 0 : 1;
}

PUBLIC ValueOrError<ParsedCommandLine, int>
ParseCommandLineArgsStandard(Arena& arena,
                             ArgsCstr args,
                             Span<CommandLineArgDefinition const> arg_defs,
                             ParseCommandLineArgsOptions options = {
                                 .handle_help_option = true,
                                 .print_usage_on_error = true,
                             }) {
    AllocatingWriter output {arena};
    auto result = ParseCommandLineArgs(output.writer, arena, args, arg_defs, options);
    if (result.HasError()) return PrintUnparsedOutcome(output.WrittenString(), result.Error());
    return result.Value();
}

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

PUBLIC ErrorCodeOr<void> PrintSubcommandsUsage(Writer& writer,
                                               String exe_name,
                                               String description,
                                               Span<CommandLineSubcommand const> subs,
                                               Span<CommandLineArgDefinition const> implicit_args = {},
                                               String default_command = {}) {
    if (description.size) {
        TRY(PrintWrapped(writer, description, 0));
        TRY(writer.WriteChar('\n'));
    }
    TRY(PrintSubcommandsUsageLine(writer, exe_name, default_command.size));
    TRY(writer.WriteChar('\n'));
    TRY(FormatToWriter(writer, "Commands:\n"));

    usize max_name = 0;
    for (auto const& s : subs)
        max_name = Max(max_name, s.name.size);

    for (auto const& s : subs) {
        TRY(FormatToWriter(writer, "  {}", s.name));
        TRY(writer.WriteCharRepeated(' ', (max_name - s.name.size) + 2));
        TRY(PrintWrapped(writer, s.description, max_name + 4));
    }

    if (default_command.size)
        TRY(FormatToWriter(writer, "\nWithout a command, '{}' is used.\n", default_command));
    if (implicit_args.size) {
        TRY(FormatToWriter(writer, "\nOptions (before or after the command):\n"));
        for (auto const& arg : implicit_args)
            TRY(PrintArgDefinition(writer, arg, ArgDescriptionColumn(implicit_args)));
    }

    TRY(FormatToWriter(writer, "\nRun '{} <command> --help' for more information on a command.\n", exe_name));
    return k_success;
}

PUBLIC ErrorCodeOr<ParsedSubcommand> ParseCommandLineSubcommands(Writer& writer,
                                                                 Arena& arena,
                                                                 ArgsCstr argv,
                                                                 Span<CommandLineSubcommand const> subs,
                                                                 ParseSubcommandsOptions options = {}) {
    ASSERT(argv.size > 0);
    auto const program_name = path::Filename(FromNullTerminated(argv.args[0]));

    auto print_top_help = [&]() {
        return PrintSubcommandsUsage(writer,
                                     program_name,
                                     options.description,
                                     subs,
                                     ImplicitArgDefs({
                                         .log_level = options.handle_log_level_option,
                                         .help = true,
                                         .version = options.version.size != 0,
                                     }),
                                     options.default_command);
    };

    auto error = [&](CliError e) -> ErrorCode {
        if (options.print_usage_on_error) {
            TRY(PrintSubcommandsUsageLine(writer, program_name, options.default_command.size));
            TRY(PrintHelpHint(writer, program_name));
        }
        return ErrorCode {e};
    };

    auto args = Span<String const> {ArgsToStringsSpan(arena, argv, /*include_program_name=*/false)};

    while (args.size) {
        auto const type = detail::ClassifyArg(args[0]);
        if (type == detail::ArgType::None) break;
        auto const prefix_size = detail::ArgPrefixSize(type);
        auto const [key, inline_value] = detail::SplitKeyAndInlineValue(args[0].SubSpan(prefix_size));
        auto const typed_option = args[0].SubSpan(0, prefix_size + key.size);

        if (detail::IsHelpKey(key)) {
            TRY(print_top_help());
            return ErrorCode {CliError::HelpRequested};
        }
        if (options.version.size && key == k_version_arg_def.key) {
            TRY(FormatToWriter(writer, "Version {}\n", options.version));
            return ErrorCode {CliError::VersionRequested};
        }
        if (options.handle_log_level_option && key == k_log_level_arg_def.key) {
            args = args.SubSpan(1);
            auto level_name = inline_value;
            if (!level_name.size && args.size && detail::ClassifyArg(args[0]) == detail::ArgType::None) {
                level_name = args[0];
                args = args.SubSpan(1);
            }
            if (!TRY(detail::TrySetLogLevel(writer, typed_option, level_name)))
                return error(CliError::InvalidArguments);
            continue;
        }
        if (options.default_command.size) break;
        TRY(FormatToWriter(writer, "Unknown option: {}\n", typed_option));
        return error(CliError::InvalidArguments);
    }

    bool const has_command = args.size && detail::ClassifyArg(args[0]) == detail::ArgType::None;
    if (!has_command && !options.default_command.size) {
        TRY(FormatToWriter(writer, "A command is required\n"));
        return error(CliError::InvalidArguments);
    }

    auto const is_help_command = has_command && args[0] == k_help_command_name;
    if (is_help_command && args.size == 1) {
        TRY(print_top_help());
        return ErrorCode {CliError::HelpRequested};
    }

    auto const verb = ({
        String name = options.default_command;
        if (is_help_command)
            name = args[1];
        else if (has_command)
            name = args[0];
        name;
    });
    auto const sub_index = FindIf(subs, [&](auto const& s) { return s.name == verb; });
    if (!sub_index) {
        TRY(FormatToWriter(writer, "Unknown command: {}\n", verb));
        return error(CliError::InvalidArguments);
    }
    auto const& sub = subs[*sub_index];

    auto const sub_program_name = FormatJoin(arena, Array {program_name, " "_s, sub.name});
    auto const help_args = Array {"--help"_s};
    auto const after_verb =
        is_help_command ? Span<String const> {help_args} : args.SubSpan(has_command ? 1 : 0);

    auto result = TRY(ParseCommandLineArgs(writer,
                                           arena,
                                           sub_program_name,
                                           after_verb,
                                           sub.args,
                                           {
                                               .handle_help_option = true,
                                               .print_usage_on_error = options.print_usage_on_error,
                                               .handle_log_level_option = options.handle_log_level_option,
                                               .description = sub.description,
                                               .version = options.version,
                                               .positionals = sub.positionals,
                                           }));

    return ParsedSubcommand {.id = sub.id, .args = result.args, .positionals = result.positionals};
}

PUBLIC ValueOrError<ParsedSubcommand, int>
ParseCommandLineSubcommandsStandard(Arena& arena,
                                    ArgsCstr argv,
                                    Span<CommandLineSubcommand const> subs,
                                    ParseSubcommandsOptions options = {}) {
    AllocatingWriter output {arena};
    auto result = ParseCommandLineSubcommands(output.writer, arena, argv, subs, options);
    if (result.HasError()) return PrintUnparsedOutcome(output.WrittenString(), result.Error());
    return result.Value();
}

// Typed access to an option that takes one value: k_nullopt if it wasn't given, or an exit code if its value
// isn't valid (after writing a message).

PUBLIC ValueOrError<Optional<s64>, int>
IntArgValue(CommandLineArg const& arg, s64 min, s64 max, Writer writer = StdWriter(StdStream::Err)) {
    auto const text = arg.Value();
    if (!text) return Optional<s64> {};
    usize num_chars_read = 0;
    auto const value = ParseInt(*text, ParseIntBase::Decimal, &num_chars_read, false);
    if (value && num_chars_read == text->size && *value >= min && *value <= max) return value;
    auto _ = FormatToWriter(writer,
                            "Error: --{} must be a whole number from {} to {} (got '{}')\n",
                            arg.info.key,
                            min,
                            max,
                            *text);
    return 1;
}

PUBLIC ValueOrError<Optional<f64>, int>
FloatArgValue(CommandLineArg const& arg, f64 min, f64 max, Writer writer = StdWriter(StdStream::Err)) {
    auto const text = arg.Value();
    if (!text) return Optional<f64> {};
    usize num_chars_read = 0;
    auto const value = ParseFloat(*text, &num_chars_read);
    if (value && num_chars_read == text->size && *value >= min && *value <= max) return value;
    auto _ = FormatToWriter(writer,
                            "Error: --{} must be a number from {g} to {g} (got '{}')\n",
                            arg.info.key,
                            min,
                            max,
                            *text);
    return 1;
}

// Returns the index of the choice.
PUBLIC ValueOrError<Optional<usize>, int> ChoiceArgValue(CommandLineArg const& arg,
                                                         Span<String const> choices,
                                                         Writer writer = StdWriter(StdStream::Err)) {
    auto const text = arg.Value();
    if (!text) return Optional<usize> {};
    if (auto const index = Find(choices, *text)) return index;
    auto _ = FormatToWriter(writer, "Error: --{} must be one of:", arg.info.key);
    for (auto const [index, choice] : Enumerate(choices))
        _ = FormatToWriter(writer, "{} {}", index ? ","_s : ""_s, choice);
    _ = FormatToWriter(writer, " (got '{}')\n", *text);
    return 1;
}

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
