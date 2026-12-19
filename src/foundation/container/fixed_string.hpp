// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "foundation/container/array.hpp"
#include "foundation/container/span.hpp"
#include "foundation/universal_defs.hpp"
#include "foundation/utils/memory.hpp"
#include "foundation/utils/string.hpp"

template <usize k_capacity>
struct FixedString {
    String Items() const { return {data.data, size}; }

    Array<char, k_capacity> data;
    usize size {};
};

// When a write is cut short, the cut is moved back so that it doesn't land inside a UTF-8 character.
template <usize k_capacity>
PUBLIC constexpr void DropPartialUtf8CharacterAtEnd(FixedString<k_capacity>& str) {
    if (str.size) str.size = FindUtf8TruncationPoint(str.Items(), str.size);
}

// Whatever doesn't fit in dest is dropped.
template <usize k_capacity>
PUBLIC constexpr void WriteFittingAndIncrement(FixedString<k_capacity>& dest, String src) {
    auto const is_truncated = src.size > k_capacity - dest.size;
    WriteFittingAndIncrement(dest.size, dest.data, src);
    if (is_truncated) DropPartialUtf8CharacterAtEnd(dest);
}

// Replaces the contents of dest. Whatever doesn't fit is dropped.
template <usize k_capacity>
PUBLIC constexpr void AssignFitting(FixedString<k_capacity>& dest, String src) {
    dest.size = 0;
    WriteFittingAndIncrement(dest, src);
}
