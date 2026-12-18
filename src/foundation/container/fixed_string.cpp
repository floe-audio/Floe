// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tests/framework.hpp"

TEST_CASE(TestFixedString) {
    SUBCASE("write") {
        FixedString<8> str;
        CHECK_EQ(str.Items(), ""_s);

        WriteFittingAndIncrement(str, "0123"_s);
        WriteFittingAndIncrement(str, ""_s);
        CHECK_EQ(str.Items(), "0123"_s);

        // filling it exactly
        WriteFittingAndIncrement(str, "4567"_s);
        CHECK_EQ(str.Items(), "01234567"_s);

        // full
        WriteFittingAndIncrement(str, "89"_s);
        CHECK_EQ(str.Items(), "01234567"_s);
    }

    SUBCASE("write keeps as much as fits") {
        FixedString<8> str;
        WriteFittingAndIncrement(str, "01234"_s);
        WriteFittingAndIncrement(str, "56789"_s);
        CHECK_EQ(str.Items(), "01234567"_s);
    }

    SUBCASE("format") {
        FixedString<8> str;
        fmt::FormatAndIncrement(str, "{}-{}", 12, "ab"_s);
        CHECK_EQ(str.Items(), "12-ab"_s);

        // keeps as much as fits
        fmt::FormatAndIncrement(str, "{}", 3456789);
        CHECK_EQ(str.Items(), "12-ab345"_s);

        // full
        fmt::FormatAndIncrement(str, "{}", "more"_s);
        CHECK_EQ(str.Items(), "12-ab345"_s);
    }

    SUBCASE("write and format into a span at a position") {
        Array<char, 8> storage;
        u32 pos = 0;
        WriteFittingAndIncrement(pos, storage, "abc"_s);
        fmt::FormatAndIncrement(pos, storage, "{}", 1234567);
        CHECK_EQ(pos, 8u);
        CHECK_EQ(String {storage}, "abc12345"_s);
    }

    return k_success;
}

TEST_REGISTRATION(RegisterFixedStringTests) { REGISTER_TEST(TestFixedString); }
