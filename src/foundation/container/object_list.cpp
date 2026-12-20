// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tests/framework.hpp"
#include "utils/leak_detecting_allocator.hpp"

struct ObjectListTestItem {
    ObjectListTestItem() { ++g_num_alive; }
    ObjectListTestItem(int value) : value(value) { ++g_num_alive; }
    ObjectListTestItem(ObjectListTestItem&& other) : value(other.value) {
        other.value = -1;
        ++g_num_alive;
    }
    ~ObjectListTestItem() { --g_num_alive; }

    static inline int g_num_alive = 0;
    int value {};
};

struct ObjectListTestAllocatorSource {
    static Allocator& Instance() { return *g_allocator; }
    static inline Allocator* g_allocator = nullptr;
};

TEST_CASE(TestObjectList) {
    using List = ObjectList<ObjectListTestItem, ObjectListTestAllocatorSource>;
    ObjectListTestItem::g_num_alive = 0;
    LeakDetectingAllocator a;
    ObjectListTestAllocatorSource::g_allocator = &a;
    DEFER { ObjectListTestAllocatorSource::g_allocator = nullptr; };

    SUBCASE("items are destroyed") {
        {
            List list {};
            for (auto const value : Range(20))
                Append(list, value);
            CHECK_EQ(list.size, 20u);
            CHECK_EQ(ObjectListTestItem::g_num_alive, 20);
            for (auto const value : Range(20))
                CHECK_EQ(list[(usize)value].value, value);

            Remove(list, 0);
            CHECK_EQ(list.size, 19u);
            CHECK_EQ(list[0].value, 1);
            CHECK_EQ(list[18].value, 19);
            Remove(list, 18);
            CHECK_EQ(Last(list).value, 18);
            Remove(list, 5);
            CHECK_EQ(list[5].value, 7);
            CHECK_EQ(ObjectListTestItem::g_num_alive, (int)list.size);

            Clear(list);
            CHECK_EQ(list.size, 0u);
            CHECK(list.Capacity() != 0);
            CHECK_EQ(ObjectListTestItem::g_num_alive, 0);

            Append(list, 1);
            Append(list, 2);
        }
        CHECK_EQ(ObjectListTestItem::g_num_alive, 0);
    }

    SUBCASE("resize") {
        {
            List list {};
            Append(list, 5);
            ResizeDefaultConstructed(list, 50);
            CHECK_EQ(list.size, 50u);
            CHECK_EQ(list[0].value, 5);
            CHECK_EQ(list[49].value, 0);
            CHECK_EQ(ObjectListTestItem::g_num_alive, 50);
            ResizeDefaultConstructed(list, 2);
            CHECK_EQ(list.size, 2u);
            CHECK_EQ(ObjectListTestItem::g_num_alive, 2);

            ClearAndFree(list);
            CHECK_EQ(list.Capacity(), 0u);
            CHECK_EQ(ObjectListTestItem::g_num_alive, 0);
        }
        CHECK_EQ(ObjectListTestItem::g_num_alive, 0);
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
            CHECK_EQ(other[1].value, 2);
            CHECK_EQ(moved.size, 0u);
            CHECK_EQ(ObjectListTestItem::g_num_alive, 2);
        }
        CHECK_EQ(ObjectListTestItem::g_num_alive, 0);
    }

    SUBCASE("items that own memory") {
        MallocObjectList<MallocArrayList<char>> list {};
        for (auto const _ : Range(10)) {
            MallocArrayList<char> text {};
            AppendSpan(text, "hello"_s);
            Append(list, Move(text));
        }
        Remove(list, 3);
        CHECK_EQ(list.size, 9u);
        CHECK_EQ(list[8].Items(), "hello"_s);
    }

    return k_success;
}

TEST_REGISTRATION(RegisterObjectListTests) { REGISTER_TEST(TestObjectList); }
