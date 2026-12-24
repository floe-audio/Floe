// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "base/foundation/foundation.hpp"

#include "shared/descriptors/param_descriptors.hpp"

#include "gui/core/gui_fwd.hpp"

struct DelayDisplayState {
    // Enough for the densest pattern the time window can hold, so a row of repeats is never cut short.
    static constexpr u32 k_max_repeats_per_chain = 1024;

    enum class Channel : u8 { Left, Right };

    struct Inputs {
        param_values::DelayMode mode;
        f32 time_l_seconds;
        f32 time_r_seconds;
        f32 feedback01;
        bool operator==(Inputs const&) const = default;
    };

    struct Repeat {
        f32 seconds;
        f32 level01;
        Channel channel;
    };

    // The repeats are only recomputed when the inputs change.
    bool valid = false;
    Inputs inputs {};
    f32 window_seconds {};
    BoundedArray<Repeat, k_max_repeats_per_chain * 2> repeats {};
};

// Picture of the delay repeats over time for the left and right channels, after a single centred hit.
// Derived from the delay DSP's routing for each mode rather than rendered audio. The handle on one of the
// repeats drags the delay times left/right and Feedback up/down.
void DoDelayDisplay(GuiState& g, Rect viewport_r, bool greyed_out);
