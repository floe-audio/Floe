// Copyright 2025 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tests/framework.hpp"
#include "utils/leak_detecting_allocator.hpp"

TEST_CASE(TestWriter) {
    SUBCASE("alloced") {
        LeakDetectingAllocator a;
        DynamicArray<char> buf {a};
        auto writer = dyn::WriterFor(buf);
        TRY(writer.WriteBytes(Array {(u8)'a'}));
        CHECK_EQ(buf.Items(), "a"_s);
    }

    SUBCASE("inline") {
        DynamicArrayBounded<char, 128> buf {};
        auto writer = dyn::WriterFor(buf);
        TRY(writer.WriteBytes(Array {(u8)'a'}));
        CHECK_EQ(buf.Items(), "a"_s);
    }

    SUBCASE("bounded array truncates") {
        DynamicArrayBounded<char, 8> buf {};
        auto writer = dyn::WriterFor(buf);
        TRY(writer.WriteChars("0123"_s));
        TRY(writer.WriteChars("456789"_s));
        CHECK_EQ(buf.Items(), "01234567"_s);

        dyn::Clear(buf);
        Array<u8, 4> staging;
        auto buffered_writer = dyn::WriterFor(buf, staging);
        TRY(buffered_writer.WriteChars("0123456789"_s));
        TRY(buffered_writer.WriteChars("ab"_s));
        TRY(buffered_writer.Flush());
        CHECK_EQ(buf.Items(), "01234567"_s);
    }

    SUBCASE("buffered") {
        LeakDetectingAllocator a;
        DynamicArray<char> buf {a};

        Array<u8, 16> staging;
        auto writer = dyn::WriterFor(buf, staging);

        TRY(writer.WriteChars("hello"_s));
        CHECK_EQ(buf.Items(), ""_s);
        TRY(writer.Flush());
        CHECK_EQ(buf.Items(), "hello"_s);

        TRY(writer.WriteChars(" world"_s));
        CHECK_EQ(buf.Items(), "hello"_s);
        TRY(writer.Flush());
        CHECK_EQ(buf.Items(), "hello world"_s);

        // larger than the buffer
        TRY(writer.WriteChars("01234567890123456789"_s));
        TRY(writer.Flush());
        CHECK_EQ(buf.Items(), "hello world01234567890123456789"_s);

        dyn::Clear(buf);

        // exactly fills the buffer, then overflows by one
        TRY(writer.WriteChars("0123456789abcdef"_s));
        CHECK_EQ(buf.Items(), ""_s);
        TRY(writer.WriteChar('!'));
        CHECK_EQ(buf.Items(), "0123456789abcdef"_s);
        TRY(writer.Flush());
        CHECK_EQ(buf.Items(), "0123456789abcdef!"_s);

        dyn::Clear(buf);

        // ensure that when it reaches the end of the buffer it correctly flushes and continues without
        // missing any characters
        for (auto ch : Range<char>('a', 'z' + 1))
            TRY(writer.WriteChar(ch));
        TRY(writer.Flush());

        CHECK_EQ(buf.Items(), "abcdefghijklmnopqrstuvwxyz"_s);
    }
    return k_success;
}

TEST_REGISTRATION(RegisterWriterTests) { REGISTER_TEST(TestWriter); }
