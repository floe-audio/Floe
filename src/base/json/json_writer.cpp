// Copyright 2025 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "json_writer.hpp"

#include "base/json/json_reader.hpp"
#include "base/testing/test_framework.hpp"

namespace json {

ErrorCodeOr<void> EncodeString(String str, Writer& out) {
    for (auto const c : str) {
        switch (c) {
            case '"': TRY(out.WriteChars("\\\"")); break;
            case '\\': TRY(out.WriteChars("\\\\")); break;
            case '\b': TRY(out.WriteChars("\\b")); break;
            case '\f': TRY(out.WriteChars("\\f")); break;
            case '\n': TRY(out.WriteChars("\\n")); break;
            case '\r': TRY(out.WriteChars("\\r")); break;
            case '\t': TRY(out.WriteChars("\\t")); break;
            default: {
                if ((u8)c < 0x20) {
                    TRY(out.WriteChars("\\u00"));
                    TRY(out.WriteChar("0123456789abcdef"[(u8)c >> 4]));
                    TRY(out.WriteChar("0123456789abcdef"[(u8)c & 0xf]));
                } else {
                    TRY(out.WriteChar(c));
                }
            }
        }
    }

    return k_success;
}

String EncodeString(String str, Allocator& alloc) {
    AllocatingWriter result {alloc};
    result.Reserve(str.size + 2);
    MUST(EncodeString(str, result.writer));
    return result.ToOwnedString();
}

} // namespace json

namespace json::detail {

ErrorCodeOr<void> Append(WriteContext& ctx, char c) {
    ASSERT(ctx.out.object != nullptr);
    return ctx.out.WriteChar(c);
}

ErrorCodeOr<void> Append(WriteContext& ctx, String str) {
    ASSERT(ctx.out.object != nullptr);
    return ctx.out.WriteChars(str);
}

static ErrorCodeOr<void> WriteCommaAndNewLine(WriteContext& ctx) {
    if (ctx.last_type != WrittenType::OpenContainer) TRY(Append(ctx, ','));
    if (ctx.add_whitespace) TRY(Append(ctx, '\n'));
    return k_success;
}

ErrorCodeOr<void> WriteIndent(WriteContext& ctx) {
    if (!ctx.add_whitespace) return k_success;
    auto num_to_write = ctx.current_indent;
    String const tabs {"\t\t\t\t\t\t\t\t"};

    ASSERT(num_to_write >= 0);
    while (num_to_write != 0) {
        auto const this_write_size = Min((usize)num_to_write, tabs.size);
        TRY(Append(ctx, tabs.SubSpan(0, this_write_size)));
        num_to_write -= this_write_size;
    }
    return k_success;
}

ErrorCodeOr<void> WriteValueIndent(WriteContext& ctx) {
    ASSERT(ctx.last_type != WrittenType::None); // the first item in a json file must be a container

    if (ctx.last_type != WrittenType::Key) {
        TRY(WriteCommaAndNewLine(ctx));
        TRY(WriteIndent(ctx));
    }
    ctx.last_type = WrittenType::Value;
    return k_success;
}

ErrorCodeOr<void> WriteOpenContainer(WriteContext& ctx, char c) {
    if (ctx.last_type == WrittenType::Value || ctx.last_type == WrittenType::CloseContainer) {
        TRY(Append(ctx, ','));
        if (ctx.add_whitespace) TRY(Append(ctx, '\n'));
    } else if (ctx.last_type == WrittenType::OpenContainer) {
        if (ctx.add_whitespace) TRY(Append(ctx, '\n'));
    }

    if (ctx.last_type != WrittenType::Key) TRY(WriteIndent(ctx));
    TRY(Append(ctx, c));
    ctx.current_indent++;
    ctx.last_type = WrittenType::OpenContainer;
    return k_success;
}

ErrorCodeOr<void> WriteCloseContainer(WriteContext& ctx, char c) {
    if (ctx.last_type != WrittenType::OpenContainer && ctx.add_whitespace) TRY(Append(ctx, '\n'));
    ctx.current_indent--;
    if (ctx.last_type != WrittenType::OpenContainer) TRY(WriteIndent(ctx));
    TRY(Append(ctx, c));
    ctx.last_type = WrittenType::CloseContainer;
    return k_success;
}

} // namespace json::detail

namespace json {

void ResetWriter(WriteContext& ctx) {
    ctx.current_indent = 0;
    ctx.last_type = WrittenType::None;
}

ErrorCodeOr<void> WriteKey(WriteContext& ctx, String key) {
    using namespace detail;
    ASSERT(ctx.last_type != WrittenType::Key); // can't have multiple keys
    ASSERT(ctx.last_type != WrittenType::None); // the first item in a json file must be a container

    TRY(WriteCommaAndNewLine(ctx));
    TRY(WriteIndent(ctx));
    TRY(Append(ctx, '\"'));
    TRY(EncodeString(key, ctx.out));
    TRY(Append(ctx, "\":"));
    if (ctx.add_whitespace) TRY(Append(ctx, ' '));
    ctx.last_type = WrittenType::Key;
    return k_success;
}

ErrorCodeOr<void> WriteKeyObjectBegin(WriteContext& ctx, String key) {
    TRY(WriteKey(ctx, key));
    TRY(WriteObjectBegin(ctx));
    return k_success;
}

ErrorCodeOr<void> WriteKeyArrayBegin(WriteContext& ctx, String key) {
    TRY(WriteKey(ctx, key));
    TRY(WriteArrayBegin(ctx));
    return k_success;
}

ErrorCodeOr<void> WriteValue(WriteContext& ctx, bool val) {
    using namespace detail;
    TRY(WriteValueIndent(ctx));
    return Append(ctx, val ? "true"_s : "false"_s);
}

ErrorCodeOr<void> WriteNull(WriteContext& ctx) {
    using namespace detail;
    TRY(WriteValueIndent(ctx));
    return Append(ctx, "null");
}

ErrorCodeOr<void> WriteValue(WriteContext& ctx, String val) {
    using namespace detail;

    TRY(WriteValueIndent(ctx));
    TRY(Append(ctx, '\"'));
    TRY(EncodeString(val, ctx.out));
    TRY(Append(ctx, '\"'));
    return k_success;
}

ErrorCodeOr<void> WriteValue(WriteContext& ctx, DateAndTime val) {
    using namespace detail;

    TRY(WriteValueIndent(ctx));
    TRY(Append(ctx, '\"'));
    TRY(ValueToString(ctx.out, val, {.rfc3339_utc = true}));
    TRY(Append(ctx, '\"'));
    return k_success;
}

ErrorCodeOr<void> WriteKeyNull(WriteContext& ctx, String key) {
    TRY(WriteKey(ctx, key));
    return WriteNull(ctx);
}

} // namespace json

TEST_CASE(TestJsonWriter) {
    using namespace json;

    AllocatingWriter output {Malloc::Instance()};

    SUBCASE("basics") {
        json::WriteContext write_ctx {.out = output.writer, .add_whitespace = true};

        {
            TRY(WriteObjectBegin(write_ctx));
            DEFER { REQUIRE_UNWRAP(WriteObjectEnd(write_ctx)); };

            u8 const v1 {};
            u16 const v2 {};
            u32 const v3 {};
            u64 const v4 {};
            s8 const v5 {};
            s16 const v6 {};
            s32 const v7 {};
            s64 const v8 {};
            f32 const v10 {};
            f64 const v11 {};
            bool const v12 {};

            TRY(WriteKeyValue(write_ctx, "smol", 1.0 / 7.0));
            TRY(WriteKeyValue(write_ctx, "big", Pow(k_pi<>, 25.0f)));

            TRY(WriteKeyValue(write_ctx, "v1", v1));
            TRY(WriteKeyValue(write_ctx, "v2", v2));
            TRY(WriteKeyValue(write_ctx, "v3", v3));
            TRY(WriteKeyValue(write_ctx, "v4", v4));
            TRY(WriteKeyValue(write_ctx, "v5", v5));
            TRY(WriteKeyValue(write_ctx, "v6", v6));
            TRY(WriteKeyValue(write_ctx, "v7", v7));
            TRY(WriteKeyValue(write_ctx, "v8", v8));
            TRY(WriteKeyValue(write_ctx, "v10", v10));
            TRY(WriteKeyValue(write_ctx, "v11", v11));
            TRY(WriteKeyValue(write_ctx, "v12", v12));
            TRY(WriteKeyNull(write_ctx, "null"));

            TRY(WriteKeyValue(write_ctx, "key", 100));
            TRY(WriteKeyValue(write_ctx, "key2", 0.4));
            TRY(WriteKeyValue(write_ctx, "key", "string"));

            auto strs = ArrayT<String>({"hey", "ho", "yo"});
            TRY(WriteKeyValue(write_ctx, "string array", strs.Items()));

            {
                TRY(WriteKeyArrayBegin(write_ctx, "array"));
                DEFER { REQUIRE_UNWRAP(WriteArrayEnd(write_ctx)); };

                TRY(WriteValue(write_ctx, v1));
                TRY(WriteValue(write_ctx, v2));
                TRY(WriteValue(write_ctx, v3));
                TRY(WriteValue(write_ctx, v4));
                TRY(WriteValue(write_ctx, v5));
                TRY(WriteValue(write_ctx, v6));
                TRY(WriteValue(write_ctx, v7));
                TRY(WriteValue(write_ctx, v8));
                TRY(WriteValue(write_ctx, v10));
                TRY(WriteValue(write_ctx, v11));
                TRY(WriteValue(write_ctx, v12));
                TRY(WriteNull(write_ctx));

                TRY(WriteValue(write_ctx, "string"));

                TRY(WriteValue(write_ctx, strs.Items()));
            }
        }

        tester.log.Debug("{}", output.WrittenString());

        ReadContext read_ctx {.text = output.WrittenString(), .scratch = tester.scratch_arena};
        CHECK(!SkipValue(read_ctx).HasError());
        CHECK(!ExpectEnd(read_ctx).HasError());
    }

    SUBCASE("utf8") {
        json::WriteContext write_ctx {.out = output.writer, .add_whitespace = false};
        TRY(WriteArrayBegin(write_ctx));
        TRY(WriteValue(write_ctx, "H:/Floe PresetsÉe"));
        TRY(WriteArrayEnd(write_ctx));

        tester.log.Debug("{}", output.WrittenString());
        CHECK_EQ(output.WrittenString(), "[\"H:/Floe PresetsÉe\"]"_s);
    }

    SUBCASE("date and time") {
        json::WriteContext write_ctx {.out = output.writer, .add_whitespace = false};
        TRY(WriteObjectBegin(write_ctx));
        TRY(WriteKeyValue(write_ctx,
                          "at",
                          DateAndTime {
                              .year = 2021,
                              .months_since_jan = 1,
                              .day_of_month = 1,
                              .hour = 12,
                              .minute = 30,
                              .second = 45,
                              .millisecond = 123,
                          }));
        TRY(WriteObjectEnd(write_ctx));

        CHECK_EQ(output.WrittenString(), "{\"at\":\"2021-02-01T12:30:45.123Z\"}"_s);
    }

    SUBCASE("escapes after multi-byte utf8") {
        CHECK_EQ(EncodeString("é\"€\\é\n", tester.scratch_arena), "é\\\"€\\\\é\\n"_s);
        CHECK_EQ(EncodeString("\x01\x1f", tester.scratch_arena), "\\u0001\\u001f"_s);
    }
    return k_success;
}

TEST_REGISTRATION(RegisterJsonWriterTests) { REGISTER_TEST(TestJsonWriter); }
