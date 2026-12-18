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
        auto buffered_writer = dyn::BufferedWriterFor(buf);
        TRY(buffered_writer.WriteChars("0123"_s));
        CHECK_EQ(buf.Items(), ""_s);
        TRY(buffered_writer.WriteChars("456789"_s));
        TRY(buffered_writer.WriteChar('a'));
        TRY(buffered_writer.Flush());
        CHECK_EQ(buf.Items(), "01234567"_s);
    }

    SUBCASE("buffered into capacity") {
        LeakDetectingAllocator a;
        DynamicArray<char> buf {a};

        // no capacity yet, so the first write grows the array
        {
            auto writer = dyn::BufferedWriterFor(buf);
            TRY(writer.WriteChars("hello"_s));
            TRY(writer.Flush());
            CHECK_EQ(buf.Items(), "hello"_s);
        }

        buf.Reserve(32);
        auto writer = dyn::BufferedWriterFor(buf);

        TRY(writer.WriteChars(" world"_s));
        CHECK_EQ(buf.Items(), "hello"_s);
        TRY(writer.Flush());
        CHECK_EQ(buf.Items(), "hello world"_s);

        // writes continue after a flush
        TRY(writer.WriteChar('!'));
        TRY(writer.Flush());
        CHECK_EQ(buf.Items(), "hello world!"_s);

        // overflows the capacity, keeping the bytes written so far
        TRY(writer.WriteChars("0123456789"_s));
        TRY(writer.WriteChars("01234567890123456789"_s));
        TRY(writer.Flush());
        CHECK_EQ(buf.Items(), "hello world!012345678901234567890123456789"_s);

        // discarding drops the unflushed bytes only
        TRY(writer.WriteChars("abc"_s));
        writer.DiscardBuffered();
        CHECK_EQ(buf.Items(), "hello world!012345678901234567890123456789"_s);

        dyn::Clear(buf);

        // ensure that when it reaches the end of the capacity it continues without missing any characters
        auto char_writer = dyn::BufferedWriterFor(buf);
        for (auto ch : Range<char>('a', 'z' + 1))
            TRY(char_writer.WriteChar(ch));
        TRY(char_writer.Flush());
        CHECK_EQ(buf.Items(), "abcdefghijklmnopqrstuvwxyz"_s);
    }

    SUBCASE("fixed") {
        Array<char, 8> storage;
        FixedWriter fw {storage};
        CHECK_EQ(fw.WrittenString(), ""_s);

        TRY(fw.writer.WriteChars("0123"_s));
        TRY(fw.writer.Flush());
        CHECK_EQ(fw.WrittenString(), "0123"_s);
        CHECK(!fw.truncated);

        // keeps as much as fits
        TRY(fw.writer.WriteChars("456789"_s));
        CHECK_EQ(fw.WrittenString(), "01234567"_s);
        CHECK(fw.truncated);
        TRY(fw.writer.WriteChar('a'));
        TRY(fw.writer.WriteCharRepeated('b', 100));
        CHECK_EQ(fw.WrittenString(), "01234567"_s);

        fw.Clear();
        CHECK_EQ(fw.WrittenString(), ""_s);
        CHECK(!fw.truncated);

        // filling it exactly isn't a truncation
        TRY(fw.writer.WriteChars("abcdefgh"_s));
        CHECK_EQ(fw.WrittenString(), "abcdefgh"_s);
        CHECK(!fw.truncated);
        TRY(fw.writer.WriteChar('i'));
        CHECK(fw.truncated);
    }

    SUBCASE("fixed with no storage") {
        FixedWriter fw {Span<u8> {}};
        TRY(fw.writer.WriteChars("abc"_s));
        CHECK_EQ(fw.WrittenString(), ""_s);
        CHECK(fw.truncated);
    }

    SUBCASE("allocating") {
        LeakDetectingAllocator a;
        AllocatingWriter aw {a};
        CHECK_EQ(aw.WrittenString(), ""_s);

        auto const write_through_interface = [](Writer& writer) -> ErrorCodeOr<void> {
            TRY(writer.WriteChars("hello"_s));
            TRY(writer.WriteChar(' '));
            return writer.Flush();
        };
        TRY(write_through_interface(aw.writer));
        CHECK_EQ(aw.WrittenString(), "hello "_s);

        // grows past the initial allocation without losing bytes
        DynamicArray<char> expected {a};
        dyn::AppendSpan(expected, "hello "_s);
        for (auto _ : Range(50)) {
            for (auto ch : Range<char>('a', 'z' + 1)) {
                TRY(aw.writer.WriteChar(ch));
                dyn::Append(expected, ch);
            }
        }
        TRY(aw.writer.WriteCharRepeated('-', 100));
        dyn::InsertRepeated(expected, expected.size, 100, '-');
        CHECK_EQ(aw.WrittenString(), expected.Items());

        aw.writer.DiscardBuffered();
        CHECK_EQ(aw.WrittenString(), ""_s);
        TRY(aw.writer.WriteChars("again"_s));
        CHECK_EQ(aw.WrittenString(), "again"_s);

        aw.Clear();
        CHECK_EQ(aw.WrittenString(), ""_s);
    }

    SUBCASE("allocating reserve") {
        LeakDetectingAllocator a;
        AllocatingWriter aw {a};
        aw.Reserve(100);
        CHECK(aw.writer.buffer.size >= 100);
        auto const reserved_data = aw.writer.buffer.data;
        for (auto _ : Range(100))
            TRY(aw.writer.WriteChar('x'));
        CHECK(aw.writer.buffer.data == reserved_data);
        CHECK_EQ(aw.Written().size, 100uz);
    }

    SUBCASE("allocating to owned") {
        LeakDetectingAllocator a;

        {
            AllocatingWriter aw {a};
            TRY(aw.writer.WriteChars("owned"_s));
            auto const owned = aw.ToOwnedString();
            CHECK_EQ(owned, "owned"_s);
            CHECK_EQ(aw.WrittenString(), ""_s);

            // the writer is reusable after giving away its allocation
            TRY(aw.writer.WriteChars("more"_s));
            CHECK_EQ(aw.WrittenString(), "more"_s);

            a.Free(owned.ToByteSpan());
        }

        {
            AllocatingWriter aw {a};
            CHECK(aw.ToOwnedSpan().size == 0);
            aw.Reserve(10);
            CHECK(aw.ToOwnedSpan().size == 0);
        }
    }
    return k_success;
}

TEST_REGISTRATION(RegisterWriterTests) { REGISTER_TEST(TestWriter); }
