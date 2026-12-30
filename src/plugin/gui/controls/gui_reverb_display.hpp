// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "base/foundation/foundation.hpp"

#include "gui/core/gui_fwd.hpp"

struct ReverbDisplayState {
    static constexpr u32 k_tail_points = 160;

    struct Inputs {
        f32 decay_seconds;
        f32 predelay_seconds;
        f32 size01;
        bool operator==(Inputs const&) const = default;
    };

    struct TailPoint {
        f32 time_axis01;
        f32 height01;
    };

    // The tail is only recomputed when the inputs change.
    bool valid = false;
    Inputs inputs {};
    Array<TailPoint, k_tail_points> tail {};
};

// Picture of the reverb over time: the dry hit, the predelay gap and the decaying tail. Derived from the
// reverb's real timings rather than rendered audio: Decay sets where the tail dies away, Predelay the gap,
// Size how long the tail takes to build up. A handle at the peak of the tail
// drags Size and one at the end of the tail drags Decay.
void DoReverbDisplay(GuiState& g, Rect viewport_r, bool greyed_out);
