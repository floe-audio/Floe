// Copyright 2018-2025 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "foundation/container/span.hpp"
#include "foundation/container/tagged_union.hpp"
#include "foundation/memory/cloneable.hpp"
#include "foundation/universal_defs.hpp"
#include "foundation/utils/algorithm.hpp"
#include "foundation/utils/linked_list.hpp"
#include "foundation/utils/memory.hpp"

// Implementers override the 3 Do* functions. Everything else is built on top of those.
//
// Running out of memory is a panic: no function here returns null.
struct Allocator {
    virtual ~Allocator() = default;

    // Returns at least `size` bytes; it can be more if the allocator has slack to give. Return an empty span
    // on failure.
    virtual Span<u8> DoAlloc(usize size, usize alignment) = 0;

    // Changes the size of an allocation without moving it. Shrinking must always succeed.
    virtual bool DoTryResizeInPlace(Span<u8> allocation, usize new_size) = 0;

    virtual void DoFree(Span<u8> allocation) = 0;

    // Bytes
    // ======================================================================================================

    // The result may be larger than requested.
    Span<u8> AllocBytesOversized(usize size, usize alignment) {
        if constexpr (RUNTIME_SAFETY_CHECKS_ON) {
            ASSERT(size != 0);
            ASSERT(size < Gb(10));
            ASSERT(alignment != 0);
            ASSERT(IsPowerOfTwo(alignment));
        }
        auto const result = DoAlloc(size, alignment);
        if (result.data == nullptr) Panic("out of memory");
        ASSERT_HOT(result.size >= size);
        return result;
    }

    Span<u8> AllocBytes(usize size, usize alignment) {
        return {AllocBytesOversized(size, alignment).data, size};
    }

    // On success, the allocation is new_size bytes at the same address.
    [[nodiscard]] bool TryResizeInPlace(Span<u8> allocation, usize new_size) {
        if constexpr (RUNTIME_SAFETY_CHECKS_ON) {
            ASSERT(allocation.size != 0);
            ASSERT(new_size != 0);
        }
        if (new_size == allocation.size) return true;
        auto const resized = DoTryResizeInPlace(allocation, new_size);
        ASSERT_HOT(resized || new_size > allocation.size);
        return resized;
    }

    void Free(Span<u8> allocation) {
        if constexpr (RUNTIME_SAFETY_CHECKS_ON) ASSERT(allocation.size != 0);
        DoFree(allocation);
    }

    // Grows or shrinks an allocation, moving it if it can't be done in place. `existing` can be empty. The
    // first bytes_to_preserve bytes are kept. The result may be larger than requested.
    Span<u8>
    ReallocBytesOversized(Span<u8> existing, usize alignment, usize new_size, usize bytes_to_preserve) {
        if (!existing.size) return AllocBytesOversized(new_size, alignment);
        if (TryResizeInPlace(existing, new_size)) return {existing.data, new_size};
        auto const result = AllocBytesOversized(new_size, alignment);
        CopyMemory(result.data, existing.data, bytes_to_preserve);
        Free(existing);
        return result;
    }

    // Typed
    // ======================================================================================================

    // Uninitialised. If it's a type that has a constructor, you need to call placement-new on each item.
    template <typename Type>
    Span<Type> Alloc(usize count) {
        if (!count) return {};
        return {CheckedPointerCast<Type*>(AllocBytes(count * sizeof(Type), alignof(Type)).data), count};
    }

    template <typename Type>
    void Free(Span<Type> data) {
        Free(Span<u8> {(u8*)data.data, data.size * sizeof(Type)});
    }

    // Grows or shrinks an allocation of objects, moving them if it can't be done in place. `existing` can be
    // empty. The first num_used objects are kept. The result may be larger than requested and not divisible
    // by sizeof(Type).
    template <typename Type>
    Span<u8> ReallocOversized(Span<u8> existing, usize num_used, usize new_count) {
        if constexpr (TriviallyCopyable<Type>) {
            return ReallocBytesOversized(existing,
                                         alignof(Type),
                                         new_count * sizeof(Type),
                                         num_used * sizeof(Type));
        } else {
            static_assert(
                MoveConstructible<Type>,
                "When reallocating, the objects might be moved to a new block of memory. Therefore your type needs to be move-constructible.");

            auto const new_size = new_count * sizeof(Type);
            if (!existing.size) return AllocBytesOversized(new_size, alignof(Type));
            if (TryResizeInPlace(existing, new_size)) return {existing.data, new_size};
            auto const result = AllocBytesOversized(new_size, alignof(Type));
            auto const destination = (Type*)(void*)result.data;
            auto const source = (Type*)(void*)existing.data;
            for (auto const i : Range(num_used)) {
                PLACEMENT_NEW(destination + i) Type(Move(source[i]));
                source[i].~Type();
            }
            Free(existing);
            return result;
        }
    }

    // As above, but the result is exactly new_count objects.
    template <typename Type>
    [[nodiscard]] Span<Type> Realloc(Span<Type> data, usize num_used, usize new_count) {
        auto const result = ReallocOversized<Type>(data.ToByteSpan(), num_used, new_count);
        return {CheckedPointerCast<Type*>(result.data), new_count};
    }

    // Gives back the unused tail of an allocation. The objects stay where they are.
    template <typename Type>
    [[nodiscard]] Span<Type> ShrinkTo(Span<Type> data, usize new_count) {
        ASSERT(new_count <= data.size);
        if (new_count == data.size) return data;
        if (!new_count) {
            Free(data);
            return {};
        }
        auto const shrunk = TryResizeInPlace(data.ToByteSpan(), new_count * sizeof(Type));
        ASSERT(shrunk);
        return {data.data, new_count};
    }

    template <typename Type>
    Type* NewUninitialised() {
        return (Type*)(void*)AllocBytes(sizeof(Type), alignof(Type)).data;
    }

    template <typename Type, typename... Args>
    Type* New(Args&&... args) {
        auto result = NewUninitialised<Type>();
        PLACEMENT_NEW(result) Type(Forward<Args>(args)...);
        return result;
    }

    // Allocates default-initialised objects of exactly count.
    template <typename Type>
    Span<Type> NewMultiple(usize count) {
        auto result = Alloc<Type>(count);
        for (auto& i : result)
            PLACEMENT_NEW(&i) Type();
        return result;
    }

    template <typename Type>
    auto Clone(Type const& container, CloneType clone_type = CloneType::Shallow) {
        using ValueType = RemoveConst<typename Type::ValueType>;
        static_assert(TriviallyCopyable<ValueType> || Cloneable<ValueType>);

        if (!container.size) return Span<ValueType> {};
        auto result = Alloc<ValueType>(container.size);

        switch (clone_type) {
            case CloneType::Shallow: {
                for (auto const i : Range(container.size))
                    PLACEMENT_NEW(&result[i]) ValueType(container[i]);
                break;
            }
            case CloneType::Deep: {
                for (auto const i : Range(container.size))
                    if constexpr (Cloneable<ValueType>)
                        PLACEMENT_NEW(&result[i]) ValueType(container[i].Clone(*this, CloneType::Deep));
                    else if constexpr (TriviallyCopyable<ValueType>)
                        PLACEMENT_NEW(&result[i]) ValueType(container[i]);
                    else
                        PanicIfReached();

                break;
            }
        }
        return result;
    }

    // Only use on a pointer allocated with New
    template <typename Type>
    void Delete(Type* ptr) {
        ptr->~Type();
        Free({(u8*)ptr, sizeof(Type)});
    }

    // Only use on a pointer allocated with NewMultiple
    template <typename Type>
    void Delete(Span<Type> data) {
        for (auto& d : data)
            d.~Type();
        Free(data);
    }
};

template <typename Type>
constexpr Span<RemoveConst<Type>> Span<Type>::Clone(Allocator& a, CloneType clone_type) const {
    return a.Clone(*this, clone_type);
}

template <TriviallyCopyable Type>
constexpr Optional<Type> Optional<Type>::Clone(Allocator& a, CloneType clone_type) const {
    if (HasValue()) return Value().Clone(a, clone_type);
    return k_nullopt;
}

template <typename Type>
requires(!TriviallyCopyable<Type>)
constexpr Optional<Type> Optional<Type>::Clone(Allocator& a, CloneType clone_type) const {
    if (HasValue()) return Value().Clone(a, clone_type);
    return k_nullopt;
}

static constexpr Optional<Span<u8>>
HandleBumpAllocation(Span<u8> stack, usize& cursor, usize size, usize alignment) {
    if (!stack.size) return k_nullopt;

    auto const align_to_add = BytesToAddForAlignment((uintptr)(stack.data + cursor), alignment);
    auto const aligned_cursor = cursor + align_to_add;
    auto const cursor_after_allocation = aligned_cursor + size;
    if (cursor_after_allocation <= stack.size) {
        Span<u8> result {stack.data + aligned_cursor, size};
        cursor = cursor_after_allocation;
        return result;
    }

    return k_nullopt;
}

static constexpr bool TryGrowingInPlace(Span<u8> stack, usize& cursor, Span<u8> allocation, usize new_size) {
    if (End(allocation) != stack.data + cursor) return false;
    auto const resized_end = allocation.data + new_size;
    if (resized_end > End(stack)) return false;
    ASSERT(resized_end >= stack.data);
    cursor = (usize)(resized_end - stack.data);
    return true;
}

static constexpr void HandleBumpFree(Span<u8> data_to_free, u8 const* stack_data, usize& cursor) {
    if (data_to_free.data && End(data_to_free) == (stack_data + cursor)) {
        if constexpr (RUNTIME_SAFETY_CHECKS_ON) {
            // fill the memory with a pattern to help catch use-after-free bugs
            FillMemory(data_to_free.data, 0xCD, data_to_free.size);
        }
        cursor -= data_to_free.size;
    }
}

static constexpr void
HandleBumpShrink(Span<u8> allocation, usize required_bytes, u8 const* stack_data, usize& cursor) {
    ASSERT(allocation.size >= required_bytes);

    // lets just pretend that the bit that would be leftover from shrinking is an allocation that we
    // should free
    HandleBumpFree(allocation.Suffix(allocation.size - required_bytes), stack_data, cursor);
}

// A basic arena allocator that allows for a convenient way to free all of the data at once in the destructor.
// Essentially fixed size buffers are allocated using the given child Allocator when needed. If
// the allocation fits inside the buffer then the cursor is incremented. Or if not, a new region is allocated
// and the cursor is set there. Deallocation happens all at once in the destructor, however, calling Free on
// memory that was just allocated will move the cursor back; allowing you to used that memory again.
//
// https://en.wikipedia.org/wiki/Region-based_memory_management
struct ArenaAllocator : public Allocator {
    struct Region {
        Region* next;
        Region* prev;
        usize size;
        bool from_child_allocator;

        Span<u8> AllocedMemory() {
            ASSERT(size != 0);
            return {(u8*)this, size};
        }
        u8* BufferData() { return (u8*)this + HeaderAllocSize(); }
        usize BufferSize() const {
            ASSERT(size > HeaderAllocSize());
            return size - HeaderAllocSize();
        }
        Span<u8> BufferView() { return {BufferData(), BufferSize()}; }
        static constexpr usize HeaderAllocSize() {
            static_assert(k_max_alignment * 2 >= sizeof(Region));
            return k_max_alignment * 2;
        }
    };

    ArenaAllocator(Allocator& child_allocator,
                   usize reserve_first_region_bytes = 0,
                   usize minimum_bytes_per_region = 64)
        : minimum_bytes_per_region(minimum_bytes_per_region)
        , child_allocator(child_allocator) {
        if (reserve_first_region_bytes) CreateAndPrependRegionToList(reserve_first_region_bytes, 0);
    }

    ArenaAllocator(Allocator& child_allocator, Span<u8> inline_storage, usize minimum_bytes_per_region = 64)
        : minimum_bytes_per_region(minimum_bytes_per_region)
        , child_allocator(child_allocator) {
        if (inline_storage.size > Region::HeaderAllocSize()) {
            ASSERT(IsAligned(inline_storage.data, alignof(Region)), "larger alignment required");

            auto new_region = CheckedPointerCast<Region*>(inline_storage.data);
            new_region->size = inline_storage.size;
            new_region->from_child_allocator = false;

            DoublyLinkedListPrepend(*this, new_region);
            current_region_cursor = 0;
        }
    }
    ~ArenaAllocator() { FreeAll(); }

    ArenaAllocator(ArenaAllocator&& other) : child_allocator(other.child_allocator) {
        first = other.first;
        last = other.last;
        current_region_cursor = other.current_region_cursor;
        minimum_bytes_per_region = other.minimum_bytes_per_region;

        other.first = {};
        other.last = {};
        other.current_region_cursor = {};
    }

    // child_allocator is a reference so it can't be rebound.
    ArenaAllocator& operator=(ArenaAllocator&& other) = delete;

    NON_COPYABLE(ArenaAllocator);

    Span<u8> DoAlloc(usize size, usize alignment) override {
        // Regions are only aligned to k_max_alignment so larger alignments might need padding.
        auto const size_with_padding = size + (alignment > k_max_alignment ? alignment - k_max_alignment : 0);

        auto current_region_header = first ? first : CreateAndPrependRegionToList(size_with_padding, 0);
        while (true) {
            if (auto allocation = HandleBumpAllocation(current_region_header->BufferView(),
                                                       current_region_cursor,
                                                       size,
                                                       alignment)) {
                return *allocation;
            }

            current_region_header =
                CreateAndPrependRegionToList(size_with_padding, current_region_header->BufferSize());
        }
        PanicIfReached();
        return {};
    }

    bool DoTryResizeInPlace(Span<u8> allocation, usize new_size) override {
        ASSERT(first);
        if (new_size > allocation.size)
            return TryGrowingInPlace(first->BufferView(), current_region_cursor, allocation, new_size);
        HandleBumpShrink(allocation, new_size, first->BufferData(), current_region_cursor);
        return true;
    }

    void DoFree(Span<u8> allocation) override {
        ASSERT(first);
        HandleBumpFree(allocation, first->BufferData(), current_region_cursor);
    }

    void FreeAll() {
        for (auto region = first; region != nullptr;) {
            auto region_to_free = region;
            region = region->next; // needs to be done prior to freeing

            if (region_to_free->from_child_allocator) child_allocator.Free(region_to_free->AllocedMemory());
        }
        first = nullptr;
        last = nullptr;
        current_region_cursor = 0;
    }

    // Empties the arena but keeps hold of a single region that's big enough for everything that was in it,
    // so that doing the same work again needs no new regions.
    void Reset() {
        if (first == nullptr) return;
        if (first == last) {
            current_region_cursor = 0;
            return;
        }

        // Start at the last region (oldest) and work our way back to the first (newest), freeing regions and
        // summing the sizes.
        usize size_used = current_region_cursor;
        for (auto r = first->next; r != nullptr;) {
            size_used += r->BufferSize();

            auto const region_to_free = r;
            r = r->next;
            if (region_to_free->from_child_allocator) child_allocator.Free(region_to_free->AllocedMemory());
        }

        // The first region is the newest and largest region so that's the one we keep.
        // If there's inline storage, it should be the oldest region (it's created in the constructor). If we
        // got this far, we must have multiple regions and therefore the newest region must have been
        // allocated.
        ASSERT(first->from_child_allocator);
        auto memory = first->AllocedMemory();
        if (auto const required_size = size_used + Region::HeaderAllocSize(); required_size > memory.size) {
            if (child_allocator.TryResizeInPlace(memory, required_size)) {
                memory.size = required_size;
            } else {
                child_allocator.Free(memory);
                memory = child_allocator.AllocBytesOversized(required_size, k_max_alignment);
            }
        }

        auto new_region = CheckedPointerCast<Region*>(memory.data);
        new_region->size = memory.size;
        new_region->next = nullptr;
        new_region->prev = nullptr;
        new_region->from_child_allocator = true;

        first = new_region;
        last = new_region;
        current_region_cursor = 0;
    }

    // Frees everything allocated since TotalUsed() returned total_used. Returns the new TotalUsed(), which
    // is larger than requested if getting all the way back would mean giving up the current region.
    usize RewindTo(usize size) {
        if (!first) return 0;

        // We need to work out what region the size is in by starting from the last (oldest) region and
        // working towards the first (newest).
        usize pos = 0;
        for (auto r = last; r != nullptr; r = r->prev) {
            if (r == first) {
                auto const new_current_region_cursor = size - pos;
                ASSERT(new_current_region_cursor <= current_region_cursor);

                if constexpr (RUNTIME_SAFETY_CHECKS_ON)
                    FillMemory(first->BufferData() + new_current_region_cursor,
                               0xCD,
                               current_region_cursor - new_current_region_cursor);

                current_region_cursor = new_current_region_cursor;
                return size;
            }

            auto const next_pos = pos + r->BufferSize();
            if (size >= pos && size < next_pos) {
                // The size we were given is not in the first (newest) region. We would need to deallocate
                // regions and would leave the arena using a smaller region as its first. For efficiency
                // reasons, this probably isn't what we want. So instead, we just trim what we can from
                // the newest region.

                if constexpr (RUNTIME_SAFETY_CHECKS_ON)
                    FillMemory(first->BufferData(), 0xCD, current_region_cursor);

                current_region_cursor = 0;

                usize total_used = next_pos;
                for (auto r2 = first->next; r2 != r; r2 = r2->next)
                    total_used += r2->BufferSize();
                return total_used;
            }
            pos = next_pos;
        }

        Panic("size is greater than total arena used");
        return 0;
    }

    usize TotalUsed() const {
        if (!first) return 0;
        usize result = current_region_cursor;
        for (auto r = first->next; r != nullptr; r = r->next)
            result += r->BufferSize();
        return result;
    }

    // Private.
    Region* CreateAndPrependRegionToList(usize size, usize previous_size) {
        auto const memory_region_size = Max(minimum_bytes_per_region, size, previous_size * 2);
        auto region_bytes =
            child_allocator.AllocBytesOversized(memory_region_size + Region::HeaderAllocSize(),
                                                k_max_alignment);

        auto new_region = CheckedPointerCast<Region*>(region_bytes.data);
        new_region->size = region_bytes.size;
        new_region->from_child_allocator = true;

        DoublyLinkedListPrepend(*this, new_region);

        current_region_cursor = 0;
        return first;
    }

    bool ContainsPointer(u8 const* p) const {
        for (auto r = first; r != nullptr; r = r->next)
            if (::ContainsPointer(r->BufferView(), p)) return true;
        return false;
    }

    usize minimum_bytes_per_region {};
    Region* first {}; // A.K.A. current.
    Region* last {};
    usize current_region_cursor {};
    Allocator& child_allocator;
};

// A bump allocator over a buffer that lives inside the object. Unlike an arena, it never asks another
// allocator for memory unless you give it a fallback. If there is no fallback allocator then there is no
// need to call Free(), and running out of space is a panic.
template <usize static_size>
struct FixedSizeAllocator : public Allocator {
    NON_COPYABLE_AND_MOVEABLE(FixedSizeAllocator);

    FixedSizeAllocator(Allocator* fallback_allocator) : fallback_allocator(fallback_allocator) {}

    Span<u8> DoAlloc(usize size, usize alignment) override {
        if (auto allocation = HandleBumpAllocation(StackView(), cursor, size, alignment)) return *allocation;
        if (fallback_allocator) return fallback_allocator->AllocBytesOversized(size, alignment);
        return {};
    }

    bool DoTryResizeInPlace(Span<u8> allocation, usize new_size) override {
        auto const stack = StackView();
        if (!ContainsPointer(stack, allocation.data))
            return fallback_allocator && fallback_allocator->TryResizeInPlace(allocation, new_size);
        if (new_size > allocation.size) return TryGrowingInPlace(stack, cursor, allocation, new_size);
        HandleBumpShrink(allocation, new_size, stack.data, cursor);
        return true;
    }

    void DoFree(Span<u8> allocation) override {
        auto const stack = StackView();
        if (ContainsPointer(stack, allocation.data))
            HandleBumpFree(allocation, stack.data, cursor);
        else if (fallback_allocator)
            fallback_allocator->Free(allocation);
    }

    Span<u8> UsedStackData() { return {stack_data, cursor}; }
    Span<u8> StackView() { return {stack_data, static_size}; }

    Allocator* fallback_allocator;
    usize cursor {};
    alignas(k_max_alignment) u8 stack_data[static_size];
};

template <usize static_size>
struct ArenaAllocatorWithInlineStorage : public ArenaAllocator {
    ArenaAllocatorWithInlineStorage(Allocator& fallback)
        : ArenaAllocator(fallback, Span<u8>(inline_storage, static_size)) {}
    // The regions would point into the moved-from object's inline storage.
    NON_COPYABLE_AND_MOVEABLE(ArenaAllocatorWithInlineStorage);
    alignas(k_max_alignment) u8 inline_storage[static_size];
};
