// Copyright 2025-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "base/foundation/foundation.hpp"

#include "shared/descriptors/param_descriptors.hpp"

constexpr u32 k_max_macro_destinations = 6;
constexpr u32 k_max_macro_name_length = 20;
constexpr u32 k_num_macros = 16;
// These are always shown. Later macros only appear once they control something.
constexpr u32 k_num_always_shown_macros = 4;

struct MacroDestination {
    constexpr bool operator==(MacroDestination const& other) const = default;
    f32 ProjectedValue() const {
        // It feels more useful to have more granularity with smaller values so we use a cubic projection.
        return Copysign(value * value, value);
    }
    static f32 ValueFromProjected(f32 projected) { return Copysign(Sqrt(Abs(projected)), projected); }
    Optional<ParamIndex> param_index {}; // nullopt if this is unused.
    f32 value = 0; // Bidirectional percentage from -1 to 1.
};

// Null-terminated array: all active destinations are packed at the beginning, followed by nullopt entries.
// We don't use a standard dynamic array with a size because it's trickier to transfer that via atomics:
// there's 2 separate bits of data: element and size.
struct MacroDestinationList {
    constexpr bool operator==(MacroDestinationList const& other) const = default;

    usize Size() const {
        for (auto const [i, d] : Enumerate(items))
            if (!d.param_index) return i;
        return k_max_macro_destinations;
    }

    Optional<usize> Append(MacroDestination const& d) {
        ASSERT(d.param_index);
        auto const i = Size();
        if (i >= k_max_macro_destinations) return k_nullopt;
        items[i] = d;
        return i;
    }

    void RemoveAt(usize index) {
        ASSERT(items[index].param_index);
        // Shift everything after index down by one to keep array packed.
        for (usize i = index; i < k_max_macro_destinations - 1; i++) {
            items[i] = items[i + 1];
            if (!items[i + 1].param_index) break;
        }
        items[k_max_macro_destinations - 1] = {};
    }

    Array<MacroDestination, k_max_macro_destinations> items;
};

using MacroName = BoundedString<k_max_macro_name_length>;
using MacroNames = Array<MacroName, k_num_macros>;

constexpr auto DefaultMacroNames() {
    static auto const reuslt = ArrayT<MacroName>({
        "Macro 1",
        "Macro 2",
        "Macro 3",
        "Macro 4",
        "Macro 5",
        "Macro 6",
        "Macro 7",
        "Macro 8",
        "Macro 9",
        "Macro 10",
        "Macro 11",
        "Macro 12",
        "Macro 13",
        "Macro 14",
        "Macro 15",
        "Macro 16",
    });
    static_assert(reuslt.size == k_num_macros);
    return reuslt;
}

using MacroDestinations = Array<MacroDestinationList, k_num_macros>;

constexpr auto k_macro_params = Array {
    ParamIndex::Macro1,
    ParamIndex::Macro2,
    ParamIndex::Macro3,
    ParamIndex::Macro4,
    ParamIndex::Macro5,
    ParamIndex::Macro6,
    ParamIndex::Macro7,
    ParamIndex::Macro8,
    ParamIndex::Macro9,
    ParamIndex::Macro10,
    ParamIndex::Macro11,
    ParamIndex::Macro12,
    ParamIndex::Macro13,
    ParamIndex::Macro14,
    ParamIndex::Macro15,
    ParamIndex::Macro16,
};

static_assert(k_macro_params.size == k_num_macros);

// Treats the macro as if it were at the given value, without changing the macro's parameter.
struct MacroPositionOverride {
    bool operator==(MacroPositionOverride const&) const = default;
    u8 macro_index;
    f32 value;
};

f32 AdjustedLinearValue(Span<f32 const> param_values,
                        MacroDestinations const& macros,
                        f32 linear_value,
                        ParamIndex param_index,
                        Optional<MacroPositionOverride> position_override = {});

// The destination's parameter value (linear, unclamped) with its macro at 0% and 100%, and every other macro
// at its current position.
struct MacroDestinationRange {
    f32 at_0;
    f32 at_100;
};

MacroDestinationRange UnclampedMacroDestinationRange(Span<f32 const> param_values,
                                                     MacroDestinations const& macros,
                                                     u8 macro_index,
                                                     u8 destination_index);

enum class MacroRangeEnd : u8 { At0, At100 };

struct MacroRangeEdit {
    MacroRangeEnd end;
    f32 target_linear_value;
    // Move the macro so that the parameter keeps the value it currently has.
    bool keep_current_value;
};

struct MacroRangeEditResult {
    f32 base_linear_value;
    f32 destination_value;
    Optional<f32> macro_value;
};

// Moves one end of a destination's range while the other end stays put, as far as the base parameter range
// and destination amount allow.
MacroRangeEditResult EditMacroDestinationRange(Span<f32 const> param_values,
                                               MacroDestinations const& macros,
                                               u8 macro_index,
                                               u8 destination_index,
                                               MacroRangeEdit const& edit);
