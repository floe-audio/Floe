// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "foundation/container/array_list.hpp"
#include "foundation/container/span.hpp"
#include "foundation/memory/allocators.hpp"
#include "foundation/universal_defs.hpp"
#include "foundation/utils/maths.hpp"

#include "contiguous.hpp"

// A resizeable array for items that own resources. Unlike the array_list.hpp types, it runs constructors
// and destructors: items are destroyed when they're removed and when the list goes out of scope, and they're
// move-constructed to their new place when the list grows or an earlier item is removed.
//
// It's deliberately small. For plain data, use the array_list.hpp types.
//
// AllocatorSource is any type with a static Instance() function that returns an Allocator&.
template <typename Type, typename AllocatorSource>
requires(!Const<Type>)
struct ObjectList {
    NON_COPYABLE(ObjectList);
    DEFINE_CONTIGUOUS_CONTAINER_METHODS(Type, data, size)

    using ValueType = Type;

    ObjectList() = default;

    ObjectList(ObjectList&& other)
        : data(other.data)
        , size(other.size)
        , capacity_bytes(other.capacity_bytes) {
        other.data = {};
        other.size = {};
        other.capacity_bytes = {};
    }

    ObjectList& operator=(ObjectList&& other) {
        if (this == &other) return *this;
        DestroyItemsAndFree();
        data = other.data;
        size = other.size;
        capacity_bytes = other.capacity_bytes;
        other.data = {};
        other.size = {};
        other.capacity_bytes = {};
        return *this;
    }

    ~ObjectList() { DestroyItemsAndFree(); }

    void DestroyItemsAndFree() {
        for (auto& item : *this)
            item.~Type();
        if (capacity_bytes) AllocatorSource::Instance().Free(AllocatedSpan());
        data = {};
        size = {};
        capacity_bytes = {};
    }

    usize Capacity() const { return capacity_bytes / sizeof(Type); }
    Span<u8> AllocatedSpan() const { return {(u8*)data, capacity_bytes}; }

    Type* data {};
    usize size {};
    usize capacity_bytes {};
};

template <typename Type, typename AllocatorSource>
PUBLIC void Reserve(ObjectList<Type, AllocatorSource>& list, usize new_capacity) {
    auto const current_capacity = list.Capacity();
    if (new_capacity <= current_capacity) return;
    new_capacity = Max<usize>(4, current_capacity + (current_capacity / 2), new_capacity);

    auto const mem = AllocatorSource::Instance().template Reallocate<Type>(new_capacity,
                                                                           list.AllocatedSpan(),
                                                                           list.size,
                                                                           true);
    ASSERT(mem.data != nullptr);

    list.data = CheckedPointerCast<Type*>(mem.data);
    list.capacity_bytes = mem.size;
}

// The item is moved into the list. It must not be an item of the list.
template <typename Type, typename AllocatorSource>
PUBLIC void Append(ObjectList<Type, AllocatorSource>& list, NonDeduced<Type>&& item) {
    Reserve(list, list.size + 1);
    PLACEMENT_NEW(list.data + list.size) Type(Move(item));
    ++list.size;
}

template <typename Type, typename AllocatorSource>
PUBLIC void Remove(ObjectList<Type, AllocatorSource>& list, usize index) {
    ASSERT(index < list.size);
    list.data[index].~Type();
    for (auto const item_index : Range(index + 1, list.size)) {
        PLACEMENT_NEW(list.data + (item_index - 1)) Type(Move(list.data[item_index]));
        list.data[item_index].~Type();
    }
    --list.size;
}

// Keeps the allocated memory.
template <typename Type, typename AllocatorSource>
PUBLIC void Clear(ObjectList<Type, AllocatorSource>& list) {
    for (auto& item : list)
        item.~Type();
    list.size = 0;
}

template <typename Type, typename AllocatorSource>
PUBLIC void ClearAndFree(ObjectList<Type, AllocatorSource>& list) {
    list.DestroyItemsAndFree();
}

// New items are default-constructed. Items past the new size are destroyed.
template <typename Type, typename AllocatorSource>
PUBLIC void ResizeDefaultConstructed(ObjectList<Type, AllocatorSource>& list, usize new_size) {
    if (new_size < list.size) {
        for (auto const item_index : Range(new_size, list.size))
            list.data[item_index].~Type();
    } else {
        Reserve(list, new_size);
        for (auto const item_index : Range(list.size, new_size))
            PLACEMENT_NEW(list.data + item_index) Type();
    }
    list.size = new_size;
}
