// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "base/foundation/container/span.hpp"
#include "base/foundation/memory/allocators.hpp"
#include "base/foundation/universal_defs.hpp"

#include "contiguous.hpp"

// Items in a single allocation that is exactly their size, freed when it goes out of scope. It's replaced
// whole rather than grown: use an array list for something that's built up or that reuses its buffer.
//
// AllocatorSource is any type with a static Instance() function that returns an Allocator&.
template <typename Type, typename AllocatorSource>
requires(!Const<Type> && TriviallyCopyable<Type>)
struct OwnedSpan {
    NON_COPYABLE(OwnedSpan);
    DEFINE_CONTIGUOUS_CONTAINER_METHODS(Type, data, size)

    using ValueType = Type;

    constexpr OwnedSpan() = default;

    constexpr OwnedSpan(OwnedSpan&& other) : items(other.items) { other.items = {}; }

    constexpr OwnedSpan& operator=(OwnedSpan&& other) {
        if (this == &other) return *this;
        Free();
        items = other.items;
        other.items = {};
        return *this;
    }

    constexpr ~OwnedSpan() { Free(); }

    static constexpr OwnedSpan Clone(Span<Type const> source) {
        OwnedSpan result {};
        if (source.size) result.items = AllocatorSource::Instance().Clone(source);
        return result;
    }

    // Takes ownership of an allocation made with the AllocatorSource. Every item of it is in use.
    static constexpr OwnedSpan FromOwnedAllocation(Span<Type> allocation) {
        OwnedSpan result {};
        result.items = allocation;
        return result;
    }

    constexpr void Free() {
        if (size) AllocatorSource::Instance().Free(items.ToByteSpan());
        items = {};
    }

    union {
        Span<Type> items {};
        struct {
            Type* data;
            usize size;
        };
    };
};
