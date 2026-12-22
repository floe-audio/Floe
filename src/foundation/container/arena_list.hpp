// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "foundation/memory/allocators.hpp"
#include "foundation/utils/linked_list.hpp"

// A linked list of items that can be removed in any order. Items never move, and the memory of removed items
// is reused by later ones. New items go at the front.
//
// If your type is not trivially destructible you MUST clear the arena list before it's destroyed.
template <typename Type>
struct ArenaList {
    ~ArenaList() requires(TriviallyDestructible<Type>)
    = default;

    ~ArenaList() {
        if constexpr (!TriviallyDestructible<Type>) ASSERT(first == nullptr);
    }

    struct Node {
        Type data;
        Node* next {};
    };

    using Iterator = SinglyLinkedListIterator<Node, Type>;

    // call placement-new on the result
    Type* PrependUninitialised(ArenaAllocator& arena) {
        auto node = free_list ? SinglyLinkedListPop(free_list) : arena.NewUninitialised<Node>();
        SinglyLinkedListPrepend(first, node);
        return &node->data;
    }

    template <typename... Args>
    Type* Prepend(ArenaAllocator& arena, Args&&... args) {
        auto ptr = PrependUninitialised(arena);
        PLACEMENT_NEW(ptr) Type {Forward<Args>(args)...};
        return ptr;
    }

    template <typename FunctionType>
    void RemoveIf(FunctionType&& should_remove_value) {
        SinglyLinkedListRemoveIf(
            first,
            [&should_remove_value](Node& node) { return should_remove_value(node.data); },
            [this](Node* node) { DestroyAndRecycle(node); });
    }

    void Remove(Type const* value) {
        SinglyLinkedListRemoveIf(
            first,
            [value](Node const& node) { return &node.data == value; },
            [this](Node* node) { DestroyAndRecycle(node); });
    }

    void RemoveFirst() { DestroyAndRecycle(SinglyLinkedListPop(first)); }

    void Clear() {
        while (first)
            RemoveFirst();
    }

    bool Empty() const { return first == nullptr; }

    Type& First() const {
        ASSERT(first);
        return first->data;
    }

    Iterator begin() const { return Iterator {first}; }
    Iterator end() const { return Iterator {nullptr}; }

    Node* first {};
    Node* free_list {};

  private:
    void DestroyAndRecycle(Node* unlinked_node) {
        unlinked_node->data.~Type();
        SinglyLinkedListPrepend(free_list, unlinked_node);
    }
};
