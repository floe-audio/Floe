// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "base/foundation/foundation.hpp"

#include "gui/core/gui_fwd.hpp"

struct CompressorDisplayState {};

// Static curve of the compressor: how output level follows input level at the current Threshold, Ratio, Type
// and make-up gain, with a live marker at the current input level. Not interactive.
void DoCompressorDisplay(GuiState& g, Rect viewport_r, bool greyed_out);

// A level-in against level-out picture for a dynamics effect. Both axes are dB and share a range. The curve
// is unity plus offset_db up to the knee, then a straight line of the given slope.
struct LevelCurveDisplayOptions {
    String id_name;
    String tooltip;
    f32 min_db;
    f32 max_db;
    f32 grid_step_db;
    f32 knee_input_db;
    f32 offset_db;
    f32 slope_above_knee; // Output dB per input dB.
    bool knee_dot;
    Optional<f32> ceiling_line_db;
    f32 live_input_amp; // Marker on the curve at this input level; nothing is drawn if it's below the range.
    bool greyed_out;
};

void DoLevelCurveDisplay(GuiState& g, Rect viewport_r, LevelCurveDisplayOptions const& options);
