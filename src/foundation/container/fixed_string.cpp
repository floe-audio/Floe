// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tests/framework.hpp"

TEST_CASE(TestFixedString) {
    SUBCASE("write") {
        FixedString<8> str;
        CHECK_EQ(str, ""_s);

        WriteFittingAndIncrement(str, "0123"_s);
        WriteFittingAndIncrement(str, ""_s);
        CHECK_EQ(str, "0123"_s);

        // filling it exactly
        WriteFittingAndIncrement(str, "4567"_s);
        CHECK_EQ(str, "01234567"_s);

        // full
        WriteFittingAndIncrement(str, "89"_s);
        CHECK_EQ(str, "01234567"_s);
    }

    SUBCASE("write keeps as much as fits") {
        FixedString<8> str;
        WriteFittingAndIncrement(str, "01234"_s);
        WriteFittingAndIncrement(str, "56789"_s);
        CHECK_EQ(str, "01234567"_s);
    }

    SUBCASE("format") {
        FixedString<8> str;
        fmt::FormatFittingAndIncrement(str, "{}-{}", 12, "ab"_s);
        CHECK_EQ(str, "12-ab"_s);

        // keeps as much as fits
        fmt::FormatFittingAndIncrement(str, "{}", 3456789);
        CHECK_EQ(str, "12-ab345"_s);

        // full
        fmt::FormatFittingAndIncrement(str, "{}", "more"_s);
        CHECK_EQ(str, "12-ab345"_s);
    }

    SUBCASE("a cut never lands inside a UTF-8 character") {
        // "€" is 3 bytes: 0xE2 0x82 0xAC
        SUBCASE("write") {
            FixedString<8> str;
            WriteFittingAndIncrement(str, "012345€"_s);
            CHECK_EQ(str, "012345"_s);
        }

        SUBCASE("write that fits exactly") {
            FixedString<8> str;
            WriteFittingAndIncrement(str, "01234€"_s);
            CHECK_EQ(str, "01234€"_s);
            WriteFittingAndIncrement(str, "é"_s);
            CHECK_EQ(str, "01234€"_s);
        }

        SUBCASE("assign") {
            FixedString<4> str;
            AssignFitting(str, "aé€"_s);
            CHECK_EQ(str, "aé"_s);
        }

        SUBCASE("format") {
            FixedString<8> str;
            fmt::FormatFittingAndIncrement(str, "{}{}", "0123456"_s, "é"_s);
            CHECK_EQ(str, "0123456"_s);
        }

        SUBCASE("format that fits exactly") {
            FixedString<8> str;
            fmt::FormatFittingAndIncrement(str, "{}{}", "012345"_s, "é"_s);
            CHECK_EQ(str, "012345é"_s);
        }

        SUBCASE("zero capacity") {
            FixedString<0> str;
            WriteFittingAndIncrement(str, "é"_s);
            fmt::FormatFittingAndIncrement(str, "{}", "é"_s);
            CHECK_EQ(str.size, 0uz);
        }
    }

    SUBCASE("try leaves the string as it was when there isn't space") {
        FixedString<8> str;
        CHECK(TryWriteAndIncrement(str, "0123"_s));
        CHECK(!TryWriteAndIncrement(str, "45678"_s));
        CHECK_EQ(str, "0123"_s);
        CHECK(TryWriteAndIncrement(str, "4567"_s));
        CHECK_EQ(str, "01234567"_s);

        CHECK(!TryAssign(str, "012345678"_s));
        CHECK_EQ(str, "01234567"_s);
        CHECK(TryAssign(str, "ab"_s));
        CHECK_EQ(str, "ab"_s);

        CHECK(!fmt::TryFormatAndIncrement(str, "{}", 1234567));
        CHECK_EQ(str, "ab"_s);
        CHECK(fmt::TryFormatAndIncrement(str, "{}", 123456));
        CHECK_EQ(str, "ab123456"_s);
    }

    SUBCASE("writes that must fit") {
        FixedString<8> str;
        Assign(str, "0123"_s);
        WriteAndIncrement(str, "45"_s);
        fmt::FormatAndIncrement(str, "{}", 67);
        CHECK_EQ(str, "01234567"_s);
    }

    SUBCASE("literals, comparison and conversion") {
        FixedString<8> const str = "abc";
        CHECK_EQ(str.size, 3uz);
        CHECK(str == "abc"_s);
        CHECK(str != "abd"_s);

        FixedString<8> other;
        Assign(other, "abc"_s);
        CHECK(str == other);
        WriteAndIncrement(other, "d"_s);
        CHECK(str != other);

        String const converted = str;
        CHECK_EQ(converted, "abc"_s);
    }

    SUBCASE("iteration and generic algorithms") {
        FixedString<8> str = "a.b.c";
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
        WriteFittingAndIncrement(pos, storage, "abc"_s);
        fmt::FormatFittingAndIncrement(pos, storage, "{}", 1234567);
        CHECK_EQ(pos, 8u);
        CHECK_EQ(String {storage}, "abc12345"_s);
    }

    return k_success;
}

TEST_REGISTRATION(RegisterFixedStringTests) { REGISTER_TEST(TestFixedString); }
