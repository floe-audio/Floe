// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tests/framework.hpp"

TEST_CASE(TestBoundedString) {
    SUBCASE("write") {
        BoundedString<8> str;
        CHECK_EQ(str, ""_s);

        WriteAdvanceTruncating(str, "0123"_s);
        WriteAdvanceTruncating(str, ""_s);
        CHECK_EQ(str, "0123"_s);

        // filling it exactly
        WriteAdvanceTruncating(str, "4567"_s);
        CHECK_EQ(str, "01234567"_s);

        // full
        WriteAdvanceTruncating(str, "89"_s);
        CHECK_EQ(str, "01234567"_s);
    }

    SUBCASE("write keeps as much as fits") {
        BoundedString<8> str;
        WriteAdvanceTruncating(str, "01234"_s);
        WriteAdvanceTruncating(str, "56789"_s);
        CHECK_EQ(str, "01234567"_s);
    }

    SUBCASE("format") {
        BoundedString<8> str;
        fmt::FormatAdvanceTruncating(str, "{}-{}", 12, "ab"_s);
        CHECK_EQ(str, "12-ab"_s);

        // keeps as much as fits
        fmt::FormatAdvanceTruncating(str, "{}", 3456789);
        CHECK_EQ(str, "12-ab345"_s);

        // full
        fmt::FormatAdvanceTruncating(str, "{}", "more"_s);
        CHECK_EQ(str, "12-ab345"_s);
    }

    SUBCASE("a cut never lands inside a UTF-8 character") {
        // "€" is 3 bytes: 0xE2 0x82 0xAC
        SUBCASE("write") {
            BoundedString<8> str;
            WriteAdvanceTruncating(str, "012345€"_s);
            CHECK_EQ(str, "012345"_s);
        }

        SUBCASE("write that fits exactly") {
            BoundedString<8> str;
            WriteAdvanceTruncating(str, "01234€"_s);
            CHECK_EQ(str, "01234€"_s);
            WriteAdvanceTruncating(str, "é"_s);
            CHECK_EQ(str, "01234€"_s);
        }

        SUBCASE("assign") {
            BoundedString<4> str;
            AssignTruncating(str, "aé€"_s);
            CHECK_EQ(str, "aé"_s);
        }

        SUBCASE("format") {
            BoundedString<8> str;
            fmt::FormatAdvanceTruncating(str, "{}{}", "0123456"_s, "é"_s);
            CHECK_EQ(str, "0123456"_s);
        }

        SUBCASE("format that fits exactly") {
            BoundedString<8> str;
            fmt::FormatAdvanceTruncating(str, "{}{}", "012345"_s, "é"_s);
            CHECK_EQ(str, "012345é"_s);
        }

        SUBCASE("zero capacity") {
            BoundedString<0> str;
            WriteAdvanceTruncating(str, "é"_s);
            fmt::FormatAdvanceTruncating(str, "{}", "é"_s);
            CHECK_EQ(str.size, 0uz);
        }
    }

    SUBCASE("try leaves the string as it was when there isn't space") {
        BoundedString<8> str;
        CHECK(TryWriteAdvance(str, "0123"_s));
        CHECK(!TryWriteAdvance(str, "45678"_s));
        CHECK_EQ(str, "0123"_s);
        CHECK(TryWriteAdvance(str, "4567"_s));
        CHECK_EQ(str, "01234567"_s);

        CHECK(!TryAssign(str, "012345678"_s));
        CHECK_EQ(str, "01234567"_s);
        CHECK(TryAssign(str, "ab"_s));
        CHECK_EQ(str, "ab"_s);

        CHECK(!fmt::TryFormatAdvance(str, "{}", 1234567));
        CHECK_EQ(str, "ab"_s);
        CHECK(fmt::TryFormatAdvance(str, "{}", 123456));
        CHECK_EQ(str, "ab123456"_s);
    }

    SUBCASE("writes that must fit") {
        BoundedString<8> str;
        Assign(str, "0123"_s);
        WriteAdvance(str, "45"_s);
        fmt::FormatAdvance(str, "{}", 67);
        CHECK_EQ(str, "01234567"_s);
    }

    SUBCASE("literals, comparison and conversion") {
        BoundedString<8> const str = "abc";
        CHECK_EQ(str.size, 3uz);
        CHECK(str == "abc"_s);
        CHECK(str != "abd"_s);

        BoundedString<8> other;
        Assign(other, "abc"_s);
        CHECK(str == other);
        WriteAdvance(other, "d"_s);
        CHECK(str != other);

        String const converted = str;
        CHECK_EQ(converted, "abc"_s);
    }

    SUBCASE("iteration and generic algorithms") {
        BoundedString<8> str = "a.b.c";
        CHECK_EQ(str.Capacity(), 8uz);
        CHECK_EQ(Count(str, '.'), 2uz);
        CHECK_EQ(Last(str), 'c');
        CHECK_EQ(str[0], 'a');

        for (auto& c : str)
            if (c == '.') c = '-';
        CHECK_EQ(str, "a-b-c"_s);
    }

    SUBCASE("write and format into a span at a position") {
        Array<char, 8> storage;
        u32 pos = 0;
        WriteAdvanceTruncating(pos, storage, "abc"_s);
        fmt::FormatAdvanceTruncating(pos, storage, "{}", 1234567);
        CHECK_EQ(pos, 8u);
        CHECK_EQ(String {storage}, "abc12345"_s);
    }

    return k_success;
}

TEST_REGISTRATION(RegisterBoundedStringTests) { REGISTER_TEST(TestBoundedString); }
