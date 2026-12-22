// Copyright 2025 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "base/diagnostics/leak_detecting_allocator.hpp"
#include "base/testing/test_framework.hpp"

TEST_CASE(TestWriter) {
    SUBCASE("fixed") {
        Array<char, 8> storage;
        FixedWriter fw {storage};
        CHECK_EQ(fw.WrittenString(), ""_s);

        fw.Append("0123"_s);
        MUST(fw.writer.Flush());
        CHECK_EQ(fw.WrittenString(), "0123"_s);
        CHECK(!fw.truncated);

        // keeps as much as fits
        fw.Append("456789"_s);
        CHECK_EQ(fw.WrittenString(), "01234567"_s);
        CHECK(fw.truncated);
        fw.AppendChar('a');
        fw.AppendCharRepeated('b', 100);
        CHECK_EQ(fw.WrittenString(), "01234567"_s);

        fw.Clear();
        CHECK_EQ(fw.WrittenString(), ""_s);
        CHECK(!fw.truncated);

        // filling it exactly isn't a truncation
        fw.Append("abcdefgh"_s);
        CHECK_EQ(fw.WrittenString(), "abcdefgh"_s);
        CHECK(!fw.truncated);
        fw.AppendChar('i');
        CHECK(fw.truncated);
    }

    SUBCASE("fixed with no storage") {
        FixedWriter fw {Span<u8> {}};
        fw.Append("abc"_s);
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
        MUST(write_through_interface(aw.writer));
        CHECK_EQ(aw.WrittenString(), "hello "_s);

        // grows past the initial allocation without losing bytes
        ArrayList<char> expected {};
        DEFER { ClearAndFree(expected, a); };
        AppendSpan(expected, a, "hello "_s);
        for (auto _ : Range(50)) {
            for (auto ch : Range<char>('a', 'z' + 1)) {
                aw.AppendChar(ch);
                Append(expected, a, ch);
            }
        }
        aw.AppendCharRepeated('-', 100);
        InsertRepeated(expected, a, expected.size, 100, '-');
        CHECK_EQ(aw.WrittenString(), expected.Items());

        aw.writer.DiscardBuffered();
        CHECK_EQ(aw.WrittenString(), ""_s);
        aw.Append("again"_s);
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
            aw.AppendChar('x');
        CHECK(aw.writer.buffer.data == reserved_data);
        CHECK_EQ(aw.Written().size, 100uz);
    }

    SUBCASE("allocating to owned") {
        LeakDetectingAllocator a;

        {
            AllocatingWriter aw {a};
            aw.Append("owned"_s);
            auto const owned = aw.ToOwnedString();
            CHECK_EQ(owned, "owned"_s);
            CHECK_EQ(aw.WrittenString(), ""_s);

            // the writer is reusable after giving away its allocation
            aw.Append("more"_s);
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

    SUBCASE("allocating continues an existing allocation") {
        LeakDetectingAllocator a;
        auto const allocation = a.AllocBytesOversized(8, 1);
        CopyMemory(allocation.data, "abc", 3);

        AllocatingWriter aw {a, allocation, 3};
        CHECK_EQ(aw.WrittenString(), "abc"_s);
        aw.Append("def"_s);
        CHECK(aw.writer.buffer.data == allocation.data);
        aw.AppendCharRepeated('-', 100);

        auto const owned = aw.ToOwnedAllocation();
        CHECK_EQ(aw.WrittenString(), ""_s);
        CHECK_EQ(owned.used, 106uz);
        CHECK(owned.allocation.size >= owned.used);
        CHECK(StartsWithSpan(String {(char const*)owned.allocation.data, owned.used}, "abcdef-"_s));
        a.Free(owned.allocation);
    }

    SUBCASE("format appends to a growing array") {
        LeakDetectingAllocator a;
        ArrayList<char> buf {};
        DEFER { ClearAndFree(buf, a); };
        FormatAppend(buf, a, "{}", 1);
        CHECK_EQ(buf.Items(), "1"_s);

        Reserve(buf, a, 64);
        auto const reserved_data = buf.data;
        FormatAppend(buf, a, " {} {}", "two"_s, 3);
        CHECK_EQ(buf.Items(), "1 two 3"_s);
        CHECK(buf.data == reserved_data);

        ArrayList<char> expected {};
        DEFER { ClearAndFree(expected, a); };
        Assign(expected, a, buf.Items());
        for (auto _ : Range(40)) {
            FormatAppend(buf, a, "{}", "0123456789"_s);
            AppendSpan(expected, a, "0123456789"_s);
        }
        CHECK_EQ(buf.Items(), expected.Items());

        FormatAssign(buf, a, "{}", "reset"_s);
        CHECK_EQ(buf.Items(), "reset"_s);
    }
    return k_success;
}

TEST_REGISTRATION(RegisterWriterTests) { REGISTER_TEST(TestWriter); }
