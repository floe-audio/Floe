// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "base/foundation/container/array.hpp"
#include "base/foundation/container/span.hpp"
#include "base/foundation/universal_defs.hpp"
#include "base/foundation/utils/memory.hpp"
#include "base/foundation/utils/string.hpp"

// A string in a fixed amount of inline storage. Every function that writes to one says in its name what
// happens when there isn't enough space:
// - 'Truncating': whatever doesn't fit is dropped, never cutting a UTF-8 character in half.
// - 'Try': returns false and leaves dest as it was.
// - neither: it's a bug for it not to fit.
template <usize k_capacity>
struct BoundedString {
    using ValueType = char;

    constexpr BoundedString() = default;

    template <usize k_literal_size>
    requires(k_literal_size - 1 <= k_capacity)
    consteval BoundedString(char const (&literal)[k_literal_size]) : data {}
                                                                   , size {k_literal_size - 1} {
        __builtin_memcpy(data.data, literal, size);
    }

    // str must fit.
    explicit constexpr BoundedString(String str) { WriteAdvance(size, Span<char> {data}, str); }

    DEFINE_BASIC_ARRAY_METHODS(char const, data.data, size, const)
    DEFINE_BASIC_ARRAY_METHODS(char, data.data, size, )

    static constexpr usize Capacity() { return k_capacity; }

    constexpr String Items() const { return {data.data, size}; }
    constexpr operator String() const { return Items(); }

    constexpr bool operator==(BoundedString const& other) const { return Items() == other.Items(); }
    constexpr bool operator==(String other) const { return Items() == other; }

    Array<char, k_capacity> data;
    usize size {};
};

// When a write is cut short, the cut is moved back so that it doesn't land inside a UTF-8 character.
template <usize k_capacity>
PUBLIC constexpr void DropPartialUtf8CharacterAtEnd(BoundedString<k_capacity>& str) {
    if (str.size) str.size = FindUtf8TruncationPoint(str.Items(), str.size);
}

// Whatever doesn't fit in dest is dropped.
template <usize k_capacity>
PUBLIC constexpr void WriteAdvanceTruncating(BoundedString<k_capacity>& dest, String src) {
    auto const is_truncated = src.size > k_capacity - dest.size;
    WriteAdvanceTruncating(dest.size, dest.data, src);
    if (is_truncated) DropPartialUtf8CharacterAtEnd(dest);
}

// Replaces the contents of dest. Whatever doesn't fit is dropped.
template <usize k_capacity>
PUBLIC constexpr void AssignTruncating(BoundedString<k_capacity>& dest, String src) {
    dest.size = 0;
    WriteAdvanceTruncating(dest, src);
}

// Returns false, leaving dest as it was, if src doesn't fit.
template <usize k_capacity>
[[nodiscard]] PUBLIC constexpr bool TryWriteAdvance(BoundedString<k_capacity>& dest, String src) {
    if (src.size > k_capacity - dest.size) return false;
    WriteAdvance(dest.size, Span<char> {dest.data}, src);
    return true;
}

// Replaces the contents of dest. Returns false, leaving dest as it was, if src doesn't fit.
template <usize k_capacity>
[[nodiscard]] PUBLIC constexpr bool TryAssign(BoundedString<k_capacity>& dest, String src) {
    if (src.size > k_capacity) return false;
    dest.size = 0;
    WriteAdvance(dest.size, Span<char> {dest.data}, src);
    return true;
}

// src must fit.
template <usize k_capacity>
PUBLIC constexpr void WriteAdvance(BoundedString<k_capacity>& dest, String src) {
    ASSERT(src.size <= k_capacity - dest.size);
    WriteAdvance(dest.size, Span<char> {dest.data}, src);
}

// Replaces the contents of dest. src must fit.
template <usize k_capacity>
PUBLIC constexpr void Assign(BoundedString<k_capacity>& dest, String src) {
    ASSERT(src.size <= k_capacity);
    dest.size = 0;
    WriteAdvance(dest.size, Span<char> {dest.data}, src);
}
