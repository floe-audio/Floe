// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "base/diagnostics/leak_detecting_allocator.hpp"
#include "base/testing/test_framework.hpp"

struct OwnedSpanTestAllocatorSource {
    static Allocator& Instance() { return *g_allocator; }
    static inline Allocator* g_allocator = nullptr;
};

TEST_CASE(TestOwnedSpan) {
    using TestString = OwnedSpan<char, OwnedSpanTestAllocatorSource>;
    LeakDetectingAllocator a;
    OwnedSpanTestAllocatorSource::g_allocator = &a;
    DEFER { OwnedSpanTestAllocatorSource::g_allocator = nullptr; };

    SUBCASE("empty") {
        TestString empty {};
        CHECK_EQ(empty.size, 0u);
        auto const cloned_empty = TestString::Clone(""_s);
        CHECK_EQ(cloned_empty.size, 0u);
    }

    SUBCASE("clone owns a copy") {
        Array<char, 3> source {'a', 'b', 'c'};
        auto const text = TestString::Clone(source);
        source[0] = 'z';
        CHECK_EQ(text.Items(), "abc"_s);
        CHECK_EQ((String)text, "abc"_s);
    }

    SUBCASE("move leaves the source empty") {
        auto text = TestString::Clone("hello"_s);
        TestString moved {Move(text)};
        CHECK_EQ(text.size, 0u);
        CHECK_EQ(moved.Items(), "hello"_s);

        auto other = TestString::Clone("other"_s);
        other = Move(moved);
        CHECK_EQ(moved.size, 0u);
        CHECK_EQ(other.Items(), "hello"_s);
    }

    SUBCASE("replace with a clone of part of itself") {
        auto text = TestString::Clone("hello world"_s);
        text = TestString::Clone(text.Items().SubSpan(6));
        CHECK_EQ(text.Items(), "world"_s);
    }

    SUBCASE("take ownership of an allocation") {
        auto const text = TestString::FromOwnedAllocation(a.Clone("owned"_s));
        CHECK_EQ(text.Items(), "owned"_s);
    }

    SUBCASE("free") {
        auto text = TestString::Clone("hello"_s);
        text.Free();
        CHECK_EQ(text.size, 0u);
    }

    return k_success;
}

TEST_REGISTRATION(RegisterOwnedSpanTests) { REGISTER_TEST(TestOwnedSpan); }
