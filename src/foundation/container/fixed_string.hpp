// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "foundation/container/array.hpp"
#include "foundation/container/span.hpp"
#include "foundation/universal_defs.hpp"
#include "foundation/utils/memory.hpp"

template <usize k_capacity>
struct FixedString {
    String Items() const { return {data.data, size}; }

    Array<char, k_capacity> data;
    usize size {};
};

// Whatever doesn't fit in dest is dropped.
template <usize k_capacity>
PUBLIC constexpr void WriteFittingAndIncrement(FixedString<k_capacity>& dest, String src) {
    WriteFittingAndIncrement(dest.size, dest.data, src);
}

// Replaces the contents of dest. Whatever doesn't fit is dropped.
template <usize k_capacity>
PUBLIC constexpr void AssignFitting(FixedString<k_capacity>& dest, String src) {
    AssignFitting(dest.size, dest.data, src);
}
