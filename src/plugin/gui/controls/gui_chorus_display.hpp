// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "base/foundation/foundation.hpp"

#include "dsp/lfo.hpp"
#include "gui/core/gui_fwd.hpp"

struct ChorusDisplayState {
    static constexpr u32 k_curve_points = 256;

    // The LFO sweep across the display is only recomputed when the rate changes.
    bool valid = false;
    f32 rate_hz = 0;
    LFO lfo {};
    Array<f32, k_curve_points> lfo_values {};
};

// Picture of the chorus voices drifting around the dry signal at the current Rate and Depth. An XY pad:
// left/right edits Rate, up/down edits Depth.
void DoChorusDisplay(GuiState& g, Rect viewport_r, bool greyed_out);
