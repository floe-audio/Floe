// Copyright 2025 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "cli_arg_parse.hpp"

#include "base/testing/test_framework.hpp"

ErrorCodeOr<void> PrintWrapped(Writer& writer, String text, usize indent) {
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

static ErrorCodeOr<void>
PrintUsageLine(Writer& writer, String exe_name, Span<PositionalArgDefinition const> positionals) {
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

static ErrorCodeOr<void>
PrintSubcommandsUsageLine(Writer& writer, String exe_name, bool has_default_command) {
    return FormatToWriter(writer,
                          "Usage: {} {} [OPTIONS]\n",
                          exe_name,
                          has_default_command ? "[<command>]"_s : "<command>"_s);
}

static ErrorCodeOr<void> PrintHelpHint(Writer& writer, String exe_name) {
    return FormatToWriter(writer, "Try '{} --help' for more information.\n", exe_name);
}

static ErrorCodeOr<void> CountBytesSink(void* count, Span<u8 const> bytes) {
    *(usize*)count += bytes.size;
    return k_success;
}

static ErrorCodeOr<void> PrintArgKeyAndValues(Writer& writer, CommandLineArgDefinition const& arg) {
    if (arg.short_key)
        TRY(FormatToWriter(writer, "  -{}, --{}", arg.short_key, arg.key));
    else
        TRY(FormatToWriter(writer, "      --{}", arg.key));

    if (arg.num_values == -1) return FormatToWriter(writer, " <{}>...", arg.value_type);
    for (auto const _ : Range(arg.num_values))
        TRY(FormatToWriter(writer, " <{}>", arg.value_type));
    return k_success;
}

static usize ArgKeyAndValuesSize(CommandLineArgDefinition const& arg) {
    usize size = 0;
    auto writer = WriterForSink<&CountBytesSink>(&size);
    auto _ = PrintArgKeyAndValues(writer, arg);
    return size;
}

static usize ArgDescriptionColumn(Span<CommandLineArgDefinition const> args) {
    usize column = 0;
    for (auto const& arg : args)
        column = Max(column, ArgKeyAndValuesSize(arg) + 2);
    return column;
}

static ErrorCodeOr<void>
PrintArgDefinition(Writer& writer, CommandLineArgDefinition const& arg, usize description_column) {
    TRY(PrintArgKeyAndValues(writer, arg));
    TRY(writer.WriteCharRepeated(' ', description_column - ArgKeyAndValuesSize(arg)));
    return PrintWrapped(writer, arg.description, description_column);
}

ErrorCodeOr<void> PrintUsage(Writer& writer,
                             String exe_name,
                             String description,
                             Span<CommandLineArgDefinition const> args,
                             Span<CommandLineArgDefinition const> implicit_args,
                             Span<PositionalArgDefinition const> positionals) {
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

Span<String> ArgsToStringsSpan(Arena& arena, ArgsCstr args, bool include_program_name) {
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

static ArgType ClassifyArg(String arg) {
    if (arg.size < 2 || arg[0] != '-') return ArgType::None;
    if (arg[1] == '-') return arg.size > 2 ? ArgType::Long : ArgType::None;
    // Anything else is a value, notably negative numbers: "-6", "-.5", "-90dB".
    return IsAlpha(arg[1]) ? ArgType::Short : ArgType::None;
}

static usize ArgPrefixSize(ArgType type) {
    switch (type) {
        case ArgType::Short: return 1;
        case ArgType::Long: return 2;
        case ArgType::None: return 0;
    }
    return 0;
}

static KeyVal SplitKeyAndInlineValue(String arg) {
    if (auto const opt_index = Find(arg, '='))
        return KeyVal {arg.SubSpan(0, *opt_index), arg.SubSpan(*opt_index + 1)};
    return KeyVal {arg, ""_s};
}

// Writes a message and returns false if the level isn't valid.
static ErrorCodeOr<bool> TrySetLogLevel(Writer& writer, String typed_option, String level_name) {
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

HashTable<String, Span<String>>
ArgsToKeyValueTable(Arena& arena, Span<String const> args, ArrayList<String>* positionals_out) {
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

HashTable<String, Span<String>>
ArgsToKeyValueTable(Arena& arena, ArgsCstr args, ArrayList<String>* positionals_out) {
    return ArgsToKeyValueTable(arena, ArgsToStringsSpan(arena, args, false), positionals_out);
}

static BoundedArray<CommandLineArgDefinition, 3> ImplicitArgDefs(ImplicitArgDefsOptions options) {
    BoundedArray<CommandLineArgDefinition, 3> result {};
    if (options.log_level) Append(result, k_log_level_arg_def);
    if (options.help) Append(result, k_help_arg_def);
    if (options.version) Append(result, k_version_arg_def);
    return result;
}

ErrorCodeOr<ParsedCommandLine> ParseCommandLineArgs(Writer& writer,
                                                    Arena& arena,
                                                    String program_name,
                                                    Span<String const> args,
                                                    Span<CommandLineArgDefinition const> arg_defs,
                                                    ParseCommandLineArgsOptions options) {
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

ErrorCodeOr<ParsedCommandLine> ParseCommandLineArgs(Writer& writer,
                                                    Arena& arena,
                                                    ArgsCstr args,
                                                    Span<CommandLineArgDefinition const> arg_defs,
                                                    ParseCommandLineArgsOptions options) {
    return ParseCommandLineArgs(writer,
                                arena,
                                path::Filename(FromNullTerminated(args.args[0])),
                                ArgsToStringsSpan(arena, args, false),
                                arg_defs,
                                options);
}

// Requested output (help, version) goes to stdout, errors go to stderr. Returns the exit code.
static int PrintUnparsedOutcome(String output, ErrorCode error) {
    bool const was_requested = error == CliError::HelpRequested || error == CliError::VersionRequested;
    auto _ = StdPrint(was_requested ? StdStream::Out : StdStream::Err, output);
    return was_requested ? 0 : 1;
}

ValueOrError<ParsedCommandLine, int>
ParseCommandLineArgsStandard(Arena& arena,
                             ArgsCstr args,
                             Span<CommandLineArgDefinition const> arg_defs,
                             ParseCommandLineArgsOptions options) {
    AllocatingWriter output {arena};
    auto result = ParseCommandLineArgs(output.writer, arena, args, arg_defs, options);
    if (result.HasError()) return PrintUnparsedOutcome(output.WrittenString(), result.Error());
    return result.Value();
}

ErrorCodeOr<void> PrintSubcommandsUsage(Writer& writer,
                                        String exe_name,
                                        String description,
                                        Span<CommandLineSubcommand const> subs,
                                        Span<CommandLineArgDefinition const> implicit_args,
                                        String default_command) {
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

ErrorCodeOr<ParsedSubcommand> ParseCommandLineSubcommands(Writer& writer,
                                                          Arena& arena,
                                                          ArgsCstr argv,
                                                          Span<CommandLineSubcommand const> subs,
                                                          ParseSubcommandsOptions options) {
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

ValueOrError<ParsedSubcommand, int>
ParseCommandLineSubcommandsStandard(Arena& arena,
                                    ArgsCstr argv,
                                    Span<CommandLineSubcommand const> subs,
                                    ParseSubcommandsOptions options) {
    AllocatingWriter output {arena};
    auto result = ParseCommandLineSubcommands(output.writer, arena, argv, subs, options);
    if (result.HasError()) return PrintUnparsedOutcome(output.WrittenString(), result.Error());
    return result.Value();
}

ValueOrError<Optional<s64>, int> IntArgValue(CommandLineArg const& arg, s64 min, s64 max, Writer writer) {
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

ValueOrError<Optional<f64>, int> FloatArgValue(CommandLineArg const& arg, f64 min, f64 max, Writer writer) {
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

ValueOrError<Optional<usize>, int>
ChoiceArgValue(CommandLineArg const& arg, Span<String const> choices, Writer writer) {
    auto const text = arg.Value();
    if (!text) return Optional<usize> {};
    if (auto const index = Find(choices, *text)) return index;
    auto _ = FormatToWriter(writer, "Error: --{} must be one of:", arg.info.key);
    for (auto const [index, choice] : Enumerate(choices))
        _ = FormatToWriter(writer, "{} {}", index ? ","_s : ""_s, choice);
    _ = FormatToWriter(writer, " (got '{}')\n", *text);
    return 1;
}

ErrorCodeCategory const g_cli_error_code_category = {
    .category_id = "CL",
    .message =
        [](Writer& writer, ErrorCode e) {
            return writer.WriteChars(({
                String s {};
                switch ((CliError)e.code) {
                    case CliError::InvalidArguments: s = "invalid arguments"; break;
                    case CliError::HelpRequested: s = "help requested"; break;
                    case CliError::VersionRequested: s = "version requested"; break;
                }
                s;
            }));
        },
};

TEST_CASE(TestParseCommandLineArgs) {
    auto& a = tester.scratch_arena;

    SUBCASE("args to strings span") {
        char const* argv[] = {"program-name", "arg1", "arg2"};
        auto const argc = (int)ArraySize(argv);
        {
            auto args = ArgsToStringsSpan(a, {argc, argv}, false);
            CHECK(args.size == 2);
            CHECK_EQ(args[0], "arg1"_s);
            CHECK_EQ(args[1], "arg2"_s);
        }
        {
            auto args = ArgsToStringsSpan(a, {argc, argv}, true);
            CHECK(args.size == 3);
            CHECK_EQ(args[0], "program-name"_s);
            CHECK_EQ(args[1], "arg1"_s);
            CHECK_EQ(args[2], "arg2"_s);
        }
    }

    auto const check_arg = [&](HashTable<String, Span<String>> table, String arg, Span<String const> values) {
        CAPTURE(arg);
        CAPTURE(values);
        tester.log.Debug("Checking arg: {}, values: {}", arg, values);
        auto f = table.Find(arg);
        CHECK(f != nullptr);
        if (f) CHECK_EQ(*f, values);
    };

    SUBCASE("mutliple short and long args") {
        auto args = ArgsToKeyValueTable(a, Array {"-a"_s, "b", "--c", "d", "e", "-f", "--key=value"});
        CHECK_EQ(args.size, 4uz);
        check_arg(args, "a"_s, Array {"b"_s});
        check_arg(args, "c"_s, Array {"d"_s, "e"});
        check_arg(args, "f"_s, {});
        check_arg(args, "key"_s, Array {"value"_s});
    }

    SUBCASE("no args") {
        auto args = ArgsToKeyValueTable(a, Span<String> {});
        CHECK_EQ(args.size, 0uz);
    }

    SUBCASE("arg without value") {
        auto args = ArgsToKeyValueTable(a, Array {"--filter"_s});
        CHECK_EQ(args.size, 1uz);
        CHECK(args.Find("filter"_s));
    }

    SUBCASE("positional args are ignored when no out param") {
        auto args = ArgsToKeyValueTable(a, Array {"filter"_s});
        CHECK_EQ(args.size, 0uz);
    }

    SUBCASE("positional args are collected when out param given") {
        ArrayList<String> positionals {};
        auto args =
            ArgsToKeyValueTable(a, Array {"file1"_s, "dir/", "--flag", "value", "more"}, &positionals);
        CHECK_EQ(args.size, 1uz);
        check_arg(args, "flag"_s, Array {"value"_s, "more"_s});
        CHECK_EQ(positionals.size, 2uz);
        CHECK_EQ((String)positionals[0], "file1"_s);
        CHECK_EQ((String)positionals[1], "dir/"_s);
    }

    SUBCASE("only-positional args") {
        ArrayList<String> positionals {};
        auto args = ArgsToKeyValueTable(a, Array {"a"_s, "b", "c"}, &positionals);
        CHECK_EQ(args.size, 0uz);
        CHECK_EQ(positionals.size, 3uz);
    }

    SUBCASE("short arg with value") {
        auto args = ArgsToKeyValueTable(a, Array {"-a=b"_s});
        check_arg(args, "a"_s, Array {"b"_s});
        (void)args;
    }

    SUBCASE("long arg with value") {
        auto args = ArgsToKeyValueTable(a, Array {"--a=b"_s});
        check_arg(args, "a"_s, Array {"b"_s});
    }

    SUBCASE("parsing") {
        enum class ArgId : u8 {
            A,
            B,
            C,
            D,
            E,
            Count,
        };
        constexpr auto k_arg_defs = MakeCommandLineArgDefs<ArgId>({
            {
                .id = (u32)ArgId::A,
                .key = "a-arg",
                .description = "desc",
                .value_type = "type",
                .required = true,
                .num_values = 1,
            },
            {
                .id = (u32)ArgId::B,
                .key = "b-arg",
                .description = "desc",
                .value_type = "type",
                .required = false,
                .num_values = 0,
            },
            {
                .id = (u32)ArgId::C,
                .key = "c-arg",
                .description = "desc",
                .value_type = "type",
                .required = false,
                .num_values = 0,
            },
            {
                .id = (u32)ArgId::D,
                .key = "d-arg",
                .description = "desc",
                .value_type = "type",
                .required = false,
                .num_values = 2,
            },
            {
                .id = (u32)ArgId::E,
                .key = "e-arg",
                .description = "desc",
                .value_type = "type",
                .required = false,
                .num_values = -1,
            },

        });

        static constexpr auto k_file_positionals = Array {
            PositionalArgDefinition {
                .name = "file",
                .description = "desc",
                .required = false,
                .repeats = true,
            },
        };

        AllocatingWriter output {a};
        auto& writer = output.writer;

        SUBCASE("valid args") {
            auto const o = ParseCommandLineArgs(writer,
                                                a,
                                                "my-program",
                                                Array {"--a-arg"_s, "value", "--c-arg"},
                                                k_arg_defs,
                                                {
                                                    .handle_help_option = false,
                                                    .print_usage_on_error = false,
                                                });
            auto const args = REQUIRE_UNWRAP(o).args;
            CHECK(args.size == k_arg_defs.size);

            auto a_arg = args[ToInt(ArgId::A)];
            CHECK(a_arg.values == Array {"value"_s});
            CHECK(a_arg.was_provided);
            CHECK(a_arg.info.id == (u32)ArgId::A);

            auto b_arg = args[ToInt(ArgId::B)];
            CHECK(!b_arg.was_provided);

            auto c_arg = args[ToInt(ArgId::C)];
            CHECK(c_arg.was_provided);
            CHECK(c_arg.values.size == 0);
        }

        SUBCASE("missing required args") {
            auto const o = ParseCommandLineArgs(writer,
                                                a,
                                                "my-program",
                                                Array {"--b-arg"_s, "value"},
                                                k_arg_defs,
                                                {
                                                    .handle_help_option = false,
                                                    .print_usage_on_error = false,
                                                });
            REQUIRE(o.HasError());
            CHECK(output.Written().size > 0);
        }

        SUBCASE("help is handled when requested") {
            auto const o = ParseCommandLineArgs(writer,
                                                a,
                                                "my-program",
                                                Array {"--help"_s},
                                                k_arg_defs,
                                                {
                                                    .handle_help_option = true,
                                                    .print_usage_on_error = false,
                                                });
            REQUIRE(o.HasError());
            CHECK(o.Error() == CliError::HelpRequested);
            CHECK(output.Written().size > 0);
        }

        SUBCASE("version is handled when requested") {
            auto const o = ParseCommandLineArgs(writer,
                                                a,
                                                "my-program",
                                                Array {"--version"_s},
                                                k_arg_defs,
                                                {
                                                    .handle_help_option = true,
                                                    .print_usage_on_error = false,
                                                    .version = "1.0.0"_s,
                                                });
            REQUIRE(o.HasError());
            CHECK(o.Error() == CliError::VersionRequested);
            CHECK(output.Written().size > 0);
        }

        SUBCASE("short alias resolves to same def as long key") {
            enum class ShortArgId : u8 { Output, Verbose, Count };
            constexpr auto k_defs = MakeCommandLineArgDefs<ShortArgId>({
                {
                    .id = (u32)ShortArgId::Output,
                    .key = "output",
                    .description = "desc",
                    .value_type = "path",
                    .required = false,
                    .num_values = 1,
                    .short_key = 'o',
                },
                {
                    .id = (u32)ShortArgId::Verbose,
                    .key = "verbose",
                    .description = "desc",
                    .value_type = "",
                    .required = false,
                    .num_values = 0,
                    .short_key = 'v',
                },
            });
            auto const o = ParseCommandLineArgs(writer,
                                                a,
                                                "my-program",
                                                Array {"-o"_s, "out.txt", "-v"},
                                                k_defs,
                                                {
                                                    .handle_help_option = false,
                                                    .print_usage_on_error = false,
                                                });
            auto const args = REQUIRE_UNWRAP(o).args;
            CHECK(args[ToInt(ShortArgId::Output)].was_provided);
            CHECK(args[ToInt(ShortArgId::Output)].values == Array {"out.txt"_s});
            CHECK(args[ToInt(ShortArgId::Verbose)].was_provided);
        }

        SUBCASE("arg that requires exactly 2 values") {
            auto const o = ParseCommandLineArgs(writer,
                                                a,
                                                "my-program",
                                                Array {"--a-arg=1"_s, "--d-arg", "1", "2"},
                                                k_arg_defs,
                                                {
                                                    .handle_help_option = false,
                                                    .print_usage_on_error = false,
                                                });
            auto const args = REQUIRE_UNWRAP(o).args;
            auto d_arg = args[ToInt(ArgId::D)];
            CHECK(d_arg.was_provided);
            CHECK(d_arg.values == Array {"1"_s, "2"_s});
        }

        SUBCASE("empty value is rejected") {
            auto const o = ParseCommandLineArgs(writer,
                                                a,
                                                "my-program",
                                                Array {"--a-arg"_s, ""},
                                                k_arg_defs,
                                                {
                                                    .handle_help_option = false,
                                                    .print_usage_on_error = false,
                                                });
            REQUIRE(o.HasError());
            CHECK(o.Error() == CliError::InvalidArguments);
        }

        SUBCASE("empty value among multiple values is rejected") {
            auto const o = ParseCommandLineArgs(writer,
                                                a,
                                                "my-program",
                                                Array {"--a-arg=v"_s, "--e-arg", "1", "", "2"},
                                                k_arg_defs,
                                                {
                                                    .handle_help_option = false,
                                                    .print_usage_on_error = false,
                                                });
            REQUIRE(o.HasError());
            CHECK(o.Error() == CliError::InvalidArguments);
        }

        SUBCASE("empty positional is rejected") {
            auto const o = ParseCommandLineArgs(writer,
                                                a,
                                                "my-program",
                                                Array {"file1"_s, "", "--a-arg", "v"},
                                                k_arg_defs,
                                                {
                                                    .handle_help_option = false,
                                                    .print_usage_on_error = false,
                                                    .positionals = k_file_positionals,
                                                });
            REQUIRE(o.HasError());
            CHECK(o.Error() == CliError::InvalidArguments);
        }

        SUBCASE("positionals via parse opts") {
            auto const o = ParseCommandLineArgs(writer,
                                                a,
                                                "my-program",
                                                Array {"file1"_s, "dir/", "--a-arg", "v"},
                                                k_arg_defs,
                                                {
                                                    .handle_help_option = false,
                                                    .print_usage_on_error = false,
                                                    .positionals = k_file_positionals,
                                                });
            auto const [args, positionals] = REQUIRE_UNWRAP(o);
            CHECK(args[ToInt(ArgId::A)].was_provided);
            CHECK(args[ToInt(ArgId::A)].values == Array {"v"_s});
            REQUIRE(positionals.size == 2);
            CHECK_EQ(positionals[0], "file1"_s);
            CHECK_EQ(positionals[1], "dir/"_s);
        }

        SUBCASE("unexpected positional is an error when opt-out") {
            auto const o = ParseCommandLineArgs(writer,
                                                a,
                                                "my-program",
                                                Array {"stray"_s, "--a-arg", "v"},
                                                k_arg_defs,
                                                {
                                                    .handle_help_option = false,
                                                    .print_usage_on_error = false,
                                                });
            REQUIRE(o.HasError());
            CHECK(o.Error() == CliError::InvalidArguments);
        }

        SUBCASE("GNU: positionals after flags") {
            auto const o = ParseCommandLineArgs(writer,
                                                a,
                                                "my-program",
                                                Array {"--a-arg"_s, "v", "--c-arg", "file1", "file2"},
                                                k_arg_defs,
                                                {
                                                    .handle_help_option = false,
                                                    .print_usage_on_error = false,
                                                    .positionals = k_file_positionals,
                                                });
            auto const [args, positionals] = REQUIRE_UNWRAP(o);
            CHECK(args[ToInt(ArgId::A)].values == Array {"v"_s});
            CHECK(args[ToInt(ArgId::C)].was_provided);
            REQUIRE(positionals.size == 2);
            CHECK_EQ(positionals[0], "file1"_s);
            CHECK_EQ(positionals[1], "file2"_s);
        }

        SUBCASE("GNU: positionals interleaved with flags") {
            auto const o =
                ParseCommandLineArgs(writer,
                                     a,
                                     "my-program",
                                     Array {"file1"_s, "--a-arg", "v", "file2", "--c-arg", "file3"},
                                     k_arg_defs,
                                     {
                                         .handle_help_option = false,
                                         .print_usage_on_error = false,
                                         .positionals = k_file_positionals,
                                     });
            auto const [args, positionals] = REQUIRE_UNWRAP(o);
            CHECK(args[ToInt(ArgId::A)].values == Array {"v"_s});
            CHECK(args[ToInt(ArgId::C)].was_provided);
            REQUIRE(positionals.size == 3);
            CHECK_EQ(positionals[0], "file1"_s);
            CHECK_EQ(positionals[1], "file2"_s);
            CHECK_EQ(positionals[2], "file3"_s);
        }

        SUBCASE("GNU: -- terminates flag parsing") {
            auto const o = ParseCommandLineArgs(writer,
                                                a,
                                                "my-program",
                                                Array {"--a-arg"_s, "v", "--", "--c-arg", "-x", "file"},
                                                k_arg_defs,
                                                {
                                                    .handle_help_option = false,
                                                    .print_usage_on_error = false,
                                                    .positionals = k_file_positionals,
                                                });
            auto const [args, positionals] = REQUIRE_UNWRAP(o);
            CHECK(args[ToInt(ArgId::A)].values == Array {"v"_s});
            CHECK(!args[ToInt(ArgId::C)].was_provided);
            REQUIRE(positionals.size == 3);
            CHECK_EQ(positionals[0], "--c-arg"_s);
            CHECK_EQ(positionals[1], "-x"_s);
            CHECK_EQ(positionals[2], "file"_s);
        }

        SUBCASE("GNU: fixed-arity flag consumes exactly N values, rest are positionals") {
            auto const o = ParseCommandLineArgs(writer,
                                                a,
                                                "my-program",
                                                Array {"--a-arg"_s, "v", "--d-arg", "1", "2", "extra"},
                                                k_arg_defs,
                                                {
                                                    .handle_help_option = false,
                                                    .print_usage_on_error = false,
                                                    .positionals = k_file_positionals,
                                                });
            auto const [args, positionals] = REQUIRE_UNWRAP(o);
            CHECK(args[ToInt(ArgId::D)].values == Array {"1"_s, "2"_s});
            REQUIRE(positionals.size == 1);
            CHECK_EQ(positionals[0], "extra"_s);
        }

        SUBCASE("GNU: fixed-arity flag stops at next flag") {
            auto const o = ParseCommandLineArgs(writer,
                                                a,
                                                "my-program",
                                                Array {"--a-arg"_s, "v", "--d-arg", "1", "--c-arg"},
                                                k_arg_defs,
                                                {
                                                    .handle_help_option = false,
                                                    .print_usage_on_error = false,
                                                });
            REQUIRE(o.HasError());
            CHECK(o.Error() == CliError::InvalidArguments);
        }

        SUBCASE("GNU: unlimited-arity flag still stops at next flag") {
            auto const o = ParseCommandLineArgs(writer,
                                                a,
                                                "my-program",
                                                Array {"pre"_s, "--e-arg", "1", "2", "--c-arg", "post"},
                                                k_arg_defs,
                                                {
                                                    .handle_help_option = false,
                                                    .print_usage_on_error = false,
                                                    .positionals = k_file_positionals,
                                                });
            // E is required to have a-arg too; this test only has e and c. Provide a-arg.
            (void)o;
            auto const o2 =
                ParseCommandLineArgs(writer,
                                     a,
                                     "my-program",
                                     Array {"--a-arg"_s, "v", "pre", "--e-arg", "1", "2", "--c-arg", "post"},
                                     k_arg_defs,
                                     {
                                         .handle_help_option = false,
                                         .print_usage_on_error = false,
                                         .positionals = k_file_positionals,
                                     });
            auto const [args, positionals] = REQUIRE_UNWRAP(o2);
            CHECK(args[ToInt(ArgId::E)].values == Array {"1"_s, "2"_s});
            CHECK(args[ToInt(ArgId::C)].was_provided);
            REQUIRE(positionals.size == 2);
            CHECK_EQ(positionals[0], "pre"_s);
            CHECK_EQ(positionals[1], "post"_s);
        }

        SUBCASE("arg that can receive any number of arguments") {
            auto const o = ParseCommandLineArgs(writer,
                                                a,
                                                "my-program",
                                                Array {"--a-arg=1"_s, "--e-arg", "1", "2", "3", "4"},
                                                k_arg_defs,
                                                {
                                                    .handle_help_option = false,
                                                    .print_usage_on_error = false,
                                                });
            auto const args = REQUIRE_UNWRAP(o).args;
            auto e_arg = args[ToInt(ArgId::E)];
            CHECK(e_arg.was_provided);
            CHECK(e_arg.values == Array {"1"_s, "2"_s, "3"_s, "4"_s});
        }

        SUBCASE("repeats of an unlimited-arity option accumulate") {
            auto const o =
                ParseCommandLineArgs(writer,
                                     a,
                                     "my-program",
                                     Array {"--a-arg=1"_s, "--e-arg", "1", "2", "--c-arg", "--e-arg=3", "4"},
                                     k_arg_defs,
                                     {
                                         .handle_help_option = false,
                                         .print_usage_on_error = false,
                                     });
            auto const args = REQUIRE_UNWRAP(o).args;
            CHECK(args[ToInt(ArgId::E)].values == Array {"1"_s, "2"_s, "3"_s, "4"_s});
        }

        SUBCASE("repeats of an unlimited-arity option each need a value") {
            auto const o = ParseCommandLineArgs(writer,
                                                a,
                                                "my-program",
                                                Array {"--a-arg=1"_s, "--e-arg", "1", "--e-arg"},
                                                k_arg_defs,
                                                {
                                                    .handle_help_option = false,
                                                    .print_usage_on_error = false,
                                                });
            REQUIRE(o.HasError());
            CHECK(o.Error() == CliError::InvalidArguments);
        }

        SUBCASE("negative numbers are values") {
            auto const o = ParseCommandLineArgs(
                writer,
                a,
                "my-program",
                Array {"--a-arg"_s, "-90dB", "--d-arg", "-6", "-.5", "--e-arg", "-1", "2"},
                k_arg_defs,
                {
                    .handle_help_option = false,
                    .print_usage_on_error = false,
                });
            auto const args = REQUIRE_UNWRAP(o).args;
            CHECK(args[ToInt(ArgId::A)].values == Array {"-90dB"_s});
            CHECK(args[ToInt(ArgId::D)].values == Array {"-6"_s, "-.5"_s});
            CHECK(args[ToInt(ArgId::E)].values == Array {"-1"_s, "2"_s});
        }

        SUBCASE("last one wins for repeats of a fixed-arity option") {
            auto const o = ParseCommandLineArgs(writer,
                                                a,
                                                "my-program",
                                                Array {"--a-arg=1"_s, "--a-arg", "2"},
                                                k_arg_defs,
                                                {
                                                    .handle_help_option = false,
                                                    .print_usage_on_error = false,
                                                });
            auto const args = REQUIRE_UNWRAP(o).args;
            CHECK(args[ToInt(ArgId::A)].values == Array {"2"_s});
        }
    }

    return k_success;
}

TEST_CASE(TestParseCommandLineSubcommands) {
    auto& a = tester.scratch_arena;

    enum class Verb : u8 { Inspect, Run, Count };

    enum class InspectId : u8 { Format, Raw, Count };
    static constexpr auto k_inspect_defs = MakeCommandLineArgDefs<InspectId>({
        {
            .id = (u32)InspectId::Format,
            .key = "format",
            .description = "lua|json",
            .value_type = "format",
            .required = false,
            .num_values = 1,
        },
        {
            .id = (u32)InspectId::Raw,
            .key = "raw",
            .description = "Skip adaptation.",
            .value_type = "",
            .required = false,
            .num_values = 0,
        },
    });

    enum class RunId : u8 { ReadOnly, Count };
    static constexpr auto k_run_defs = MakeCommandLineArgDefs<RunId>({
        {
            .id = (u32)RunId::ReadOnly,
            .key = "read-only",
            .description = "No writes.",
            .value_type = "",
            .required = false,
            .num_values = 0,
        },
    });

    static constexpr auto k_path_positionals = Array {
        PositionalArgDefinition {.name = "path", .description = "desc", .required = false, .repeats = true},
    };

    static constexpr auto k_subs = MakeSubcommands<Verb>({
        CommandLineSubcommand {
            .id = (u32)Verb::Inspect,
            .name = "inspect"_s,
            .description = "Print preset(s)."_s,
            .args = k_inspect_defs,
            .positionals = k_path_positionals,
        },
        CommandLineSubcommand {
            .id = (u32)Verb::Run,
            .name = "run"_s,
            .description = "Run a Lua script."_s,
            .args = k_run_defs,
            .positionals = k_path_positionals,
        },
    });

    AllocatingWriter output {a};
    auto& writer = output.writer;

    SUBCASE("valid verb with flag and positionals") {
        char const* argv[] = {"tool", "inspect", "--format=json", "a.preset", "b.preset"};
        auto const o = ParseCommandLineSubcommands(writer,
                                                   a,
                                                   {(int)ArraySize(argv), argv},
                                                   k_subs,
                                                   {.print_usage_on_error = false});
        auto const parsed = REQUIRE_UNWRAP(o);
        CHECK_EQ(parsed.id, (u32)Verb::Inspect);
        CHECK(parsed.args[ToInt(InspectId::Format)].was_provided);
        CHECK(parsed.args[ToInt(InspectId::Format)].values == Array {"json"_s});
        CHECK(!parsed.args[ToInt(InspectId::Raw)].was_provided);
        REQUIRE(parsed.positionals.size == 2);
        CHECK_EQ(parsed.positionals[0], "a.preset"_s);
        CHECK_EQ(parsed.positionals[1], "b.preset"_s);
    }

    SUBCASE("different verb routes to its own defs") {
        char const* argv[] = {"tool", "run", "--read-only", "x.preset"};
        auto const o = ParseCommandLineSubcommands(writer,
                                                   a,
                                                   {(int)ArraySize(argv), argv},
                                                   k_subs,
                                                   {.print_usage_on_error = false});
        auto const parsed = REQUIRE_UNWRAP(o);
        CHECK_EQ(parsed.id, (u32)Verb::Run);
        CHECK(parsed.args[ToInt(RunId::ReadOnly)].was_provided);
        REQUIRE(parsed.positionals.size == 1);
        CHECK_EQ(parsed.positionals[0], "x.preset"_s);
    }

    SUBCASE("missing verb is an error") {
        char const* argv[] = {"tool"};
        auto const o = ParseCommandLineSubcommands(writer,
                                                   a,
                                                   {(int)ArraySize(argv), argv},
                                                   k_subs,
                                                   {.print_usage_on_error = false});
        REQUIRE(o.HasError());
        CHECK(o.Error() == CliError::InvalidArguments);
    }

    SUBCASE("unknown verb is an error") {
        char const* argv[] = {"tool", "bogus"};
        auto const o = ParseCommandLineSubcommands(writer,
                                                   a,
                                                   {(int)ArraySize(argv), argv},
                                                   k_subs,
                                                   {.print_usage_on_error = false});
        REQUIRE(o.HasError());
        CHECK(o.Error() == CliError::InvalidArguments);
    }

    SUBCASE("top-level --help") {
        char const* argv[] = {"tool", "--help"};
        auto const o = ParseCommandLineSubcommands(writer,
                                                   a,
                                                   {(int)ArraySize(argv), argv},
                                                   k_subs,
                                                   {.print_usage_on_error = false});
        REQUIRE(o.HasError());
        CHECK(o.Error() == CliError::HelpRequested);
        CHECK(output.Written().size > 0);
    }

    SUBCASE("per-verb --help is handled by inner parser") {
        char const* argv[] = {"tool", "inspect", "--help"};
        auto const o = ParseCommandLineSubcommands(writer,
                                                   a,
                                                   {(int)ArraySize(argv), argv},
                                                   k_subs,
                                                   {.print_usage_on_error = false});
        REQUIRE(o.HasError());
        CHECK(o.Error() == CliError::HelpRequested);
    }

    SUBCASE("--version at top level") {
        char const* argv[] = {"tool", "--version"};
        auto const o = ParseCommandLineSubcommands(writer,
                                                   a,
                                                   {(int)ArraySize(argv), argv},
                                                   k_subs,
                                                   {.version = "9.9.9"_s, .print_usage_on_error = false});
        REQUIRE(o.HasError());
        CHECK(o.Error() == CliError::VersionRequested);
    }

    SUBCASE("verb name in usage line uses 'exe verb'") {
        char const* argv[] = {"tool", "inspect", "--help"};
        auto const o = ParseCommandLineSubcommands(writer,
                                                   a,
                                                   {(int)ArraySize(argv), argv},
                                                   k_subs,
                                                   {.print_usage_on_error = false});
        REQUIRE(o.HasError());
        CHECK(ContainsSpan(output.WrittenString(), "tool inspect"_s));
    }

    return k_success;
}

TEST_CASE(TestParseCommandLineMessages) {
    auto& a = tester.scratch_arena;

    enum class ArgId : u8 { Name, List, Prune, Count };
    static constexpr auto k_arg_defs = MakeCommandLineArgDefs<ArgId>({
        {
            .id = (u32)ArgId::Name,
            .key = "name",
            .description = "Name.",
            .value_type = "name",
            .required = false,
            .num_values = 1,
            .short_key = 'n',
        },
        {
            .id = (u32)ArgId::List,
            .key = "list",
            .description = "List.",
            .value_type = "path",
            .required = false,
            .num_values = -1,
            .short_key = 'l',
        },
        {
            .id = (u32)ArgId::Prune,
            .key = "prune",
            .description = "Prune.",
            .value_type = {},
            .required = false,
            .num_values = 0,
        },
    });
    static constexpr auto k_positionals = Array {
        PositionalArgDefinition {.name = "out", .description = "Out."},
        PositionalArgDefinition {.name = "extra", .description = "Extra.", .required = false},
    };
    static constexpr auto k_subs = Array {
        CommandLineSubcommand {
            .id = 0,
            .name = "pack"_s,
            .description = "Pack."_s,
            .args = k_arg_defs,
            .positionals = k_positionals,
        },
    };

    auto const check = [&](Span<char const* const> argv, CliError expected_error, String expected_output) {
        CAPTURE(argv[1]);
        AllocatingWriter output {a};
        auto const o = ParseCommandLineSubcommands(output.writer, a, {(int)argv.size, argv.data}, k_subs, {});
        REQUIRE(o.HasError());
        CHECK(o.Error() == expected_error);
        CHECK_EQ(output.WrittenString(), expected_output);
    };

    constexpr auto k_top_hint =
        "Usage: tool <command> [OPTIONS]\nTry 'tool --help' for more information.\n"_s;
    constexpr auto k_pack_hint =
        "Usage: tool pack <out> [<extra>] [OPTIONS]\nTry 'tool pack --help' for more information.\n"_s;
    auto const with_hint = [&](String message, String hint) {
        return (String)FormatJoin(a, Array {message, "\n"_s, hint});
    };

    SUBCASE("errors are brief and use the program's basename") {
        check(Array {"/usr/bin/tool", "bogus"},
              CliError::InvalidArguments,
              with_hint("Unknown command: bogus", k_top_hint));
    }

    SUBCASE("options are shown as they were typed") {
        check(Array {"tool", "pack", "--foo=1"},
              CliError::InvalidArguments,
              with_hint("Unknown option: --foo", k_pack_hint));
        check(Array {"tool", "pack", "-x"},
              CliError::InvalidArguments,
              with_hint("Unknown option: -x", k_pack_hint));
        check(Array {"tool", "pack", "-n"},
              CliError::InvalidArguments,
              with_hint("Option -n requires a value", k_pack_hint));
        check(Array {"tool", "pack", "--list"},
              CliError::InvalidArguments,
              with_hint("Option --list requires at least one value", k_pack_hint));
    }

    SUBCASE("wrong number of positionals") {
        check(Array {"tool", "pack"},
              CliError::InvalidArguments,
              with_hint("Missing argument: <out>", k_pack_hint));
        check(Array {"tool", "pack", "-l", "a", "out"},
              CliError::InvalidArguments,
              with_hint("Missing argument: <out>\nNote: --list takes every value that follows it. Put <out> "
                        "before it, or after '--'.",
                        k_pack_hint));
        check(Array {"tool", "pack", "a", "b", "c"},
              CliError::InvalidArguments,
              with_hint("Unexpected argument: c", k_pack_hint));
    }

    SUBCASE("a value given to an option that takes none is an error") {
        check(Array {"tool", "pack", "--prune=false"},
              CliError::InvalidArguments,
              with_hint("Option --prune doesn't take a value", k_pack_hint));
        check(Array {"tool", "pack", "--prune="},
              CliError::InvalidArguments,
              with_hint("Option --prune doesn't take a value", k_pack_hint));
    }

    SUBCASE("options before the command") {
        auto const initial_level = GetLogLevel();
        DEFER { SetLogLevel(initial_level); };

        for (auto const& argv : Array {
                 Array {"tool", "--log-level", "error", "pack", "x"},
                 Array {"tool", "pack", "x", "--log-level", "error"},
             }) {
            SetLogLevel(LogLevel::Debug);
            AllocatingWriter output {a};
            auto const o =
                ParseCommandLineSubcommands(output.writer, a, {(int)argv.size, argv.data}, k_subs, {});
            auto const parsed = REQUIRE_UNWRAP(o);
            CHECK(parsed.positionals == Array {"x"_s});
            CHECK(GetLogLevel() == LogLevel::Error);
        }

        check(Array {"tool", "--log-level=error"},
              CliError::InvalidArguments,
              with_hint("A command is required", k_top_hint));
        check(Array {"tool", "--log-level", "bogus", "pack"},
              CliError::InvalidArguments,
              with_hint("Unknown log level: bogus", k_top_hint));
        check(Array {"tool", "--log-level"},
              CliError::InvalidArguments,
              with_hint("Option --log-level requires a value", k_top_hint));
        check(Array {"tool", "--prune", "pack"},
              CliError::InvalidArguments,
              with_hint("Unknown option: --prune", k_top_hint));
    }

    SUBCASE("all forms of requesting help are equivalent") {
        auto const help_output = [&](Span<char const* const> argv) {
            AllocatingWriter output {a};
            auto const o =
                ParseCommandLineSubcommands(output.writer, a, {(int)argv.size, argv.data}, k_subs, {});
            REQUIRE(o.HasError());
            CHECK(o.Error() == CliError::HelpRequested);
            return a.Clone(output.WrittenString());
        };
        auto const top = help_output(Array {"tool", "--help"});
        CHECK(ContainsSpan(top, "Commands:"_s));
        CHECK_EQ(help_output(Array {"tool", "-h"}), top);
        CHECK_EQ(help_output(Array {"tool", "help"}), top);
        CHECK_EQ(help_output(Array {"tool", "--log-level=debug", "--help"}), top);

        auto const pack = help_output(Array {"tool", "pack", "--help"});
        CHECK(ContainsSpan(pack, "--prune"_s));
        CHECK_EQ(help_output(Array {"tool", "pack", "-h"}), pack);
        CHECK_EQ(help_output(Array {"tool", "help", "pack"}), pack);

        check(Array {"tool", "help", "bogus"},
              CliError::InvalidArguments,
              with_hint("Unknown command: bogus", k_top_hint));
    }

    return k_success;
}

static ErrorCodeOr<void> AllocatingWriterSink(void* output, Span<u8 const> bytes) {
    return ((AllocatingWriter*)output)->writer.WriteBytes(bytes);
}

TEST_CASE(TestCommandLineDefaultSubcommand) {
    auto& a = tester.scratch_arena;

    enum class Verb : u8 { Gui, Render, Count };
    enum class GuiArg : u8 { Preset, Count };
    static constexpr auto k_gui_arg_defs = MakeCommandLineArgDefs<GuiArg>({
        {
            .id = (u32)GuiArg::Preset,
            .key = "preset",
            .description = "Preset.",
            .value_type = "path",
            .required = false,
            .num_values = 1,
        },
    });
    static constexpr auto k_render_positionals = Array {
        PositionalArgDefinition {.name = "out", .description = "Out."},
    };
    static constexpr auto k_subs = MakeSubcommands<Verb>({
        {.id = (u32)Verb::Gui, .name = "gui", .description = "Gui.", .args = k_gui_arg_defs},
        {
            .id = (u32)Verb::Render,
            .name = "render",
            .description = "Render.",
            .positionals = k_render_positionals,
        },
    });

    AllocatingWriter output {a};
    auto const parse = [&](Span<char const* const> argv) {
        output.Clear();
        return ParseCommandLineSubcommands(output.writer,
                                           a,
                                           {(int)argv.size, argv.data},
                                           k_subs,
                                           {.default_command = "gui"_s});
    };

    SUBCASE("no arguments") { CHECK_EQ(REQUIRE_UNWRAP(parse(Array {"tool"})).id, (u32)Verb::Gui); }

    SUBCASE("only options") {
        for (auto const& parsed : Array {
                 REQUIRE_UNWRAP(parse(Array {"tool", "--preset", "render"})),
                 REQUIRE_UNWRAP(parse(Array {"tool", "gui", "--preset", "render"})),
             }) {
            CHECK_EQ(parsed.id, (u32)Verb::Gui);
            CHECK(parsed.args[ToInt(GuiArg::Preset)].values == Array {"render"_s});
        }
    }

    SUBCASE("a named command") {
        auto const parsed = REQUIRE_UNWRAP(parse(Array {"tool", "render", "x"}));
        CHECK_EQ(parsed.id, (u32)Verb::Render);
        CHECK(parsed.positionals == Array {"x"_s});
    }

    SUBCASE("errors") {
        auto const unknown_command = parse(Array {"tool", "bogus"});
        REQUIRE(unknown_command.HasError());
        CHECK(StartsWithSpan(output.WrittenString(),
                             "Unknown command: bogus\nUsage: tool [<command>] [OPTIONS]\n"_s));

        auto const unknown_option = parse(Array {"tool", "--bogus"});
        REQUIRE(unknown_option.HasError());
        CHECK(
            StartsWithSpan(output.WrittenString(), "Unknown option: --bogus\nUsage: tool gui [OPTIONS]\n"_s));
    }

    SUBCASE("--help is for the whole program") {
        auto const help = parse(Array {"tool", "--help"});
        REQUIRE(help.HasError());
        CHECK(help.Error() == CliError::HelpRequested);
        CHECK(ContainsSpan(output.WrittenString(), "Commands:"_s));
    }

    return k_success;
}

TEST_CASE(TestCommandLineArgValues) {
    auto& a = tester.scratch_arena;
    constexpr CommandLineArgDefinition k_def {.key = "opt", .num_values = 1};

    auto const check = [&](auto get_value, String text, auto expected, String expected_message) {
        CAPTURE(text);
        Array<String, 1> values {text};
        AllocatingWriter output {a};
        auto const o = get_value(CommandLineArg {.info = k_def, .values = values, .was_provided = true},
                                 WriterForSink<&AllocatingWriterSink>(&output));
        CHECK_EQ(output.WrittenString(), expected_message);
        CHECK_EQ(o.HasError(), expected_message.size != 0);
        if (!o.HasError()) CHECK(o.ReleaseValue() == expected);
    };

    auto const get_int = [](CommandLineArg const& arg, Writer writer) {
        return IntArgValue(arg, -5, 10, Move(writer));
    };
    check(get_int, "10", 10, "");
    check(get_int, "-5", -5, "");
    check(get_int, "11", 0, "Error: --opt must be a whole number from -5 to 10 (got '11')\n");
    check(get_int, "5x", 0, "Error: --opt must be a whole number from -5 to 10 (got '5x')\n");

    auto const get_float = [](CommandLineArg const& arg, Writer writer) {
        return FloatArgValue(arg, 0, 2.5, Move(writer));
    };
    check(get_float, "1.5", 1.5, "");
    check(get_float, "3", 0.0, "Error: --opt must be a number from 0 to 2.5 (got '3')\n");
    check(get_float, "nan", 0.0, "Error: --opt must be a number from 0 to 2.5 (got 'nan')\n");

    auto const get_choice = [](CommandLineArg const& arg, Writer writer) {
        return ChoiceArgValue(arg, Array {"json"_s, "lua"}, Move(writer));
    };
    check(get_choice, "lua", 1uz, "");
    check(get_choice, "xml", 0uz, "Error: --opt must be one of: json, lua (got 'xml')\n");

    CHECK(!IntArgValue({.info = k_def, .values = {}, .was_provided = false}, 0, 1).ReleaseValue());

    return k_success;
}

TEST_CASE(TestPrintCommandLineUsage) {
    auto& a = tester.scratch_arena;

    SUBCASE("wrapping") {
        auto const wrapped = [&](String text, usize indent) {
            AllocatingWriter output {a};
            MUST(PrintWrapped(output.writer, text, indent));
            return (String)a.Clone(output.WrittenString());
        };
        auto const two_lines = [&](String first, usize indent, String second) {
            AllocatingWriter expected {a};
            MUST(FormatToWriter(expected.writer, "{}\n", first));
            MUST(expected.writer.WriteCharRepeated(' ', indent));
            MUST(FormatToWriter(expected.writer, "{}\n", second));
            return (String)a.Clone(expected.WrittenString());
        };
        CHECK_EQ(wrapped("short", 4), "short\n"_s);
        CHECK_EQ(wrapped("a\n\n  b", 2), "a\n\n    b\n"_s);
        CHECK_EQ(wrapped("trailing newline\n", 0), "trailing newline\n"_s);
        CHECK_EQ(wrapped("aaaa bbb cccc dd", k_help_width - 8),
                 two_lines("aaaa bbb", k_help_width - 8, "cccc dd"));
        CHECK_EQ(wrapped("overlongword b", k_help_width - 4),
                 two_lines("overlongword", k_help_width - 4, "b"));
    }

    SUBCASE("layout") {
        constexpr auto k_args = Array {
            CommandLineArgDefinition {
                .key = "output",
                .description = "Where to write the result. This description is long enough that it needs to "
                               "wrap onto a second line.",
                .value_type = "path",
                .required = true,
                .num_values = 1,
                .short_key = 'o',
            },
            CommandLineArgDefinition {.key = "dry-run", .description = "First line.\nSecond line."},
        };
        constexpr auto k_positionals = Array {
            PositionalArgDefinition {.name = "in", .description = "Input."},
            PositionalArgDefinition {.name = "more",
                                     .description = "More.",
                                     .required = false,
                                     .repeats = true},
        };
        AllocatingWriter output {a};
        TRY(PrintUsage(output.writer, "tool", "A tool.", k_args, {}, k_positionals));
        CHECK_EQ(output.WrittenString(), R"(A tool.

Usage: tool <in> [<more>...] [OPTIONS]

Positional arguments:
  <in>    Input.
  <more>  More.

Required arguments:
  -o, --output <path>  Where to write the result. This description is long enough that it needs to
                       wrap onto a second line.

Optional arguments:
      --dry-run        First line.
                       Second line.
)"_s);
    }

    return k_success;
}

TEST_REGISTRATION(RegisterCliArgParseTests) {
    REGISTER_TEST(TestParseCommandLineArgs);
    REGISTER_TEST(TestParseCommandLineSubcommands);
    REGISTER_TEST(TestParseCommandLineMessages);
    REGISTER_TEST(TestCommandLineDefaultSubcommand);
    REGISTER_TEST(TestCommandLineArgValues);
    REGISTER_TEST(TestPrintCommandLineUsage);
}
