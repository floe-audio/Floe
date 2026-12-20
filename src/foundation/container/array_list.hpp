// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "foundation/container/array.hpp"
#include "foundation/container/span.hpp"
#include "foundation/memory/allocators.hpp"
#include "foundation/universal_defs.hpp"
#include "foundation/utils/maths.hpp"
#include "foundation/utils/memory.hpp"

#include "contiguous.hpp"

// Resizeable arrays. There are 3 types, and one set of functions that works on all of them:
// - ArrayList: allocated, and you pass the allocator to every function that might allocate. It never frees or
//   destroys anything on its own, so it suits arena-owned data.
// - OwningArrayList: allocated from an allocator that is known from the type alone (such as
//   MallocArrayList). It frees its memory and destroys its items when it goes out of scope.
// - BoundedArray: a fixed amount of inline storage.
//
// Every function that adds items says in its name what happens when there isn't enough space:
// - 'Try': returns false and leaves the array as it was.
// - 'OrDrop'/'Truncating': whatever doesn't fit is dropped.
// - 'AssumeCapacity': it's a bug for it not to fit; nothing is allocated.
// - none of those: it always succeeds. An allocated array grows; for a BoundedArray it's a bug for it not to
//   fit.
//
// For text in inline storage, use BoundedString (bounded_string.hpp) rather than a BoundedArray of chars.

// All allocations must use the same allocator. Items must be trivially destructible.
template <typename Type>
requires(!Const<Type>)
struct ArrayList {
    NON_COPYABLE(ArrayList);
    DEFINE_CONTIGUOUS_CONTAINER_METHODS(Type, data, size)

    using ValueType = Type;

    constexpr ArrayList() = default;

    constexpr ArrayList(ArrayList&& other) {
        items = other.items;
        capacity_bytes = other.capacity_bytes;
        other.items = {};
        other.capacity_bytes = {};
    }

    constexpr usize Capacity() const { return capacity_bytes / sizeof(Type); }
    constexpr Span<u8> AllocatedSpan() const { return {(u8*)items.data, capacity_bytes}; }

    union {
        Span<Type> items {};
        struct {
            Type* data;
            usize size;
        };
    };
    usize capacity_bytes {};
};

// AllocatorSource is any type with a static Instance() function that returns an Allocator&.
template <typename Type, typename AllocatorSource>
requires(!Const<Type>)
struct OwningArrayList {
    NON_COPYABLE(OwningArrayList);
    DEFINE_CONTIGUOUS_CONTAINER_METHODS(Type, data, size)

    using ValueType = Type;

    constexpr OwningArrayList() = default;

    constexpr OwningArrayList(OwningArrayList&& other) {
        items = other.items;
        capacity_bytes = other.capacity_bytes;
        other.items = {};
        other.capacity_bytes = {};
    }

    constexpr OwningArrayList& operator=(OwningArrayList&& other) {
        if (this == &other) return *this;
        DestroyItemsAndFree();
        items = other.items;
        capacity_bytes = other.capacity_bytes;
        other.items = {};
        other.capacity_bytes = {};
        return *this;
    }

    constexpr ~OwningArrayList() { DestroyItemsAndFree(); }

    constexpr void DestroyItemsAndFree() {
        if constexpr (!TriviallyDestructible<Type>)
            for (auto& item : items)
                item.~Type();
        if (capacity_bytes) AllocatorSource::Instance().Free(AllocatedSpan());
        items = {};
        capacity_bytes = {};
    }

    constexpr usize Capacity() const { return capacity_bytes / sizeof(Type); }
    constexpr Span<u8> AllocatedSpan() const { return {(u8*)items.data, capacity_bytes}; }

    union {
        Span<Type> items {};
        struct {
            Type* data;
            usize size;
        };
    };
    usize capacity_bytes {};
};

template <typename Type, usize k_capacity>
requires(!Const<Type>)
struct BoundedArray {
    static_assert(TriviallyCopyable<Type>);

    DEFINE_CONTIGUOUS_CONTAINER_METHODS(Type, data, size)

    using ValueType = Type;

    constexpr BoundedArray() = default;

    // new_items must fit.
    explicit constexpr BoundedArray(Span<Type const> new_items) : size(new_items.size) {
        ASSERT(new_items.size <= k_capacity);
        for (auto const item_index : Range(new_items.size))
            data[item_index] = new_items[item_index];
    }

    template <usize k_array_size>
    requires(k_array_size <= k_capacity)
    constexpr BoundedArray(Array<Type, k_array_size> const& array) : size(k_array_size) {
        for (auto const item_index : Range(k_array_size))
            data[item_index] = array[item_index];
    }

    static constexpr usize Capacity() { return k_capacity; }

    Type data[k_capacity] {};
    usize size {};
};

namespace detail {

template <typename Type>
constexpr bool k_is_allocated_list = false;
template <typename Type>
constexpr bool k_is_allocated_list<ArrayList<Type>> = true;
template <typename Type, typename AllocatorSource>
constexpr bool k_is_allocated_list<OwningArrayList<Type, AllocatorSource>> = true;

template <typename Type>
constexpr bool k_is_bounded_array = false;
template <typename Type, usize k_capacity>
constexpr bool k_is_bounded_array<BoundedArray<Type, k_capacity>> = true;

template <typename Type>
struct NonDeducedHelper {
    using Result = Type;
};

} // namespace detail

template <typename ListType>
concept AllocatedList = detail::k_is_allocated_list<ListType>;

template <typename ListType>
concept AnyList = AllocatedList<ListType> || detail::k_is_bounded_array<ListType>;

// Stops a function argument from taking part in template argument deduction, so that anything convertible to
// it can be passed.
template <typename Type>
using NonDeduced = typename detail::NonDeducedHelper<Type>::Result;

namespace detail {

// Placement-new can't be used at compile-time. Only a BoundedArray is usable at compile-time, and its storage
// always holds live items, so assignment does the job there.
template <typename Type, class... Args>
constexpr void Construct(Type* ptr, Args&&... args) {
    if consteval {
        if constexpr (requires { *ptr = Type(Forward<Args>(args)...); })
            *ptr = Type(Forward<Args>(args)...);
        else
            ASSERT(false);
    } else {
        PLACEMENT_NEW(ptr) Type(Forward<Args>(args)...);
    }
}

template <typename Type>
constexpr void Destroy(Type* ptr) {
    if !consteval {
        ptr->~Type();
    }
}

template <typename Type>
constexpr void CallDestructors(Span<Type> items) {
    if consteval {
        return;
    }
    if constexpr (!TriviallyDestructible<Type>)
        for (auto& item : items)
            item.~Type();
    if constexpr (RUNTIME_SAFETY_CHECKS_ON) FillMemory(items.ToByteSpan(), 0xd0);
}

template <typename Type>
constexpr void CallConstructors(Span<Type> items) {
    if constexpr (!Fundamental<Type>)
        for (auto& item : items)
            detail::Construct(&item);
}

template <AnyList ListType>
constexpr void SetSize(ListType& list, usize new_size) {
    ASSERT(new_size <= list.Capacity());
    list.size = new_size;
}

template <AllocatedList ListType>
constexpr void Reserve(ListType& list, Allocator& allocator, usize new_capacity) {
    using Type = typename ListType::ValueType;

    auto const current_capacity = list.Capacity();
    if (new_capacity <= current_capacity) return;
    new_capacity = Max<usize>(4, current_capacity + (current_capacity / 2), new_capacity);

    auto const mem = allocator.Reallocate<Type>(new_capacity, list.AllocatedSpan(), list.size, true);
    ASSERT(mem.data != nullptr);

    list.items = {CheckedPointerCast<Type*>(mem.data), list.items.size};
    list.capacity_bytes = mem.size;
}

template <AllocatedList ListType>
constexpr void ClearAndFree(ListType& list, Allocator& allocator) {
    CallDestructors(list.Items());
    if (list.capacity_bytes) allocator.Free(list.AllocatedSpan());
    list.items = {};
    list.capacity_bytes = {};
}

template <AllocatedList ListType>
constexpr void ShrinkToFit(ListType& list, Allocator& allocator) {
    using Type = typename ListType::ValueType;

    auto const initial_size = list.size;
    if (list.Capacity() == initial_size) return;
    if (!initial_size) {
        detail::ClearAndFree(list, allocator);
        return;
    }
    auto const shrunk = allocator.Resize({
        .allocation = list.AllocatedSpan(),
        .new_size = initial_size * sizeof(Type),
        .move_memory_handler = Allocator::MoveMemoryHandlerForType<Type>(&initial_size),
    });
    list.items = {CheckedPointerCast<Type*>(shrunk.data), initial_size};
    list.capacity_bytes = shrunk.size;
}

// The result must be freed with the same allocator. Items in it are not destroyed.
template <AllocatedList ListType>
constexpr Span<typename ListType::ValueType> ToOwnedSpan(ListType& list, Allocator& allocator) {
    detail::ShrinkToFit(list, allocator);
    auto const result = list.items;
    list.items = {};
    list.capacity_bytes = {};
    return result;
}

// You must initialise the items in the gap that this creates (using placement-new).
template <AnyList ListType>
constexpr void MakeUninitialisedGapAssumeCapacity(ListType& list, usize pos, usize count) {
    using Type = typename ListType::ValueType;

    auto const initial_size = list.size;
    ASSERT(pos <= initial_size);
    ASSERT(count <= list.Capacity() - initial_size);
    list.size = initial_size + count;

    Type* const data = list.data;
    for (usize item_index = initial_size; item_index-- > pos;) {
        detail::Construct(data + item_index + count, Move(data[item_index]));
        detail::Destroy(data + item_index);
    }
}

template <AnyList ListType>
constexpr bool OverlapsItems(ListType const& list, Span<typename ListType::ValueType const> items) {
    auto const list_begin = (void const*)list.data;
    auto const list_end = (void const*)(list.data + list.size);
    auto const items_begin = (void const*)items.data;
    return items_begin >= list_begin && items_begin < list_end;
}

} // namespace detail

// Removing
// ==========================================================================================================

template <AnyList ListType>
PUBLIC constexpr void Clear(ListType& list) {
    if (!list.size) return;
    detail::CallDestructors(list.Items());
    list.size = 0;
}

template <AnyList ListType>
PUBLIC constexpr void Pop(ListType& list, usize num_to_pop_from_end = 1) {
    ASSERT(list.size >= num_to_pop_from_end);
    if (num_to_pop_from_end == 0) return;
    auto const new_size = list.size - num_to_pop_from_end;
    detail::CallDestructors(list.Items().SubSpan(new_size));
    list.size = new_size;
}

// Does nothing if index is out of range. Removes fewer if count goes past the end.
template <AnyList ListType>
PUBLIC constexpr void Remove(ListType& list, usize index, usize count = 1) {
    using Type = typename ListType::ValueType;

    if (count == 0) return;
    if (index >= list.size) return;
    if (count > list.size - index) count = list.size - index;

    Type* const data = list.data;

    for (auto const item_index : Range(index, index + count))
        detail::Destroy(data + item_index);

    for (auto const item_index : Range(index + count, list.size)) {
        detail::Construct(data + (item_index - count), Move(data[item_index]));
        detail::Destroy(data + item_index);
    }
    list.size = list.size - count;
}

// Does nothing if index is out of range. Doesn't keep the order of the items.
template <AnyList ListType>
PUBLIC constexpr void RemoveSwapLast(ListType& list, usize index) {
    using Type = typename ListType::ValueType;

    if (index >= list.size) return;

    Type* const data = list.data;
    auto const last_index = list.size - 1;
    if (index != last_index) Swap(data[index], data[last_index]);

    detail::Destroy(data + last_index);
    list.size = last_index;
}

// Returns the number of items removed.
template <AnyList ListType>
PUBLIC constexpr usize RemoveValueIf(ListType& list, auto&& should_remove_item) {
    usize num_removed = 0;
    for (usize item_index = 0; item_index < list.size;) {
        if (should_remove_item(list.data[item_index])) {
            Remove(list, item_index);
            ++num_removed;
        } else {
            ++item_index;
        }
    }
    return num_removed;
}

// Returns the number of items removed.
template <AnyList ListType>
PUBLIC constexpr usize RemoveValue(ListType& list, NonDeduced<typename ListType::ValueType> const& value) {
    return RemoveValueIf(list, [&value](auto const& item) { return item == value; });
}

// Returns the number of items removed. Doesn't keep the order of the items.
template <AnyList ListType>
PUBLIC constexpr usize RemoveValueIfSwapLast(ListType& list, auto&& should_remove_item) {
    usize num_removed = 0;
    for (usize item_index = 0; item_index < list.size;) {
        if (should_remove_item(list.data[item_index])) {
            RemoveSwapLast(list, item_index);
            ++num_removed;
        } else {
            ++item_index;
        }
    }
    return num_removed;
}

// Returns the number of items removed. Doesn't keep the order of the items.
template <AnyList ListType>
PUBLIC constexpr usize RemoveValueSwapLast(ListType& list,
                                           NonDeduced<typename ListType::ValueType> const& value) {
    return RemoveValueIfSwapLast(list, [&value](auto const& item) { return item == value; });
}

template <AnyList ListType>
requires(CharacterType<typename ListType::ValueType>)
PUBLIC constexpr void TrimWhitespace(ListType& list) {
    auto const trimmed = WhitespaceStripped(list.Items());
    Remove(list, 0, (usize)(trimmed.data - list.data));
    ASSERT(list.size >= trimmed.size);
    Pop(list, list.size - trimmed.size);
}

// AssumeCapacity: it's a bug for it not to fit
// ==========================================================================================================

template <AnyList ListType, typename ArgumentType = typename ListType::ValueType>
PUBLIC constexpr void AppendAssumeCapacity(ListType& list, ArgumentType&& value) {
    ASSERT(list.size < list.Capacity());
    detail::Construct(list.data + list.size, Forward<ArgumentType>(value));
    list.size = list.size + 1;
}

template <AnyList ListType, class... Args>
PUBLIC constexpr void EmplaceAssumeCapacity(ListType& list, Args&&... args) {
    ASSERT(list.size < list.Capacity());
    detail::Construct(list.data + list.size, Forward<Args>(args)...);
    list.size = list.size + 1;
}

template <AnyList ListType>
PUBLIC constexpr void AppendSpanAssumeCapacity(ListType& list,
                                               Span<typename ListType::ValueType const> new_items) {
    ASSERT(new_items.size <= list.Capacity() - list.size);
    auto const write_ptr = list.data + list.size;
    for (auto const item_index : Range(new_items.size))
        detail::Construct(write_ptr + item_index, new_items[item_index]);
    list.size = list.size + new_items.size;
}

template <AnyList ListType, typename ArgumentType = typename ListType::ValueType>
PUBLIC constexpr void InsertAssumeCapacity(ListType& list, usize pos, ArgumentType&& value) {
    detail::MakeUninitialisedGapAssumeCapacity(list, pos, 1);
    detail::Construct(list.data + pos, Forward<ArgumentType>(value));
}

template <AnyList ListType>
PUBLIC constexpr void
InsertSpanAssumeCapacity(ListType& list, usize pos, Span<typename ListType::ValueType const> new_items) {
    detail::MakeUninitialisedGapAssumeCapacity(list, pos, new_items.size);
    for (auto const item_index : Range(new_items.size))
        detail::Construct(list.data + pos + item_index, new_items[item_index]);
}

template <AnyList ListType>
PUBLIC constexpr void InsertRepeatedAssumeCapacity(ListType& list,
                                                   usize pos,
                                                   usize count,
                                                   NonDeduced<typename ListType::ValueType> const& value) {
    detail::MakeUninitialisedGapAssumeCapacity(list, pos, count);
    for (auto const item_index : Range(count))
        detail::Construct(list.data + pos + item_index, value);
}

// New items are default-constructed, except for fundamental types, which are left uninitialised.
template <AnyList ListType>
PUBLIC constexpr void ResizeAssumeCapacity(ListType& list, usize new_size) {
    auto const initial_size = list.size;
    if (new_size < initial_size) {
        detail::CallDestructors(list.Items().SubSpan(new_size));
        list.size = new_size;
    } else if (new_size > initial_size) {
        detail::SetSize(list, new_size);
        detail::CallConstructors(list.Items().SubSpan(initial_size));
    }
}

// Replaces the contents. new_items must not be a part of the list, unless it is exactly the whole list.
template <AnyList ListType>
PUBLIC constexpr void AssignAssumeCapacity(ListType& list,
                                           Span<typename ListType::ValueType const> new_items) {
    if (detail::OverlapsItems(list, new_items)) {
        ASSERT(new_items.data == list.data && new_items.size == list.size);
        return;
    }
    Clear(list);
    AppendSpanAssumeCapacity(list, new_items);
}

// Replaces the contents with count items, each constructed from args.
template <AnyList ListType, class... Args>
PUBLIC constexpr void AssignRepeatedAssumeCapacity(ListType& list, usize count, Args const&... args) {
    Clear(list);
    detail::SetSize(list, count);
    for (auto const item_index : Range(count))
        detail::Construct(list.data + item_index, args...);
}

// Replaces the contents by moving from new_items.
template <AnyList ListType>
PUBLIC constexpr void MoveAssignAssumeCapacity(ListType& list, Span<typename ListType::ValueType> new_items) {
    Clear(list);
    detail::SetSize(list, new_items.size);
    for (auto const item_index : Range(new_items.size))
        detail::Construct(list.data + item_index, Move(new_items[item_index]));
}

namespace detail {

// The capacity needed can't be known up front, so ensure_capacity is called with the total needed before each
// replacement.
template <AnyList ListType>
constexpr usize ReplaceSpan(ListType& list,
                            Span<typename ListType::ValueType const> search_items,
                            Span<typename ListType::ValueType const> replacement_items,
                            auto&& ensure_capacity) {
    if (search_items.size == 0) return 0;

    usize num_replaced = 0;
    usize item_index = 0;
    while (item_index + search_items.size <= list.size) {
        auto const is_match = ({
            bool m = true;
            for (auto const search_index : Range(search_items.size))
                if (list.data[item_index + search_index] != search_items[search_index]) {
                    m = false;
                    break;
                }
            m;
        });
        if (!is_match) {
            ++item_index;
            continue;
        }
        Remove(list, item_index, search_items.size);
        ensure_capacity(list.size + replacement_items.size);
        InsertSpanAssumeCapacity(list, item_index, replacement_items);
        ++num_replaced;
        // The replacement is skipped so that it's never searched (it might contain the search items).
        item_index += replacement_items.size;
    }
    return num_replaced;
}

} // namespace detail

// Try: returns false, leaving the list as it was, if there isn't enough capacity. Nothing is allocated.
// ==========================================================================================================

template <AnyList ListType, typename ArgumentType = typename ListType::ValueType>
[[nodiscard]] PUBLIC constexpr bool TryAppend(ListType& list, ArgumentType&& value) {
    if (list.size == list.Capacity()) return false;
    AppendAssumeCapacity(list, Forward<ArgumentType>(value));
    return true;
}

template <AnyList ListType>
[[nodiscard]] PUBLIC constexpr bool TryAppendSpan(ListType& list,
                                                  Span<typename ListType::ValueType const> new_items) {
    if (new_items.size > list.Capacity() - list.size) return false;
    AppendSpanAssumeCapacity(list, new_items);
    return true;
}

template <AnyList ListType, typename ArgumentType = typename ListType::ValueType>
[[nodiscard]] PUBLIC constexpr bool TryInsert(ListType& list, usize pos, ArgumentType&& value) {
    if (list.size == list.Capacity()) return false;
    InsertAssumeCapacity(list, pos, Forward<ArgumentType>(value));
    return true;
}

template <AnyList ListType>
[[nodiscard]] PUBLIC constexpr bool TryAssign(ListType& list,
                                              Span<typename ListType::ValueType const> new_items) {
    if (new_items.size > list.Capacity()) return false;
    AssignAssumeCapacity(list, new_items);
    return true;
}

template <AnyList ListType>
[[nodiscard]] PUBLIC constexpr bool TryResize(ListType& list, usize new_size) {
    if (new_size > list.Capacity()) return false;
    ResizeAssumeCapacity(list, new_size);
    return true;
}

// OrDrop/Truncating: whatever doesn't fit in the capacity is dropped. Nothing is allocated.
// ==========================================================================================================

template <AnyList ListType, typename ArgumentType = typename ListType::ValueType>
PUBLIC constexpr void AppendOrDrop(ListType& list, ArgumentType&& value) {
    if (list.size == list.Capacity()) return;
    AppendAssumeCapacity(list, Forward<ArgumentType>(value));
}

template <AnyList ListType>
PUBLIC constexpr void AppendSpanTruncating(ListType& list,
                                           Span<typename ListType::ValueType const> new_items) {
    AppendSpanAssumeCapacity(list, new_items.SubSpan(0, list.Capacity() - list.size));
}

template <AnyList ListType>
PUBLIC constexpr void AssignTruncating(ListType& list, Span<typename ListType::ValueType const> new_items) {
    AssignAssumeCapacity(list, new_items.SubSpan(0, list.Capacity()));
}

// ArrayList
// ==========================================================================================================

template <typename Type>
PUBLIC constexpr void Reserve(ArrayList<Type>& list, Allocator& allocator, usize capacity) {
    static_assert(TriviallyDestructible<Type>,
                  "ArrayList never destroys its items; use an OwningArrayList or redesign the item type");
    detail::Reserve(list, allocator, capacity);
}

template <typename Type>
PUBLIC constexpr void ClearAndFree(ArrayList<Type>& list, Allocator& allocator) {
    detail::ClearAndFree(list, allocator);
}

template <typename Type>
PUBLIC constexpr void ShrinkToFit(ArrayList<Type>& list, Allocator& allocator) {
    detail::ShrinkToFit(list, allocator);
}

// The list is left empty. The result must be freed with the same allocator.
template <typename Type>
[[nodiscard]] PUBLIC constexpr Span<Type> ToOwnedSpan(ArrayList<Type>& list, Allocator& allocator) {
    return detail::ToOwnedSpan(list, allocator);
}

template <typename Type, typename ArgumentType = Type>
PUBLIC constexpr void Append(ArrayList<Type>& list, Allocator& allocator, ArgumentType&& value) {
    Reserve(list, allocator, list.size + 1);
    AppendAssumeCapacity(list, Forward<ArgumentType>(value));
}

template <typename Type, class... Args>
PUBLIC constexpr void Emplace(ArrayList<Type>& list, Allocator& allocator, Args&&... args) {
    Reserve(list, allocator, list.size + 1);
    EmplaceAssumeCapacity(list, Forward<Args>(args)...);
}

template <typename Type>
PUBLIC constexpr void
AppendSpan(ArrayList<Type>& list, Allocator& allocator, Span<NonDeduced<Type> const> new_items) {
    Reserve(list, allocator, list.size + new_items.size);
    AppendSpanAssumeCapacity(list, new_items);
}

// Returns true if the value was added.
template <typename Type>
PUBLIC constexpr bool
AppendIfNotAlreadyThere(ArrayList<Type>& list, Allocator& allocator, NonDeduced<Type> const& value) {
    if (Find(list, value)) return false;
    Append(list, allocator, value);
    return true;
}

template <typename Type, typename ArgumentType = Type>
PUBLIC constexpr void Insert(ArrayList<Type>& list, Allocator& allocator, usize pos, ArgumentType&& value) {
    Reserve(list, allocator, list.size + 1);
    InsertAssumeCapacity(list, pos, Forward<ArgumentType>(value));
}

template <typename Type>
PUBLIC constexpr void
InsertSpan(ArrayList<Type>& list, Allocator& allocator, usize pos, Span<NonDeduced<Type> const> new_items) {
    Reserve(list, allocator, list.size + new_items.size);
    InsertSpanAssumeCapacity(list, pos, new_items);
}

template <typename Type>
PUBLIC constexpr void InsertRepeated(ArrayList<Type>& list,
                                     Allocator& allocator,
                                     usize pos,
                                     usize count,
                                     NonDeduced<Type> const& value) {
    Reserve(list, allocator, list.size + count);
    InsertRepeatedAssumeCapacity(list, pos, count, value);
}

template <typename Type, typename ArgumentType = Type>
PUBLIC constexpr void Prepend(ArrayList<Type>& list, Allocator& allocator, ArgumentType&& value) {
    Insert(list, allocator, 0, Forward<ArgumentType>(value));
}

template <typename Type>
PUBLIC constexpr void
PrependSpan(ArrayList<Type>& list, Allocator& allocator, Span<NonDeduced<Type> const> new_items) {
    InsertSpan(list, allocator, 0, new_items);
}

// New items are default-constructed, except for fundamental types, which are left uninitialised.
template <typename Type>
PUBLIC constexpr void Resize(ArrayList<Type>& list, Allocator& allocator, usize new_size) {
    Reserve(list, allocator, new_size);
    ResizeAssumeCapacity(list, new_size);
}

// Replaces the contents. new_items must not be a part of the list, unless it is exactly the whole list.
template <typename Type>
PUBLIC constexpr void
Assign(ArrayList<Type>& list, Allocator& allocator, Span<NonDeduced<Type> const> new_items) {
    if (detail::OverlapsItems(list, new_items)) {
        ASSERT(new_items.data == list.data && new_items.size == list.size);
        return;
    }
    Clear(list);
    Reserve(list, allocator, new_items.size);
    AppendSpanAssumeCapacity(list, new_items);
}

template <typename Type, class... Args>
PUBLIC constexpr void
AssignRepeated(ArrayList<Type>& list, Allocator& allocator, usize count, Args const&... args) {
    Clear(list);
    Reserve(list, allocator, count);
    AssignRepeatedAssumeCapacity(list, count, args...);
}

// Returns the number of replacements made.
template <typename Type>
PUBLIC constexpr usize ReplaceSpan(ArrayList<Type>& list,
                                   Allocator& allocator,
                                   Span<NonDeduced<Type> const> search_items,
                                   Span<NonDeduced<Type> const> replacement_items) {
    return detail::ReplaceSpan(list, search_items, replacement_items, [&](usize capacity) {
        Reserve(list, allocator, capacity);
    });
}

// The terminator is put after the last item; it isn't counted in the size.
// The allocator's type is a template so that this is always a better match than the overload that takes a
// String and an ArenaAllocator.
template <Integral Type, typename AllocatorType>
requires(__is_base_of(Allocator, AllocatorType))
PUBLIC constexpr Type* NullTerminated(ArrayList<Type>& list, AllocatorType& allocator) {
    Reserve(list, allocator, list.size + 1);
    list.data[list.size] = 0;
    return list.data;
}

// OwningArrayList
// ==========================================================================================================

template <typename Type, typename AllocatorSource>
PUBLIC constexpr void Reserve(OwningArrayList<Type, AllocatorSource>& list, usize capacity) {
    detail::Reserve(list, AllocatorSource::Instance(), capacity);
}

template <typename Type, typename AllocatorSource>
PUBLIC constexpr void ClearAndFree(OwningArrayList<Type, AllocatorSource>& list) {
    list.DestroyItemsAndFree();
}

template <typename Type, typename AllocatorSource>
PUBLIC constexpr void ShrinkToFit(OwningArrayList<Type, AllocatorSource>& list) {
    detail::ShrinkToFit(list, AllocatorSource::Instance());
}

// The list is left empty. The result must be freed with the list's allocator, and the items in it destroyed
// if they need it.
template <typename Type, typename AllocatorSource>
[[nodiscard]] PUBLIC constexpr Span<Type> ToOwnedSpan(OwningArrayList<Type, AllocatorSource>& list) {
    return detail::ToOwnedSpan(list, AllocatorSource::Instance());
}

template <typename Type, typename AllocatorSource, typename ArgumentType = Type>
PUBLIC constexpr void Append(OwningArrayList<Type, AllocatorSource>& list, ArgumentType&& value) {
    Reserve(list, list.size + 1);
    AppendAssumeCapacity(list, Forward<ArgumentType>(value));
}

template <typename Type, typename AllocatorSource, class... Args>
PUBLIC constexpr void Emplace(OwningArrayList<Type, AllocatorSource>& list, Args&&... args) {
    Reserve(list, list.size + 1);
    EmplaceAssumeCapacity(list, Forward<Args>(args)...);
}

template <typename Type, typename AllocatorSource>
PUBLIC constexpr void AppendSpan(OwningArrayList<Type, AllocatorSource>& list,
                                 Span<NonDeduced<Type> const> new_items) {
    Reserve(list, list.size + new_items.size);
    AppendSpanAssumeCapacity(list, new_items);
}

// Returns true if the value was added.
template <typename Type, typename AllocatorSource>
PUBLIC constexpr bool AppendIfNotAlreadyThere(OwningArrayList<Type, AllocatorSource>& list,
                                              NonDeduced<Type> const& value) {
    if (Find(list, value)) return false;
    Append(list, value);
    return true;
}

template <typename Type, typename AllocatorSource, typename ArgumentType = Type>
PUBLIC constexpr void Insert(OwningArrayList<Type, AllocatorSource>& list, usize pos, ArgumentType&& value) {
    Reserve(list, list.size + 1);
    InsertAssumeCapacity(list, pos, Forward<ArgumentType>(value));
}

template <typename Type, typename AllocatorSource>
PUBLIC constexpr void
InsertSpan(OwningArrayList<Type, AllocatorSource>& list, usize pos, Span<NonDeduced<Type> const> new_items) {
    Reserve(list, list.size + new_items.size);
    InsertSpanAssumeCapacity(list, pos, new_items);
}

template <typename Type, typename AllocatorSource>
PUBLIC constexpr void InsertRepeated(OwningArrayList<Type, AllocatorSource>& list,
                                     usize pos,
                                     usize count,
                                     NonDeduced<Type> const& value) {
    Reserve(list, list.size + count);
    InsertRepeatedAssumeCapacity(list, pos, count, value);
}

template <typename Type, typename AllocatorSource, typename ArgumentType = Type>
PUBLIC constexpr void Prepend(OwningArrayList<Type, AllocatorSource>& list, ArgumentType&& value) {
    Insert(list, 0, Forward<ArgumentType>(value));
}

template <typename Type, typename AllocatorSource>
PUBLIC constexpr void PrependSpan(OwningArrayList<Type, AllocatorSource>& list,
                                  Span<NonDeduced<Type> const> new_items) {
    InsertSpan(list, 0, new_items);
}

// New items are default-constructed, except for fundamental types, which are left uninitialised.
template <typename Type, typename AllocatorSource>
PUBLIC constexpr void Resize(OwningArrayList<Type, AllocatorSource>& list, usize new_size) {
    Reserve(list, new_size);
    ResizeAssumeCapacity(list, new_size);
}

// Replaces the contents. new_items must not be a part of the list, unless it is exactly the whole list.
template <typename Type, typename AllocatorSource>
PUBLIC constexpr void Assign(OwningArrayList<Type, AllocatorSource>& list,
                             Span<NonDeduced<Type> const> new_items) {
    if (detail::OverlapsItems(list, new_items)) {
        ASSERT(new_items.data == list.data && new_items.size == list.size);
        return;
    }
    Clear(list);
    Reserve(list, new_items.size);
    AppendSpanAssumeCapacity(list, new_items);
}

template <typename Type, typename AllocatorSource, class... Args>
PUBLIC constexpr void
AssignRepeated(OwningArrayList<Type, AllocatorSource>& list, usize count, Args const&... args) {
    Clear(list);
    Reserve(list, count);
    AssignRepeatedAssumeCapacity(list, count, args...);
}

// Replaces the contents by moving from new_items.
template <typename Type, typename AllocatorSource>
PUBLIC constexpr void MoveAssign(OwningArrayList<Type, AllocatorSource>& list,
                                 Span<NonDeduced<Type>> new_items) {
    Clear(list);
    Reserve(list, new_items.size);
    MoveAssignAssumeCapacity(list, new_items);
}

// Returns the number of replacements made.
template <typename Type, typename AllocatorSource>
PUBLIC constexpr usize ReplaceSpan(OwningArrayList<Type, AllocatorSource>& list,
                                   Span<NonDeduced<Type> const> search_items,
                                   Span<NonDeduced<Type> const> replacement_items) {
    return detail::ReplaceSpan(list, search_items, replacement_items, [&](usize capacity) {
        Reserve(list, capacity);
    });
}

// The terminator is put after the last item; it isn't counted in the size.
template <Integral Type, typename AllocatorSource>
PUBLIC constexpr Type* NullTerminated(OwningArrayList<Type, AllocatorSource>& list) {
    Reserve(list, list.size + 1);
    list.data[list.size] = 0;
    return list.data;
}

// BoundedArray: it's a bug for it not to fit
// ==========================================================================================================

template <typename Type, usize k_capacity, typename ArgumentType = Type>
PUBLIC constexpr void Append(BoundedArray<Type, k_capacity>& list, ArgumentType&& value) {
    AppendAssumeCapacity(list, Forward<ArgumentType>(value));
}

template <typename Type, usize k_capacity, class... Args>
PUBLIC constexpr void Emplace(BoundedArray<Type, k_capacity>& list, Args&&... args) {
    EmplaceAssumeCapacity(list, Forward<Args>(args)...);
}

template <typename Type, usize k_capacity>
PUBLIC constexpr void AppendSpan(BoundedArray<Type, k_capacity>& list,
                                 Span<NonDeduced<Type> const> new_items) {
    AppendSpanAssumeCapacity(list, new_items);
}

// Returns true if the value was added.
template <typename Type, usize k_capacity>
PUBLIC constexpr bool AppendIfNotAlreadyThere(BoundedArray<Type, k_capacity>& list,
                                              NonDeduced<Type> const& value) {
    if (Find(list, value)) return false;
    AppendAssumeCapacity(list, value);
    return true;
}

template <typename Type, usize k_capacity, typename ArgumentType = Type>
PUBLIC constexpr void Insert(BoundedArray<Type, k_capacity>& list, usize pos, ArgumentType&& value) {
    InsertAssumeCapacity(list, pos, Forward<ArgumentType>(value));
}

template <typename Type, usize k_capacity>
PUBLIC constexpr void
InsertSpan(BoundedArray<Type, k_capacity>& list, usize pos, Span<NonDeduced<Type> const> new_items) {
    InsertSpanAssumeCapacity(list, pos, new_items);
}

template <typename Type, usize k_capacity, typename ArgumentType = Type>
PUBLIC constexpr void Prepend(BoundedArray<Type, k_capacity>& list, ArgumentType&& value) {
    InsertAssumeCapacity(list, 0, Forward<ArgumentType>(value));
}

// New items are default-constructed, except for fundamental types, which are left as they were.
template <typename Type, usize k_capacity>
PUBLIC constexpr void Resize(BoundedArray<Type, k_capacity>& list, usize new_size) {
    ResizeAssumeCapacity(list, new_size);
}

// Replaces the contents. new_items must not be a part of the list, unless it is exactly the whole list.
template <typename Type, usize k_capacity>
PUBLIC constexpr void Assign(BoundedArray<Type, k_capacity>& list, Span<NonDeduced<Type> const> new_items) {
    AssignAssumeCapacity(list, new_items);
}

template <typename Type, usize k_capacity, class... Args>
PUBLIC constexpr void AssignRepeated(BoundedArray<Type, k_capacity>& list, usize count, Args const&... args) {
    AssignRepeatedAssumeCapacity(list, count, args...);
}

// Returns the number of replacements made.
template <typename Type, usize k_capacity>
PUBLIC constexpr usize ReplaceSpan(BoundedArray<Type, k_capacity>& list,
                                   Span<NonDeduced<Type> const> search_items,
                                   Span<NonDeduced<Type> const> replacement_items) {
    return detail::ReplaceSpan(list, search_items, replacement_items, [](usize capacity) {
        ASSERT(capacity <= k_capacity);
    });
}
