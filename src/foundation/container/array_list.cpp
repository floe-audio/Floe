// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tests/framework.hpp"
#include "utils/leak_detecting_allocator.hpp"

struct ArrayListTestItem {
    ArrayListTestItem() { ++g_num_alive; }
    ArrayListTestItem(int value) : value(value) { ++g_num_alive; }
    ArrayListTestItem(ArrayListTestItem const& other) : value(other.value) { ++g_num_alive; }
    ArrayListTestItem(ArrayListTestItem&& other) : value(other.value) { ++g_num_alive; }
    ArrayListTestItem& operator=(ArrayListTestItem const& other) = default;
    ~ArrayListTestItem() { --g_num_alive; }
    bool operator==(ArrayListTestItem const& other) const { return value == other.value; }

    static inline int g_num_alive = 0;
    int value {};
};

struct TestAllocatorSource {
    static Allocator& Instance() { return *g_allocator; }
    static inline Allocator* g_allocator = nullptr;
};

TEST_CASE(TestArrayList) {
    LeakDetectingAllocator a;

    SUBCASE("grow and shrink") {
        ArrayList<char> list {};
        AppendSpan(list, a, "bc"_s);
        Append(list, a, 'd');
        Prepend(list, a, 'a');
        CHECK_EQ(list.Items(), "abcd"_s);
        InsertSpan(list, a, 2, "xx"_s);
        CHECK_EQ(list.Items(), "abxxcd"_s);
        CHECK_EQ(ReplaceSpan(list, a, "xx"_s, "yyy"_s), 1u);
        CHECK_EQ(list.Items(), "abyyycd"_s);
        CHECK_EQ(FromNullTerminated(NullTerminated(list, a)), "abyyycd"_s);
        CHECK_EQ(list.size, 7u);

        Remove(list, 2, 3);
        Pop(list);
        CHECK_EQ(list.Items(), "abc"_s);

        Assign(list, a, "hello"_s);
        CHECK_EQ(list.Items(), "hello"_s);
        Assign(list, a, list.Items());
        CHECK_EQ(list.Items(), "hello"_s);
        Resize(list, a, 2);
        CHECK_EQ(list.Items(), "he"_s);
        InsertRepeated(list, a, 1, 3, '-');
        CHECK_EQ(list.Items(), "h---e"_s);
        AssignRepeated(list, a, 3, 'z');
        CHECK_EQ(list.Items(), "zzz"_s);

        CHECK(AppendIfNotAlreadyThere(list, a, 'q'));
        CHECK(!AppendIfNotAlreadyThere(list, a, 'q'));
        CHECK_EQ(RemoveValue(list, 'z'), 3u);
        CHECK_EQ(list.Items(), "q"_s);

        ArrayList<char> moved {Move(list)};
        CHECK_EQ(moved.Items(), "q"_s);
        CHECK_EQ(list.size, 0u);
        CHECK_EQ(list.Capacity(), 0u);

        ClearAndFree(moved, a);
        CHECK_EQ(moved.size, 0u);
        CHECK_EQ(moved.Capacity(), 0u);
    }

    SUBCASE("replace") {
        ArrayList<char> list {};
        DEFER { ClearAndFree(list, a); };

        Assign(list, a, "aXbXc"_s);
        CHECK_EQ(ReplaceSpan(list, a, "X"_s, "XX"_s), 2u);
        CHECK_EQ(list.Items(), "aXXbXXc"_s);
        CHECK_EQ(ReplaceSpan(list, a, "XX"_s, ""_s), 2u);
        CHECK_EQ(list.Items(), "abc"_s);
        CHECK_EQ(ReplaceSpan(list, a, "abc"_s, "long replacement"_s), 1u);
        CHECK_EQ(list.Items(), "long replacement"_s);
        CHECK_EQ(ReplaceSpan(list, a, "not there"_s, "x"_s), 0u);
        CHECK_EQ(ReplaceSpan(list, a, ""_s, "x"_s), 0u);
    }

    SUBCASE("capacity-limited functions never allocate") {
        ArrayList<int> list {};
        DEFER { ClearAndFree(list, a); };

        CHECK(!TryAppend(list, 1));
        AppendOrDrop(list, 1);
        CHECK_EQ(list.size, 0u);

        Reserve(list, a, 4);
        auto const capacity = list.Capacity();
        auto const data = list.data;
        for (auto const value : Range((int)capacity))
            AppendAssumeCapacity(list, value);
        CHECK(!TryAppend(list, 99));
        AppendOrDrop(list, 99);
        CHECK_EQ(list.size, capacity);
        CHECK_EQ(list.data, data);
    }

    SUBCASE("owned span") {
        ArrayList<int> list {};
        for (auto const value : Range(10))
            Append(list, a, value);
        auto const owned = ToOwnedSpan(list, a);
        DEFER { a.Free(owned.ToByteSpan()); };
        CHECK_EQ(owned.size, 10u);
        CHECK_EQ(owned[9], 9);
        CHECK_EQ(list.size, 0u);
        CHECK_EQ(list.Capacity(), 0u);
    }

    SUBCASE("trim whitespace") {
        ArrayList<char> list {};
        DEFER { ClearAndFree(list, a); };
        Assign(list, a, "  hi there \n"_s);
        TrimWhitespace(list);
        CHECK_EQ(list.Items(), "hi there"_s);
    }

    return k_success;
}

TEST_CASE(TestOwningArrayList) {
    using List = OwningArrayList<ArrayListTestItem, TestAllocatorSource>;
    ArrayListTestItem::g_num_alive = 0;
    LeakDetectingAllocator a;
    TestAllocatorSource::g_allocator = &a;
    DEFER { TestAllocatorSource::g_allocator = nullptr; };

    SUBCASE("items are destroyed") {
        {
            List list {};
            for (auto const value : Range(20))
                Append(list, value);
            Emplace(list, 20);
            CHECK_EQ(list.size, 21u);
            CHECK_EQ(ArrayListTestItem::g_num_alive, 21);

            Insert(list, 0, -1);
            CHECK_EQ(list[0].value, -1);
            CHECK_EQ(list[21].value, 20);

            InsertRepeated(list, 5, 10, ArrayListTestItem {7});
            CHECK_EQ(list.size, 32u);
            CHECK_EQ(list[5].value, 7);
            CHECK_EQ(list[15].value, 4);

            Remove(list, 5, 10);
            RemoveSwapLast(list, 0);
            CHECK_EQ(list[0].value, 20);
            Pop(list, 3);
            CHECK_EQ(ArrayListTestItem::g_num_alive, (int)list.size);

            CHECK_EQ(RemoveValueIf(list, [](ArrayListTestItem const& item) { return item.value % 2 == 0; }),
                     10u);
            CHECK_EQ(ArrayListTestItem::g_num_alive, (int)list.size);

            Resize(list, 50);
            CHECK_EQ(ArrayListTestItem::g_num_alive, 50);
            Resize(list, 2);
            CHECK_EQ(ArrayListTestItem::g_num_alive, 2);
        }
        CHECK_EQ(ArrayListTestItem::g_num_alive, 0);
    }

    SUBCASE("move") {
        {
            List list {};
            Append(list, 1);
            Append(list, 2);

            List moved {Move(list)};
            CHECK_EQ(moved.size, 2u);
            CHECK_EQ(list.size, 0u);

            List other {};
            Append(other, 3);
            other = Move(moved);
            CHECK_EQ(other.size, 2u);
            CHECK_EQ(moved.size, 0u);
            CHECK_EQ(ArrayListTestItem::g_num_alive, 2);

            ClearAndFree(other);
            CHECK_EQ(other.Capacity(), 0u);
        }
        CHECK_EQ(ArrayListTestItem::g_num_alive, 0);
    }

    SUBCASE("assign") {
        {
            ArrayListTestItem const source[] = {1, 2, 3};
            List list {};
            Resize(list, 10);
            Assign(list, source);
            CHECK_EQ(list.size, 3u);
            CHECK_EQ(list[2].value, 3);
            AssignRepeated(list, 100, 5);
            CHECK_EQ(list.size, 100u);
            CHECK_EQ(list[99].value, 5);

            ArrayListTestItem moved_from[] = {7, 8};
            MoveAssign(list, moved_from);
            CHECK_EQ(list.size, 2u);
            CHECK_EQ(list[1].value, 8);
        }
        CHECK_EQ(ArrayListTestItem::g_num_alive, 0);
    }

    SUBCASE("malloc and page allocators") {
        MallocArrayList<char> malloc_list {};
        AppendSpan(malloc_list, "hello"_s);
        CHECK_EQ(malloc_list.Items(), "hello"_s);
        CHECK_EQ(FromNullTerminated(NullTerminated(malloc_list)), "hello"_s);

        PageArrayList<u64> page_list {};
        for (auto const value : Range(10000uz))
            Append(page_list, value);
        CHECK_EQ(page_list[9999], 9999u);
    }

    return k_success;
}

TEST_CASE(TestBoundedArray) {
    SUBCASE("basics") {
        BoundedArray<int, 4> list {};
        CHECK_EQ(list.Capacity(), 4u);
        Append(list, 1);
        AppendSpan(list, Array {2, 3});
        Prepend(list, 0);
        CHECK_EQ(list.size, 4u);
        for (auto const index : Range(4))
            CHECK_EQ(list[(usize)index], index);

        CHECK(!TryAppend(list, 4));
        CHECK(!TryInsert(list, 0, 4));
        CHECK(!TryAppendSpan(list, Array {4}));
        AppendOrDrop(list, 4);
        CHECK_EQ(list.size, 4u);

        Remove(list, 1, 2);
        CHECK_EQ(list.size, 2u);
        CHECK_EQ(list[1], 3);
        CHECK(TryAppend(list, 4));
        CHECK(!TryAppendSpan(list, Array {5, 6}));
        CHECK_EQ(list.size, 3u);
        AppendSpanTruncating(list, Array {5, 6});
        CHECK_EQ(list.size, 4u);
        CHECK_EQ(list[3], 5);

        CHECK(!TryAssign(list, Array {1, 2, 3, 4, 5}));
        CHECK_EQ(list[0], 0);
        AssignTruncating(list, Array {1, 2, 3, 4, 5});
        CHECK_EQ(list.size, 4u);
        CHECK_EQ(list[3], 4);

        CHECK(!TryResize(list, 5));
        Resize(list, 1);
        CHECK_EQ(list.size, 1u);
        Clear(list);
        CHECK_EQ(list.size, 0u);
    }

    SUBCASE("copyable") {
        BoundedArray<String, 3> list {Array {"a"_s, "b"_s}};
        auto copy = list;
        Append(copy, "c"_s);
        CHECK_EQ(list.size, 2u);
        CHECK_EQ(copy.size, 3u);
        CHECK_EQ(copy[2], "c"_s);
        CHECK(Find(copy, "b"_s).HasValue());
        CHECK(AppendIfNotAlreadyThere(list, "z"_s));
        CHECK(!AppendIfNotAlreadyThere(list, "z"_s));
        CHECK_EQ(RemoveValueSwapLast(list, "a"_s), 1u);
        CHECK_EQ(list[0], "z"_s);

        static_assert(TriviallyCopyable<BoundedArray<String, 3>>);
    }

    SUBCASE("constexpr") {
        constexpr auto k_list = []() {
            BoundedArray<int, 8> l {};
            Append(l, 1);
            AppendSpan(l, Array {2, 3});
            Insert(l, 0, 0);
            Remove(l, 1);
            return l;
        }();
        static_assert(k_list.size == 3);
        static_assert(k_list[0] == 0 && k_list[1] == 2 && k_list[2] == 3);
    }

    return k_success;
}

TEST_REGISTRATION(RegisterArrayListTests) {
    REGISTER_TEST(TestArrayList);
    REGISTER_TEST(TestOwningArrayList);
    REGISTER_TEST(TestBoundedArray);
}
