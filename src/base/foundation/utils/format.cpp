// Copyright 2025 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "base/foundation/foundation.hpp"
#include "base/testing/benchmark_framework.hpp"
#include "base/testing/test_framework.hpp"

static ErrorCodeOr<void> WritePadded(Writer& writer, String str, FormatOptions const& options) {
    if (str.size < options.required_width) [[unlikely]]
        TRY(writer.WriteCharRepeated(options.padding_character, options.required_width - str.size));
    return writer.WriteChars(str);
}

static ErrorCodeOr<void>
WriteInteger(Writer& writer, u64 magnitude, char sign, FormatOptions const& options) {
    char buffer[32];
    auto const end = buffer + ArraySize(buffer);
    auto start = end;
    if (options.lowercase_hex || options.uppercase_hex) {
        auto const digits = options.uppercase_hex ? "0123456789ABCDEF" : "0123456789abcdef";
        do {
            *--start = digits[magnitude & 0xf];
            magnitude >>= 4;
        } while (magnitude);
    } else {
        do {
            *--start = (char)('0' + (magnitude % 10));
            magnitude /= 10;
        } while (magnitude);
    }
    if (sign) *--start = sign;
    return WritePadded(writer, {start, (usize)(end - start)}, options);
}

static ErrorCodeOr<void> WriteFloat(Writer& writer, f64 value, FormatOptions const& options) {
    u32 format_buf_size = 0;
    char format_buf[8];
    ASSERT(options.float_precision.size <= ArraySize(format_buf) - 3);
    format_buf[format_buf_size++] = '%';
    for (auto c : options.float_precision)
        format_buf[format_buf_size++] = c;
    format_buf[format_buf_size++] = options.auto_float_format ? 'g' : 'f';
    format_buf[format_buf_size++] = '\0';

    // %f of DBL_MAX is 309 integer digits, plus sign, point and precision
    char buffer[400];
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdouble-promotion"
    auto const num_written = stbsp_snprintf(buffer, (int)ArraySize(buffer), format_buf, value);
#pragma clang diagnostic pop
    if (num_written < 0) Panic("invalid snprintf format");
    ASSERT((usize)num_written < ArraySize(buffer));
    TRY(PadToRequiredWidthIfNeeded(writer, options, (usize)num_written));
    TRY(writer.WriteChars(String {buffer, (usize)num_written}));
    return k_success;
}

ErrorCodeOr<void> WriteFormatArg(Writer& writer, FormatArg const& arg, FormatOptions const& options) {
    switch (arg.kind) {
        case FormatArgKind::SignedInt: {
            auto const value = arg.signed_int;
            char sign = 0;
            if (value < 0)
                sign = '-';
            else if (value > 0 && options.show_plus)
                sign = '+';
            return WriteInteger(writer, value < 0 ? u64(0) - (u64)value : (u64)value, sign, options);
        }
        case FormatArgKind::UnsignedInt: return WriteInteger(writer, arg.unsigned_int, 0, options);
        case FormatArgKind::Float: return WriteFloat(writer, arg.floating_point, options);
        case FormatArgKind::String: return WritePadded(writer, {arg.string.data, arg.string.size}, options);
        case FormatArgKind::Char: return WritePadded(writer, {&arg.character, 1}, options);
        case FormatArgKind::Nullopt: return writer.WriteChars("k_nullopt"_s);
        case FormatArgKind::Custom: return arg.custom.write(writer, arg.custom.value, options);
    }
    PanicIfReached();
}

struct BraceSectionResult {
    char const* new_p;
    bool should_format_type;
    FormatOptions options;
};

static ErrorCodeOr<BraceSectionResult> ParseBraceSection(Writer& writer, char const* p, char const* end) {
    ASSERT(*p == '{');
    for (; p < end; ++p) {
        ++p;
        if (p == end) Panic("mismatched {}");
        if (*p == '{') {
            TRY(writer.WriteChar('{'));
            return BraceSectionResult {.new_p = p, .should_format_type = false};
        }

        auto const start = p;
        while (*p != '}') {
            if (p == end) Panic("mismatched {}");
            ++p;
        }
        String brace_contents {start, (usize)(p - start)};
        FormatOptions options {};
        options.padding_character = ' ';

        if (brace_contents.size) {
            if (StartsWith(brace_contents, '0')) options.padding_character = '0';

            usize num_chars_read = 0;
            if (auto o = ParseInt(brace_contents, ParseIntBase::Decimal, &num_chars_read); o.HasValue()) {
                options.required_width = (u64)Max<s64>(o.Value(), 0);
                brace_contents.RemovePrefix(num_chars_read);
            }

            for (usize i = 0; i < brace_contents.size; ++i) {
                switch (brace_contents[i]) {
                    case 'g': options.auto_float_format = true; break;
                    case 'x': options.lowercase_hex = true; break;
                    case 'X': options.uppercase_hex = true; break;
                    case '+': options.show_plus = true; break;
                    case '.': {
                        usize num_numbers = 1;
                        for (auto c : brace_contents.SubSpan(i + 1))
                            if (c >= '0' && c <= '9')
                                ++num_numbers;
                            else
                                break;
                        if (num_numbers == 1) Panic("expected numbers after . in format string");

                        options.float_precision = brace_contents.SubSpan(i, num_numbers);
                        i += num_numbers;
                        break;
                    }
                    case 'u': options.error_debug_info = false; break;
                    case 't': options.rfc3339_utc = true; break;
                    default: Panic("unknown options inside {}");
                }
            }
        }

        BraceSectionResult result {};
        result.new_p = p;
        result.should_format_type = true;
        result.options = options;
        return result;
    }
    PanicIfReached();
    return {};
}

ErrorCodeOr<void> FormatArgsToWriter(Writer& writer, String format, Span<FormatArg const> args) {
    static constexpr FormatOptions k_default_options {.padding_character = ' '};
    auto const end = format.data + format.size;
    usize arg_index = 0;
    for (auto p = format.data; p != end;) {
        auto const literal_start = p;
        while (p != end && *p != '{' && *p != '}')
            ++p;
        if (p != literal_start) TRY(writer.WriteChars(String {literal_start, (usize)(p - literal_start)}));
        if (p == end) break;

        if (*p == '}') {
            ++p;
            if (p == end || *p != '}') Panic("mismatched }");
            TRY(writer.WriteChar('}'));
            ++p;
        } else if (p + 1 != end && p[1] == '}') {
            if (arg_index == args.size) Panic("more {} than args");
            TRY(WriteFormatArg(writer, args[arg_index++], k_default_options));
            p += 2;
        } else {
            auto const brace_result = TRY(ParseBraceSection(writer, p, end));
            p = brace_result.new_p + 1;
            if (!brace_result.should_format_type) continue;
            if (arg_index == args.size) Panic("more {} than args");
            TRY(WriteFormatArg(writer, args[arg_index++], brace_result.options));
        }
    }
    if (arg_index != args.size) Panic("more args than {}");
    return k_success;
}

namespace details {

ErrorCodeOr<void>
WriteSourceLocation(Writer& writer, void const* erased_value, FormatOptions const& options) {
    auto const& value = *(SourceLocation const*)erased_value;
    auto const file = FromNullTerminated(value.file);
    auto const file_line_separator = ":"_s;
    auto const line = IntToString(value.line);
    auto const function = FromNullTerminated(value.function);
    auto const line_function_separator = ": "_s;
    auto const size =
        file.size + file_line_separator.size + line.size + line_function_separator.size + function.size;
    TRY(PadToRequiredWidthIfNeeded(writer, options, size));
    for (auto const str : Array {file, file_line_separator, line, line_function_separator, function})
        TRY(writer.WriteChars(str));
    return k_success;
}

ErrorCodeOr<void> WriteDateAndTime(Writer& writer, void const* erased_value, FormatOptions const& options) {
    auto const& value = *(DateAndTime const*)erased_value;
    auto size = k_rfc3339_utc_size;
    if (!options.rfc3339_utc) size -= 1; // we don't need the Z

    TRY(PadToRequiredWidthIfNeeded(writer, options, size));
    TRY(ValueToString(writer, value.year, {.required_width = 4, .padding_character = '0'}));
    TRY(writer.WriteChar('-'));
    TRY(ValueToString(writer, value.months_since_jan + 1, {.required_width = 2, .padding_character = '0'}));
    TRY(writer.WriteChar('-'));
    TRY(ValueToString(writer, value.day_of_month, {.required_width = 2, .padding_character = '0'}));
    TRY(writer.WriteChar(options.rfc3339_utc ? 'T' : ' '));
    TRY(ValueToString(writer, value.hour, {.required_width = 2, .padding_character = '0'}));
    TRY(writer.WriteChar(':'));
    TRY(ValueToString(writer, value.minute, {.required_width = 2, .padding_character = '0'}));
    TRY(writer.WriteChar(':'));
    TRY(ValueToString(writer, value.second, {.required_width = 2, .padding_character = '0'}));
    TRY(writer.WriteChar('.'));
    TRY(ValueToString(writer, value.millisecond, {.required_width = 3, .padding_character = '0'}));
    if (options.rfc3339_utc) TRY(writer.WriteChar('Z'));
    return k_success;
}

ErrorCodeOr<void> WriteErrorCode(Writer& writer, void const* erased_value, FormatOptions const& options) {
    auto const& value = *(ErrorCode const*)erased_value;
    // IMPROVE: support width option
    ASSERT(options.required_width == 0);
    if (value.category == nullptr) return writer.WriteChars("success");
    if (value.category->message) TRY(value.category->message(writer, value));
    TRY(writer.WriteChars(" (error "));
    TRY(writer.WriteChars(FromNullTerminated(value.category->category_id)));
    TRY(ValueToString(writer, value.code, FormatOptions {}));
    TRY(writer.WriteChar(')'));
    if (options.error_debug_info) {
        TRY(writer.WriteChar('\n'));

        TRY(writer.WriteChars(FromNullTerminated(value.source_location.file)));
        TRY(writer.WriteChar(':'));
        TRY(ValueToString(writer, value.source_location.line, FormatOptions {}));

        TRY(writer.WriteChars(": "));
        TRY(writer.WriteChars(FromNullTerminated(value.source_location.function)));
        if (value.extra_debug_info) {
            TRY(writer.WriteChars(", "));
            TRY(writer.WriteChars(FromNullTerminated(value.extra_debug_info)));
        }
    }
    return k_success;
}

FormatToFixedResult FormatArgsToFixed(Span<char> dest, String format, Span<FormatArg const> args) {
    FixedWriter writer {dest};
    MUST_HOT(FormatArgsToWriter(writer.writer, format, args));
    return {writer.writer.buffer_used, writer.truncated};
}

AllocatingWriter::OwnedAllocation FormatArgsToAllocation(Allocator& allocator,
                                                         Span<u8> allocation,
                                                         usize used,
                                                         String format,
                                                         Span<FormatArg const> args) {
    AllocatingWriter writer {allocator, allocation, used};
    MUST_HOT(FormatArgsToWriter(writer.writer, format, args));
    return writer.ToOwnedAllocation();
}

MutableString FormatArgsToOwnedString(Allocator& allocator, String format, Span<FormatArg const> args) {
    AllocatingWriter writer {allocator};
    writer.Reserve(format.size * 2);
    MUST_HOT(FormatArgsToWriter(writer.writer, format, args));
    return writer.ToOwnedString();
}

void FormatArgsToMemoryWriter(MemoryWriter& writer, String format, Span<FormatArg const> args) {
    MUST_HOT(FormatArgsToWriter(writer.writer, format, args));
}

} // namespace details

TEST_CASE(TestFormatStringReplace) {
    auto& a = tester.scratch_arena;
    CHECK_EQ(FormatStringReplace(a,
                                 "test __AAA__ bar __BBB__",
                                 ArrayT<StringReplacement>({
                                     {"__AAA__", "foo"},
                                     {"__BBB__", "bar"},
                                 })),
             "test foo bar bar"_s);
    CHECK_EQ(FormatStringReplace(a,
                                 "test __AAA____AAA__",
                                 ArrayT<StringReplacement>({
                                     {"__AAA__", "foo"},
                                 })),
             "test foofoo"_s);
    CHECK_EQ(FormatStringReplace(a, "abc", {}), "abc"_s);
    return k_success;
}

TEST_CASE(TestIntToString) {
    auto to_string = [](int value, IntToStringOptions options) {
        BoundedString<32> result;
        result.size = IntToString(value, result.data.data, options);
        return result;
    };

    CHECK(to_string(10, {.base = IntToStringOptions::Base::Decimal}) == "10"_s);
    CHECK(to_string(-99, {.base = IntToStringOptions::Base::Decimal}) == "-99"_s);
    CHECK(to_string(10, {.base = IntToStringOptions::Base::Hexadecimal}) == "a"_s);
    CHECK(to_string(255, {.base = IntToStringOptions::Base::Hexadecimal}) == "ff"_s);
    CHECK(to_string(0xfedcba, {.base = IntToStringOptions::Base::Hexadecimal, .capitalize = true}) ==
          "FEDCBA"_s);
    CHECK(to_string(-255, {.base = IntToStringOptions::Base::Hexadecimal}) == "-ff"_s);

    CHECK_EQ(String(IntToString((s8)-128)), "-128"_s);
    CHECK_EQ(String(IntToString((s32)(-2147483647 - 1))), "-2147483648"_s);
    CHECK_EQ(String(IntToString((s64)(-9223372036854775807LL - 1))), "-9223372036854775808"_s);
    CHECK_EQ(String(IntToString((s64)(-9223372036854775807LL - 1),
                                {.base = IntToStringOptions::Base::Hexadecimal})),
             "-8000000000000000"_s);
    CHECK_EQ(String(IntToString(~(u64)0)), "18446744073709551615"_s);
    return k_success;
}

TEST_CASE(TestFormat) {
    auto& a = tester.scratch_arena;

    SUBCASE("basics") {
        ArrayList<char> buf {};
        FormatAssign(buf, a, "text {}, end", 100);
        CHECK_EQ(buf.Items(), "text 100, end"_s);
    }

    SUBCASE("basics") {
        CHECK_EQ(Format(a, "foo {} bar", 1), "foo 1 bar"_s);
        CHECK_EQ(Format(a, "{} {} {} {}", 1, 2, 3, 99999), "1 2 3 99999"_s);
        CHECK_EQ(Format(a, "{} :: {}", "key"_s, 100), "key :: 100"_s);
        CHECK_EQ(Format(a, "{}", "yeehar"), "yeehar"_s);
        CHECK_EQ(Format(a, "empty format"), "empty format"_s);
        CHECK_NEQ(Format(a, "ptr: {}", (void const*)""), ""_s);
    }

    SUBCASE("formats") {
        CHECK_NEQ(Format(a, "auto f32: {g}", 2.0), ""_s);
        CHECK_EQ(Format(a, "{x}", 255), "ff"_s);
        CHECK_EQ(Format(a, "{.2}", 0.2), "0.20"_s);
        CHECK_EQ(Format(a, "{.1}", 0.8187f), "0.8"_s);
    }

    SUBCASE("width") {
        SUBCASE("pad with spaces") {
            CHECK_EQ(Format(a, "{0}", 10), "10"_s);
            CHECK_EQ(Format(a, "{1}", 10), "10"_s);
            CHECK_EQ(Format(a, "{2}", 10), "10"_s);
            CHECK_EQ(Format(a, "{3}", 10), " 10"_s);
            CHECK_EQ(Format(a, "{4}", 10), "  10"_s);
            CHECK_EQ(Format(a, "{4x}", 255), "  ff"_s);
        }

        SUBCASE("pad with zeros") {
            CHECK_EQ(Format(a, "{0}", 10), "10"_s);
            CHECK_EQ(Format(a, "{01}", 10), "10"_s);
            CHECK_EQ(Format(a, "{02}", 10), "10"_s);
            CHECK_EQ(Format(a, "{03}", 10), "010"_s);
            CHECK_EQ(Format(a, "{04}", 10), "0010"_s);
            CHECK_EQ(Format(a, "{04x}", 255), "00ff"_s);
            CHECK_EQ(Format(a, "{07.2}", 3.1111), "0003.11"_s);
        }
    }

    SUBCASE("errors") {
        CHECK_PANICS(Format(a, "{} {} {} {}", 1));
        CHECK_PANICS(Format(a, "{}", 1, 1, 1, 1));
        CHECK_PANICS(Format(a, "{sefsefsef}", 1));
        CHECK_PANICS(Format(a, "{{}", 1));
        CHECK_PANICS(Format(a, " {{} ", 1));
        CHECK_PANICS(Format(a, "{}}", 1));
        CHECK_PANICS(Format(a, " {}} ", 1));
    }

    SUBCASE("brace literals") {
        CHECK_EQ(Format(a, "{{}}"), "{}"_s);
        CHECK_EQ(Format(a, "{{}} {}", 10), "{} 10"_s);
        CHECK_EQ(Format(a, "{} {{}}", 10), "10 {}"_s);
        CHECK_EQ(Format(a, "{} {{fff}}", 10), "10 {fff}"_s);
    }

    SUBCASE("strings") {
        CHECK_EQ(Format(a, "{}", ""), ""_s);
        CHECK_EQ(Format(a, "{}", "string literal"), "string literal"_s);
        CHECK_EQ(Format(a, "{}", (char const*)"const char pointer"), "const char pointer"_s);
    }

    SUBCASE("Error") {
        ErrorCodeCategory const category {
            .category_id = "test",
            .message = [](Writer& writer, ErrorCode error) -> ErrorCodeOr<void> {
                TRY(writer.WriteChars("error code: "));
                TRY(writer.WriteChars(IntToString(error.code, {.base = IntToStringOptions::Base::Decimal})));
                return k_success;
            },
        };
        ErrorCode const err {category, 100};
        CHECK_NEQ(Format(a, "{}", err), ""_s);
        CHECK_NEQ(Format(a, "{u}", err), ""_s);
    }

    SUBCASE("Dump struct") {
        struct TestStruct {
            int a;
            int b;
            char const* c;
        };
        TestStruct const test {1, 2, "three"};
        tester.log.Debug("struct1 is: {}", DumpStruct(test));

        auto const arr = Array {
            TestStruct {1, 2, "three"},
            TestStruct {4, 5, "six"},
        };
        tester.log.Debug("struct2 is: {}", DumpStruct(arr));

        struct OtherStruct {
            int a;
            int b;
            char const* c;
            TestStruct d;
            TestStruct e;
        };
        OtherStruct const other {1, 2, "three", {4, 5, "six"}, {7, 8, "nine"}};
        tester.log.Debug("struct3 is: {}", DumpStruct(other));

        tester.log.Debug("struct4 is: {}", DumpStruct(tester));
    }

    SUBCASE("DateAndTime") {
        DateAndTime date {
            .year = 2021,
            .months_since_jan = 1,
            .day_of_month = 1,
            .hour = 12,
            .minute = 30,
            .second = 45,
            .millisecond = 123,
        };
        CHECK_EQ(Format(a, "{}", date), "2021-02-01 12:30:45.123"_s);
        CHECK_EQ(Format(a, "{t}", date), "2021-02-01T12:30:45.123Z"_s);
    }

    SUBCASE("Join") {
        CHECK_EQ(FormatJoin(a, {}, ""), ""_s);
        CHECK_EQ(FormatJoin(a, {}, ","), ""_s);
        CHECK_EQ(FormatJoin(a, Array {"a"_s}, ""), "a"_s);
        CHECK_EQ(FormatJoin(a, Array {"a"_s, "b"_s}, ""), "ab"_s);
        CHECK_EQ(FormatJoin(a, Array {"a"_s, "b"_s, "c"_s}, ""), "abc"_s);
        CHECK_EQ(FormatJoin(a, Array {"a"_s, "b"_s, "c"_s}, ","), "a,b,c"_s);

        CHECK_EQ(FormatJoinInlineTruncating<8>({}, ""), ""_s);
        CHECK_EQ(FormatJoinInlineTruncating<8>({}, ","), ""_s);
        CHECK_EQ(FormatJoinInlineTruncating<8>(Array {"a"_s}, ""), "a"_s);
        CHECK_EQ(FormatJoinInlineTruncating<8>(Array {"a"_s, "b"_s}, ""), "ab"_s);
        CHECK_EQ(FormatJoinInlineTruncating<8>(Array {"a"_s, "b"_s, "c"_s}, ""), "abc"_s);
        CHECK_EQ(FormatJoinInlineTruncating<8>(Array {"a"_s, "b"_s, "c"_s}, ","), "a,b,c"_s);
        CHECK_EQ(FormatJoinInlineTruncating<8>(Array {"a"_s, ""_s, "b"_s}, ","), "a,,b"_s);
        CHECK_EQ(FormatJoinInlineTruncating<4>(Array {"abcdef"_s}, ""), "abcd"_s);
        CHECK_EQ(FormatJoinInlineTruncating<4>(Array {"abc"_s, "d"_s}, " - "), "abc "_s);
        CHECK_EQ(FormatJoinInlineTruncating<4>(Array {"ab"_s, "cd"_s}, ","), "ab,c"_s);
        CHECK_EQ(FormatJoinInlineTruncating<4>(Array {"abcd"_s, "e"_s}, ","), "abcd"_s);
    }

    SUBCASE("PrettyFileSize") {
        CHECK_EQ(PrettyFileSize(0), "0 B"_s);
        CHECK_EQ(PrettyFileSize(1024), "1 kB"_s);
        CHECK_EQ(PrettyFileSize(1524), "1 kB"_s);
        CHECK_EQ(PrettyFileSize(1024 * 1024), "1 MB"_s);
        CHECK_EQ(PrettyFileSize(1024 * 1024 * 1024), "1.00 GB"_s);
        CHECK_EQ(PrettyFileSize((1024 * 1024 * 1024) + (1024 * 1024 * 100)), "1.10 GB"_s);
        CHECK_EQ(PrettyFileSize(100.0 * 1024 * 1024 * 1024), "100.00 GB"_s);
        CHECK_EQ(PrettyFileSize(1023.999 * 1024 * 1024 * 1024), "1024.00 GB"_s);
        CHECK_EQ(PrettyFileSize(5.0 * 1024 * 1024 * 1024 * 1024 * 1024), "5.00 PB"_s);
    }

    SUBCASE("integer limits") {
        CHECK_EQ(Format(a, "{} {x} {+}", (s8)-128, (s8)-128, (s8)127), "-128 -80 +127"_s);
        CHECK_EQ(Format(a, "{} {X}", SmallestRepresentableValue<s64>(), SmallestRepresentableValue<s64>()),
                 "-9223372036854775808 -8000000000000000"_s);
        CHECK_EQ(Format(a, "{} {x}", LargestRepresentableValue<u64>(), LargestRepresentableValue<u64>()),
                 "18446744073709551615 ffffffffffffffff"_s);
        CHECK_EQ(Format(a, "{} {}", (__int128)-12345678901234567, ~(unsigned __int128)0),
                 "-12345678901234567 340282366920938463463374607431768211455"_s);
    }

    SUBCASE("integer signs") {
        CHECK_EQ(Format(a, "{+} {+} {+}", 1, 0, -1), "+1 0 -1"_s);
        CHECK_EQ(Format(a, "{+}", 1u), "1"_s);
        CHECK_EQ(Format(a, "{08x} {05}", -128, -5), "00000-80 000-5"_s);
    }

    SUBCASE("other scalar types") {
        enum class CountedEnum : u8 { Aye, Bee, Count };
        enum class UncountedEnum : s16 { Negative = -5 };
        CHECK_EQ(Format(a, "{} {5}", CountedEnum::Bee, CountedEnum::Aye), "Bee   Aye"_s);
        CHECK_EQ(Format(a, "{}", UncountedEnum::Negative), "-5"_s);
        CHECK_EQ(Format(a, "{} {6} {} {3}", true, false, 'c', 'd'), "true  false c   d"_s);
        CHECK_EQ(Format(a, "{x}", (void const*)(uintptr)0xdeadbeef), "deadbeef"_s);
    }

    SUBCASE("Optional") {
        CHECK_EQ(Format(a, "{} {3}", Optional<int> {}, Optional<int> {42}), "k_nullopt  42"_s);
        CHECK_EQ(Format(a, "{}", Optional<String> {"text"_s}), "text"_s);
    }

    SUBCASE("compound types") {
        CHECK_EQ(Format(a, "{} {+}", Array {1, -2, 3}.Items(), Array {1, -2}.Items()),
                 "{1, -2, 3} {+1, -2}"_s);
        CHECK_EQ(Format(a, "{.1}", f32x4 {1, 2, 3, 4}), "(1.0, 2.0, 3.0, 4.0)"_s);
        CHECK_EQ(Format(a, "{.0}", Rect {.xywh {1, 2, 3, 4}}), "((1, 2), (3, 4))"_s);
    }

    SUBCASE("lots of arguments, with literals and escapes between them") {
        CHECK_EQ(Format(a, "{{{}}} a{}b{03}{{c}}{.1}|{}", 1, "x", 7, 2.55, 'z'), "{1} axb007{c}2.5|z"_s);
    }

    SUBCASE("truncation") {
        CHECK_EQ(FormatInlineTruncating<4>("{}{}", "abc", 123), "abc1"_s);

        BoundedString<4> bounded {"ab"_s};
        CHECK(!TryFormatAdvance(bounded, "{}", 123));
        CHECK_EQ(bounded, "ab"_s);
        CHECK(TryFormatAdvance(bounded, "{}", 12));
        CHECK_EQ(bounded, "ab12"_s);
    }

    SUBCASE("appending reuses and grows the list") {
        ArrayList<char> buf {};
        for (auto const index : Range(3))
            FormatAppend(buf, a, "{}-{},", index, "a string longer than the format");
        CHECK_EQ(
            buf.Items(),
            "0-a string longer than the format,1-a string longer than the format,2-a string longer than the format,"_s);
    }

    SUBCASE("huge floats") {
        CHECK_EQ(Format(a, "{.0}", 1e30).size, 31u);
        CHECK_EQ(Format(a, "{.2}", 1e300).size, 304u);
    }

    return k_success;
}

TEST_REGISTRATION(RegisterFormatTests) {
    REGISTER_TEST(TestFormatStringReplace);
    REGISTER_TEST(TestIntToString);
    REGISTER_TEST(TestFormat);
}

constexpr u32 k_format_benchmark_iterations = 5'000'000;

BENCHMARK_FN void BenchmarkFormatInline(auto const& format) {
    for (auto const iteration : Range(k_format_benchmark_iterations)) {
        auto result = format(iteration);
        benchmarks::DoNotOptimise(result);
    }
}

BENCHMARK_FN void BenchmarkFormatArena() {
    ArenaStartingFixed<4096> arena {PageAllocator::Instance()};
    for (auto const iteration : Range(k_format_benchmark_iterations)) {
        auto const used = arena.TotalUsed();
        auto result = Format(arena, "{}: {} of {}", "Layer"_s, iteration, 128);
        benchmarks::DoNotOptimise(result);
        auto _ = arena.RewindTo(used);
    }
}

BENCHMARK_REGISTRATION(RegisterFormatBenchmarks) {
    REGISTER_BENCHMARK_NAMED(
        []() { BenchmarkFormatInline([](u32) { return FormatInline<64>("no arguments, just some text"); }); },
        "Format/NoArgs");
    REGISTER_BENCHMARK_NAMED(
        []() { BenchmarkFormatInline([](u32) { return FormatInline<64>("name: {}", "Some string"_s); }); },
        "Format/String");
    REGISTER_BENCHMARK_NAMED(
        []() { BenchmarkFormatInline([](u32 iteration) { return FormatInline<64>("{}", iteration); }); },
        "Format/Int");
    REGISTER_BENCHMARK_NAMED(
        []() {
            BenchmarkFormatInline(
                [](u32 iteration) { return FormatInline<64>("{.2} dB", (f32)iteration * 0.001f); });
        },
        "Format/Float");
    REGISTER_BENCHMARK_NAMED(
        []() {
            BenchmarkFormatInline([](u32 iteration) {
                return FormatInline<128>("{}: {} {.1} {02x} {}",
                                         "Layer"_s,
                                         iteration,
                                         (f32)iteration * 0.001f,
                                         iteration & 0xff,
                                         "literal");
            });
        },
        "Format/Mixed");
    REGISTER_BENCHMARK_NAMED([]() { BenchmarkFormatArena(); }, "Format/Arena");
}
