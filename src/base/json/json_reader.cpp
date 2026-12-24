// Copyright 2025 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "json_reader.hpp"

#include "base/testing/test_framework.hpp"

namespace json {

static ReadError Error(ReadContext const& ctx, String message) {
    return {.message = message, .byte_offset = ctx.pos};
}

static VoidOrError<ReadError> SkipWhitespaceAndComments(ReadContext& ctx) {
    auto const text = ctx.text;
    while (ctx.pos != text.size) {
        auto const character = text[ctx.pos];
        if (IsWhitespace(character)) {
            ++ctx.pos;
            continue;
        }
        if (character != '/' || !ctx.settings.allow_comments) break;

        if (StartsWithSpan(text.SubSpan(ctx.pos), "//"_s)) {
            while (ctx.pos != text.size && !IsEndOfLine(text[ctx.pos]))
                ++ctx.pos;
        } else if (StartsWithSpan(text.SubSpan(ctx.pos), "/*"_s)) {
            auto const comment_end = FindSpan(text, "*/"_s, ctx.pos + 2);
            if (!comment_end) return Error(ctx, "No end of comment");
            ctx.pos = *comment_end + 2;
        } else {
            return Error(ctx, "Unexpected character");
        }
    }
    return k_success;
}

static String LexWord(ReadContext& ctx) {
    auto const start = ctx.pos;
    while (ctx.pos != ctx.text.size) {
        auto const character = ctx.text[ctx.pos];
        if (!IsAlphanum(character) && character != '_') break;
        ++ctx.pos;
    }
    return ctx.text.SubSpan(start, ctx.pos - start);
}

static ValueOrError<String, ReadError> Unescape(ReadContext& ctx, String escaped) {
    // Every escape sequence is at least as long as the UTF-8 that it produces.
    auto const unescaped = ctx.scratch.Alloc<char>(escaped.size);
    usize unescaped_size = 0;

    usize index = 0;
    while (index != escaped.size) {
        auto const character = escaped[index++];
        if (character != '\\') {
            unescaped[unescaped_size++] = character;
            continue;
        }

        ASSERT(index != escaped.size);
        auto const escape_type = escaped[index++];
        switch (escape_type) {
            case '"':
            case '\\':
            case '/': unescaped[unescaped_size++] = escape_type; break;
            case 'b': unescaped[unescaped_size++] = '\b'; break;
            case 'f': unescaped[unescaped_size++] = '\f'; break;
            case 'n': unescaped[unescaped_size++] = '\n'; break;
            case 'r': unescaped[unescaped_size++] = '\r'; break;
            case 't': unescaped[unescaped_size++] = '\t'; break;
            case 'u': {
                auto const hex_digits = escaped.SubSpan(index, 4);
                if (hex_digits.size != 4) return Error(ctx, "Invalid escape characters");
                for (auto const hex_digit : hex_digits)
                    if (!IsHexDigit(hex_digit)) return Error(ctx, "Invalid escape characters");
                index += 4;

                auto const codepoint = ParseInt(hex_digits, ParseIntBase::Hexadecimal).Value();
                if (codepoint < 0x80) {
                    unescaped[unescaped_size++] = (char)codepoint;
                } else if (codepoint < 0x800) {
                    unescaped[unescaped_size++] = (char)((codepoint >> 6) | 0xC0);
                    unescaped[unescaped_size++] = (char)((codepoint & 0x3F) | 0x80);
                } else {
                    unescaped[unescaped_size++] = (char)((codepoint >> 12) | 0xE0);
                    unescaped[unescaped_size++] = (char)(((codepoint >> 6) & 0x3F) | 0x80);
                    unescaped[unescaped_size++] = (char)((codepoint & 0x3F) | 0x80);
                }
                break;
            }
            default: return Error(ctx, "Invalid escape characters");
        }
    }

    return String {unescaped.data, unescaped_size};
}

static ValueOrError<String, ReadError> LexString(ReadContext& ctx) {
    auto const text = ctx.text;
    ASSERT(text[ctx.pos] == '"');

    auto const start = ctx.pos + 1;
    auto end = start;
    bool has_escapes = false;
    while (true) {
        if (end == text.size) return Error(ctx, "Expected quote at end of string");
        if (text[end] == '"') break;
        if (text[end] == '\\') {
            has_escapes = true;
            ++end;
            if (end == text.size) return Error(ctx, "Expected quote at end of string");
        }
        ++end;
    }

    auto const contents = text.SubSpan(start, end - start);
    if (!has_escapes) {
        ctx.pos = end + 1;
        return contents;
    }

    auto const unescaped = TRY(Unescape(ctx, contents));
    ctx.pos = end + 1;
    return unescaped;
}

struct Number {
    bool is_integer;
    s64 integer;
    f64 real;
};

static ValueOrError<Number, ReadError> LexNumber(ReadContext& ctx) {
    auto const text = ctx.text;
    auto end = ctx.pos + 1;
    while (end != text.size && Contains("0123456789.eE-+"_s, text[end]))
        ++end;
    auto const number_text = text.SubSpan(ctx.pos, end - ctx.pos);

    usize num_chars_read = 0;

    auto const has_fraction_or_exponent =
        Contains(number_text, '.') || Contains(number_text, 'e') || Contains(number_text, 'E');
    if (!has_fraction_or_exponent) {
        if (auto const integer = ParseInt(number_text, ParseIntBase::Decimal, &num_chars_read);
            integer && num_chars_read == number_text.size) {
            ctx.pos = end;
            return Number {.is_integer = true, .integer = *integer, .real = (f64)*integer};
        }
    }

    // Integers too large for an s64 also end up here.
    auto const real = ParseFloat(number_text, &num_chars_read);
    if (!real || num_chars_read != number_text.size)
        return Error(ctx, "The number is not in a correct format");
    ctx.pos = end;
    return Number {.is_integer = false, .integer = 0, .real = *real};
}

ValueOrError<ValueType, ReadError> PeekType(ReadContext& ctx) {
    ASSERT(ctx.value_pending);
    TRY(SkipWhitespaceAndComments(ctx));
    if (ctx.pos == ctx.text.size) return Error(ctx, "Unexpected end of file");

    auto const character = ctx.text[ctx.pos];
    switch (character) {
        case '{': return ValueType::Object;
        case '[': return ValueType::Array;
        case '"': return ValueType::String;
        case 't':
        case 'f': return ValueType::Bool;
        case 'n': return ValueType::Null;
        case '-': return ValueType::Number;
        default: break;
    }
    if (IsDigit(character)) return ValueType::Number;
    return Error(ctx, "Unexpected character");
}

static VoidOrError<ReadError> BeginContainer(ReadContext& ctx, ValueType container_type) {
    if (TRY(PeekType(ctx)) != container_type)
        return Error(ctx,
                     container_type == ValueType::Object ? "Expected an object"_s : "Expected an array"_s);
    ++ctx.pos;
    ctx.value_pending = false;
    ctx.at_container_start = true;
    return k_success;
}

// Returns false if the container has ended.
static ValueOrError<bool, ReadError> AdvanceToNextItem(ReadContext& ctx, char close_character) {
    ASSERT(!ctx.value_pending);
    auto const text = ctx.text;
    auto const is_first_item = Exchange(ctx.at_container_start, false);

    TRY(SkipWhitespaceAndComments(ctx));
    if (ctx.pos == text.size) return Error(ctx, "Unexpected end of file");
    if (text[ctx.pos] == close_character) {
        ++ctx.pos;
        return false;
    }
    if (is_first_item) return true;

    if (text[ctx.pos] != ',') return Error(ctx, "Expected a comma or the end of the container");
    ++ctx.pos;

    TRY(SkipWhitespaceAndComments(ctx));
    if (ctx.pos != text.size && text[ctx.pos] == close_character) {
        if (!ctx.settings.allow_trailing_commas) return Error(ctx, "Trailing commas are not allowed");
        ++ctx.pos;
        return false;
    }
    return true;
}

VoidOrError<ReadError> BeginObject(ReadContext& ctx) { return BeginContainer(ctx, ValueType::Object); }

ValueOrError<Optional<String>, ReadError> NextKey(ReadContext& ctx) {
    if (!TRY(AdvanceToNextItem(ctx, '}'))) return Optional<String> {};

    auto const text = ctx.text;
    if (ctx.pos == text.size) return Error(ctx, "Unexpected end of file");

    String key {};
    if (text[ctx.pos] == '"')
        key = TRY(LexString(ctx));
    else if (ctx.settings.allow_keys_without_quotes && IsAlpha(text[ctx.pos]))
        key = LexWord(ctx);
    else
        return Error(ctx, "Expected a key");

    TRY(SkipWhitespaceAndComments(ctx));
    if (ctx.pos == text.size || text[ctx.pos] != ':') return Error(ctx, "Expected a colon");
    ++ctx.pos;

    ctx.value_pending = true;
    return Optional<String> {key};
}

VoidOrError<ReadError> BeginArray(ReadContext& ctx) { return BeginContainer(ctx, ValueType::Array); }

ValueOrError<bool, ReadError> NextElement(ReadContext& ctx) {
    auto const has_element = TRY(AdvanceToNextItem(ctx, ']'));
    ctx.value_pending = has_element;
    return has_element;
}

ValueOrError<String, ReadError> ReadString(ReadContext& ctx) {
    if (TRY(PeekType(ctx)) != ValueType::String) return Error(ctx, "Expected a string");
    auto const string = TRY(LexString(ctx));
    ctx.value_pending = false;
    return string;
}

ValueOrError<bool, ReadError> ReadBool(ReadContext& ctx) {
    if (TRY(PeekType(ctx)) != ValueType::Bool) return Error(ctx, "Expected a boolean");
    auto const start = ctx.pos;
    auto const word = LexWord(ctx);
    ctx.value_pending = false;
    if (word == "true"_s) return true;
    if (word == "false"_s) return false;
    ctx.pos = start;
    return Error(ctx, "Unknown alphanumeric value");
}

ValueOrError<f64, ReadError> ReadFloat(ReadContext& ctx) {
    if (TRY(PeekType(ctx)) != ValueType::Number) return Error(ctx, "Expected a number");
    auto const number = TRY(LexNumber(ctx));
    ctx.value_pending = false;
    return number.real;
}

ValueOrError<s64, ReadError> ReadInt(ReadContext& ctx) {
    if (TRY(PeekType(ctx)) != ValueType::Number) return Error(ctx, "Expected an integer");
    auto const start = ctx.pos;
    auto const number = TRY(LexNumber(ctx));
    ctx.value_pending = false;
    if (!number.is_integer) {
        ctx.pos = start;
        return Error(ctx, "Expected an integer");
    }
    return number.integer;
}

static VoidOrError<ReadError> SkipValueAtDepth(ReadContext& ctx, u32 depth) {
    // Skipping recurses, so the depth is limited to protect the stack.
    if (depth == 128) return Error(ctx, "Nesting is too deep");

    switch (TRY(PeekType(ctx))) {
        case ValueType::Null:
        case ValueType::Bool: {
            auto const start = ctx.pos;
            auto const word = LexWord(ctx);
            if (word != "null"_s && word != "true"_s && word != "false"_s) {
                ctx.pos = start;
                return Error(ctx, "Unknown alphanumeric value");
            }
            break;
        }
        case ValueType::Number: {
            TRY(LexNumber(ctx));
            break;
        }
        case ValueType::String: {
            TRY(LexString(ctx));
            break;
        }
        case ValueType::Object: {
            TRY(BeginObject(ctx));
            while (TRY(NextKey(ctx)))
                TRY(SkipValueAtDepth(ctx, depth + 1));
            break;
        }
        case ValueType::Array: {
            TRY(BeginArray(ctx));
            while (TRY(NextElement(ctx)))
                TRY(SkipValueAtDepth(ctx, depth + 1));
            break;
        }
    }
    ctx.value_pending = false;
    return k_success;
}

VoidOrError<ReadError> SkipValue(ReadContext& ctx) { return SkipValueAtDepth(ctx, 0); }

VoidOrError<ReadError> ExpectEnd(ReadContext& ctx) {
    ASSERT(!ctx.value_pending);
    TRY(SkipWhitespaceAndComments(ctx));
    if (ctx.pos != ctx.text.size) return Error(ctx, "Unexpected content after the end");
    return k_success;
}

ValueOrError<Optional<String>, ReadError> ReadStringOrSkip(ReadContext& ctx) {
    if (TRY(PeekType(ctx)) != ValueType::String) {
        TRY(SkipValue(ctx));
        return Optional<String> {};
    }
    return Optional<String> {TRY(ReadString(ctx))};
}

ValueOrError<Optional<bool>, ReadError> ReadBoolOrSkip(ReadContext& ctx) {
    if (TRY(PeekType(ctx)) != ValueType::Bool) {
        TRY(SkipValue(ctx));
        return Optional<bool> {};
    }
    return Optional<bool> {TRY(ReadBool(ctx))};
}

ValueOrError<Optional<s64>, ReadError> ReadIntOrSkip(ReadContext& ctx) {
    if (TRY(PeekType(ctx)) != ValueType::Number) {
        TRY(SkipValue(ctx));
        return Optional<s64> {};
    }
    auto const number = TRY(LexNumber(ctx));
    ctx.value_pending = false;
    if (!number.is_integer) return Optional<s64> {};
    return Optional<s64> {number.integer};
}

static ValueOrError<bool, ReadError> BeginContainerOrSkip(ReadContext& ctx, ValueType container_type) {
    if (TRY(PeekType(ctx)) != container_type) {
        TRY(SkipValue(ctx));
        return false;
    }
    TRY(BeginContainer(ctx, container_type));
    return true;
}

ValueOrError<bool, ReadError> BeginObjectOrSkip(ReadContext& ctx) {
    return BeginContainerOrSkip(ctx, ValueType::Object);
}

ValueOrError<bool, ReadError> BeginArrayOrSkip(ReadContext& ctx) {
    return BeginContainerOrSkip(ctx, ValueType::Array);
}

} // namespace json

static VoidOrError<json::ReadError>
SkipWholeDocument(String text, Arena& scratch, json::ReaderSettings settings = {}) {
    json::ReadContext ctx {.text = text, .scratch = scratch, .settings = settings};
    TRY(json::SkipValue(ctx));
    TRY(json::ExpectEnd(ctx));
    return k_success;
}

#define REQUIRE_READ(expression)                                                                             \
    ({                                                                                                       \
        auto json_read_outcome = (expression);                                                               \
        REQUIRE(!json_read_outcome.HasError());                                                              \
        json_read_outcome.ReleaseValue();                                                                    \
    })

TEST_CASE(TestJsonReader) {
    using namespace json;
    auto& scratch = tester.scratch_arena;

    SUBCASE("walking a document") {
        String const text = R"foo(
        {
            "name" : "Wraith",
            "param" : {
                "value" : 0.1,
                "hash" : 987234
            },
            "packs" : [
                { "name" : "abc", "hash" : 923847 },
                { "name" : "def", "hash" : 58467 }
            ],
            "numbers" : [ 0, 5, 6, 7, 8 ],
            "empty object" : {},
            "empty array" : [],
            "boolean" : true,
            "nothing" : null
        }
        )foo";

        String name {};
        f64 param_value {};
        s64 param_hash {};
        BoundedArray<String, 4> pack_names {};
        s64 pack_hash_sum {};
        s64 number_sum {};
        bool boolean {};
        u32 num_unknown_keys {};

        ReadContext ctx {.text = text, .scratch = scratch};
        REQUIRE_READ(BeginObject(ctx));
        while (auto const key = REQUIRE_READ(NextKey(ctx))) {
            if (*key == "name"_s) {
                name = REQUIRE_READ(ReadString(ctx));
            } else if (*key == "param"_s) {
                REQUIRE_READ(BeginObject(ctx));
                while (auto const param_key = REQUIRE_READ(NextKey(ctx)))
                    if (*param_key == "value"_s)
                        param_value = REQUIRE_READ(ReadFloat(ctx));
                    else if (*param_key == "hash"_s)
                        param_hash = REQUIRE_READ(ReadInt(ctx));
                    else
                        REQUIRE_READ(SkipValue(ctx));
            } else if (*key == "packs"_s) {
                REQUIRE_READ(BeginArray(ctx));
                while (REQUIRE_READ(NextElement(ctx))) {
                    REQUIRE_READ(BeginObject(ctx));
                    while (auto const pack_key = REQUIRE_READ(NextKey(ctx)))
                        if (*pack_key == "name"_s)
                            Append(pack_names, REQUIRE_READ(ReadString(ctx)));
                        else if (*pack_key == "hash"_s)
                            pack_hash_sum += REQUIRE_READ(ReadInt(ctx));
                        else
                            REQUIRE_READ(SkipValue(ctx));
                }
            } else if (*key == "numbers"_s) {
                REQUIRE_READ(BeginArray(ctx));
                while (REQUIRE_READ(NextElement(ctx)))
                    number_sum += REQUIRE_READ(ReadInt(ctx));
            } else if (*key == "boolean"_s) {
                boolean = REQUIRE_READ(ReadBool(ctx));
            } else {
                ++num_unknown_keys;
                REQUIRE_READ(SkipValue(ctx));
            }
        }
        REQUIRE_READ(ExpectEnd(ctx));

        CHECK_EQ(name, "Wraith"_s);
        CHECK_EQ(param_value, 0.1);
        CHECK_EQ(param_hash, 987234);
        REQUIRE(pack_names.size == 2);
        CHECK_EQ(pack_names[0], "abc"_s);
        CHECK_EQ(pack_names[1], "def"_s);
        CHECK_EQ(pack_hash_sum, 923847 + 58467);
        CHECK_EQ(number_sum, 26);
        CHECK(boolean);
        CHECK_EQ(num_unknown_keys, 3u);
    }

    SUBCASE("top-level scalars") {
        {
            ReadContext ctx {.text = " \"hello\" "_s, .scratch = scratch};
            CHECK_EQ(REQUIRE_READ(PeekType(ctx)), ValueType::String);
            CHECK_EQ(REQUIRE_READ(ReadString(ctx)), "hello"_s);
            REQUIRE_READ(ExpectEnd(ctx));
        }
        {
            ReadContext ctx {.text = "-42"_s, .scratch = scratch};
            CHECK_EQ(REQUIRE_READ(PeekType(ctx)), ValueType::Number);
            CHECK_EQ(REQUIRE_READ(ReadInt(ctx)), -42);
            REQUIRE_READ(ExpectEnd(ctx));
        }
        {
            ReadContext ctx {.text = "false"_s, .scratch = scratch};
            CHECK_EQ(REQUIRE_READ(PeekType(ctx)), ValueType::Bool);
            CHECK(!REQUIRE_READ(ReadBool(ctx)));
        }
        {
            ReadContext ctx {.text = "null"_s, .scratch = scratch};
            CHECK_EQ(REQUIRE_READ(PeekType(ctx)), ValueType::Null);
            REQUIRE_READ(SkipValue(ctx));
            REQUIRE_READ(ExpectEnd(ctx));
        }
    }

    SUBCASE("numbers") {
        {
            ReadContext ctx {.text = "[3, 2.5, 1e2, 99999999999999999999]"_s, .scratch = scratch};
            REQUIRE_READ(BeginArray(ctx));
            REQUIRE(REQUIRE_READ(NextElement(ctx)));
            CHECK_EQ(REQUIRE_READ(ReadFloat(ctx)), 3.0);
            REQUIRE(REQUIRE_READ(NextElement(ctx)));
            CHECK_EQ(REQUIRE_READ(ReadFloat(ctx)), 2.5);
            REQUIRE(REQUIRE_READ(NextElement(ctx)));
            CHECK_EQ(REQUIRE_READ(ReadFloat(ctx)), 100.0);
            REQUIRE(REQUIRE_READ(NextElement(ctx)));
            CHECK_EQ(REQUIRE_READ(ReadFloat(ctx)), 1e20);
            CHECK(!REQUIRE_READ(NextElement(ctx)));
        }
        for (auto const not_an_integer : Array {"2.5"_s, "1e2"_s, "99999999999999999999"_s, "\"3\""_s}) {
            ReadContext ctx {.text = not_an_integer, .scratch = scratch};
            CHECK(ReadInt(ctx).HasError());
        }
    }

    SUBCASE("a wrong type is an error") {
        for (auto const text : Array {"5"_s, "true"_s, "null"_s, "{}"_s, "[]"_s}) {
            ReadContext ctx {.text = text, .scratch = scratch};
            CHECK(ReadString(ctx).HasError());
        }
        for (auto const text : Array {"\"5\""_s, "true"_s, "null"_s, "{}"_s, "[]"_s}) {
            ReadContext ctx {.text = text, .scratch = scratch};
            CHECK(ReadFloat(ctx).HasError());
        }
        for (auto const text : Array {"\"true\""_s, "1"_s, "null"_s, "{}"_s, "[]"_s, "truthy"_s}) {
            ReadContext ctx {.text = text, .scratch = scratch};
            CHECK(ReadBool(ctx).HasError());
        }
        {
            ReadContext ctx {.text = "[]"_s, .scratch = scratch};
            CHECK(BeginObject(ctx).HasError());
        }
        {
            ReadContext ctx {.text = "{}"_s, .scratch = scratch};
            CHECK(BeginArray(ctx).HasError());
        }
    }

    SUBCASE("OrSkip leaves out values of the wrong type") {
        String const text =
            R"foo([ "a", 1, 2.5, true, null, {"k": [1, 2]}, [{"k": "v"}], "b", false, -7 ])foo";

        BoundedArray<String, 10> strings {};
        {
            ReadContext ctx {.text = text, .scratch = scratch};
            REQUIRE_READ(BeginArray(ctx));
            while (REQUIRE_READ(NextElement(ctx)))
                if (auto const string = REQUIRE_READ(ReadStringOrSkip(ctx))) Append(strings, *string);
            REQUIRE_READ(ExpectEnd(ctx));
        }
        REQUIRE(strings.size == 2);
        CHECK_EQ(strings[0], "a"_s);
        CHECK_EQ(strings[1], "b"_s);

        BoundedArray<s64, 10> integers {};
        {
            ReadContext ctx {.text = text, .scratch = scratch};
            REQUIRE_READ(BeginArray(ctx));
            while (REQUIRE_READ(NextElement(ctx)))
                if (auto const integer = REQUIRE_READ(ReadIntOrSkip(ctx))) Append(integers, *integer);
            REQUIRE_READ(ExpectEnd(ctx));
        }
        REQUIRE(integers.size == 2);
        CHECK_EQ(integers[0], 1);
        CHECK_EQ(integers[1], -7);

        BoundedArray<bool, 10> booleans {};
        {
            ReadContext ctx {.text = text, .scratch = scratch};
            REQUIRE_READ(BeginArray(ctx));
            while (REQUIRE_READ(NextElement(ctx)))
                if (auto const boolean = REQUIRE_READ(ReadBoolOrSkip(ctx))) Append(booleans, *boolean);
            REQUIRE_READ(ExpectEnd(ctx));
        }
        REQUIRE(booleans.size == 2);
        CHECK(booleans[0]);
        CHECK(!booleans[1]);

        u32 num_objects = 0;
        u32 num_arrays = 0;
        {
            ReadContext ctx {.text = text, .scratch = scratch};
            REQUIRE_READ(BeginArray(ctx));
            while (REQUIRE_READ(NextElement(ctx))) {
                if (!REQUIRE_READ(BeginObjectOrSkip(ctx))) continue;
                ++num_objects;
                while (REQUIRE_READ(NextKey(ctx)))
                    REQUIRE_READ(SkipValue(ctx));
            }
            REQUIRE_READ(ExpectEnd(ctx));
        }
        {
            ReadContext ctx {.text = text, .scratch = scratch};
            REQUIRE_READ(BeginArray(ctx));
            while (REQUIRE_READ(NextElement(ctx))) {
                if (!REQUIRE_READ(BeginArrayOrSkip(ctx))) continue;
                ++num_arrays;
                while (REQUIRE_READ(NextElement(ctx)))
                    REQUIRE_READ(SkipValue(ctx));
            }
            REQUIRE_READ(ExpectEnd(ctx));
        }
        CHECK_EQ(num_objects, 1u);
        CHECK_EQ(num_arrays, 1u);
    }

    SUBCASE("duplicate and empty keys are all given") {
        ReadContext ctx {.text = R"foo({"a": 1, "": 2, "a": 3})foo"_s, .scratch = scratch};
        BoundedArray<String, 3> keys {};
        REQUIRE_READ(BeginObject(ctx));
        while (auto const key = REQUIRE_READ(NextKey(ctx))) {
            Append(keys, *key);
            REQUIRE_READ(SkipValue(ctx));
        }
        REQUIRE(keys.size == 3);
        CHECK_EQ(keys[0], "a"_s);
        CHECK_EQ(keys[1], ""_s);
        CHECK_EQ(keys[2], "a"_s);
    }

    SUBCASE("JSON checker pass1") {
        // http://json.org/JSON_checker/
        String const text = R"foo(
        [
            "JSON Test Pattern pass1",
            {"object with 1 member":["array with 1 element"]},
            {},
            [],
            -42,
            true,
            false,
            null,
            {
                "integer": 1234567890,
                "real": -9876.543210,
                "e": 0.123456789e-12,
                "E": 1.234567890E+34,
                "":  23456789012E66,
                "zero": 0,
                "one": 1,
                "space": " ",
                "quote": "\"",
                "backslash": "\\",
                "controls": "\b\f\n\r\t",
                "slash": "/ & \/",
                "alpha": "abcdefghijklmnopqrstuvwyz",
                "ALPHA": "ABCDEFGHIJKLMNOPQRSTUVWYZ",
                "digit": "0123456789",
                "0123456789": "digit",
                "special": "`1~!@#$%^&*()_+-={':[,]}|;.</>?",
                "hex": "\u0123\u4567\u89AB\uCDEF\uabcd\uef4A",
                "true": true,
                "false": false,
                "null": null,
                "array":[  ],
                "object":{  },
                "address": "50 St. James Street",
                "url": "http://www.JSON.org/",
                "comment": "// /* <!-- --",
                "# -- --> */": " ",
                " s p a c e d " :[1,2 , 3

        ,

        4 , 5        ,          6           ,7        ],"compact":[1,2,3,4,5,6,7],
                "jsontext": "{\"object with 1 member\":[\"array with 1 element\"]}",
                "quotes": "&#34; \u0022 %22 0x22 034 &#x22;",
                "\/\\\"\uCAFE\uBABE\uAB98\uFCDE\ubcda\uef4A\b\f\n\r\t`1~!@#$%^&*()_+-=[]{}|;:',./<>?"
        : "A key can be any string"
            },
            0.5 ,98.6
        ,
        99.44
        ,

        1066,
        1e1,
        0.1e1,
        1e-1,
        1e00,2e+00,2e-00
        ,"rosebud"]

        )foo";

        REQUIRE(!SkipWholeDocument(text, scratch).HasError());
    }

    SUBCASE("nesting") {
        REQUIRE(!SkipWholeDocument("[[[[[[[[[[[[[[[[[[[[[[[[[\"hello\"]]]]]]]]]]]]]]]]]]]]]]]]]", scratch)
                     .HasError());

        Array<char, 1024> too_deep_storage;
        FixedWriter too_deep {too_deep_storage};
        too_deep.AppendCharRepeated('[', 500);
        too_deep.AppendCharRepeated(']', 500);
        CHECK(SkipWholeDocument(too_deep.WrittenString(), scratch).HasError());
    }

    SUBCASE("should fail") {
        for (auto const text : Array {
                 ""_s,
                 "  "_s,
                 "[\"mismatch\"}"_s,
                 "{\"mismatch\":1]"_s,
                 "{\"nope\"}"_s,
                 "[0e]"_s,
                 "[0.0e]"_s,
                 "[0.0e-]"_s,
                 "[0.0e+]"_s,
                 "[1e+]"_s,
                 "[-]"_s,
                 "[1-2]"_s,
                 "{e}"_s,
                 "{1}"_s,
                 "[\"Colon instead of comma\": false]"_s,
                 "[0,]"_s,
                 "[,0]"_s,
                 "[0,,1]"_s,
                 "[0 1]"_s,
                 "{\"key\":\"value\",}"_s,
                 "{\"key\" \"value\"}"_s,
                 "{\"key\":}"_s,
                 "{no_quotes:\"str\"}"_s,
                 "{\"key\":no_quotes}"_s,
                 "[\"unterminated]"_s,
                 "[\"unterminated\\\"]"_s,
                 "[\"bad escape \\x\"]"_s,
                 "[\"bad escape \\u12G4\"]"_s,
                 "[\"bad escape \\u12\"]"_s,
                 "[nul]"_s,
                 "[truthy]"_s,
                 "[0"_s,
                 "{\"key\":0"_s,
                 "{} {}"_s,
                 "[] x"_s,
                 "// comment\n[]"_s,
             }) {
            CAPTURE(text);
            auto const outcome = SkipWholeDocument(text, scratch);
            REQUIRE(outcome.HasError());
            tester.log.Debug("{}: {}", outcome.Error().byte_offset, outcome.Error().message);
        }
    }

    SUBCASE("error offset") {
        auto const outcome = SkipWholeDocument("{\"a\": 1, \"b\": x}"_s, scratch);
        REQUIRE(outcome.HasError());
        CHECK_EQ(outcome.Error().byte_offset, 14uz);
    }

    SUBCASE("extra settings") {
        String const text = R"foo(
        {
            // "name" : "Wraith",
            /* "param" : {
                "value" : 0.1,
                "hash" : 987234,
            }, */
            "packs" : [
                {
                    "name" : "abc",
                    "hash" : 923847
                },
                {
                    "name" : "def",
                    "hash" : 58467
                }
            ],
            "numbers" : [ 0, 5, 6, 7, 8, ],
            "boolean" : false,
            key_without_quotes : 10,
        }
        // the end)foo";
        REQUIRE(SkipWholeDocument(text, scratch).HasError());
        REQUIRE(!SkipWholeDocument(text,
                                   scratch,
                                   {
                                       .allow_comments = true,
                                       .allow_trailing_commas = true,
                                       .allow_keys_without_quotes = true,
                                   })
                     .HasError());
        CHECK(SkipWholeDocument("[] /* unterminated"_s, scratch, {.allow_comments = true}).HasError());
    }

    SUBCASE("newlines") { REQUIRE(!SkipWholeDocument("{\"foo\":\r\n\"val\"}", scratch).HasError()); }

    SUBCASE("escape codes") {
        ReadContext ctx {
            .text = R"foo({
            "it\u0065m": "value  \u000f \uFFFF \n \r \t \\ \" \/"
        })foo"_s,
            .scratch = scratch,
        };
        REQUIRE_READ(BeginObject(ctx));
        auto const key = REQUIRE_READ(NextKey(ctx));
        REQUIRE(key);
        CHECK_EQ(*key, "item"_s);
        CHECK_EQ(REQUIRE_READ(ReadString(ctx)), "value  \u000f \uFFFF \n \r \t \\ \" /"_s);
        CHECK(!REQUIRE_READ(NextKey(ctx)));
        REQUIRE_READ(ExpectEnd(ctx));
    }

    return k_success;
}

TEST_REGISTRATION(RegisterJsonReaderTests) { REGISTER_TEST(TestJsonReader); }
