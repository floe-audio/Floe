// Copyright 2018-2024 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "base/foundation/memory/allocators.hpp"
#include "base/foundation/utils/linked_list.hpp"

// A linked list that can only be added to at the end, for collecting items without worrying about memory.
// Items never move. Clear() forgets the items rather than freeing them: reset the arena to reclaim memory.
template <TriviallyDestructible Type>
struct ArenaAppendList {
    struct Node {
        Type data;
        Node* next {};
    };

    using Iterator = SinglyLinkedListIterator<Node, Type>;

    Type* Append(Arena& arena, Type const& value) {
        auto node = arena.NewUninitialised<Node>();
        PLACEMENT_NEW(node) Node {.data = value};
        if (last)
            last->next = node;
        else
            first = node;
        last = node;
        ++size;
        return &node->data;
    }

    void Clear() {
        first = nullptr;
        last = nullptr;
        size = 0;
    }

    Type& First() const {
        ASSERT(first);
        return first->data;
    }

    Iterator begin() const { return Iterator {first}; }
    Iterator end() const { return Iterator {nullptr}; }

    Node* first {};
    Node* last {};
    u32 size {};
};
