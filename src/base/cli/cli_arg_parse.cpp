// Copyright 2025 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "cli_arg_parse.hpp"

#include "base/testing/test_framework.hpp"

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
