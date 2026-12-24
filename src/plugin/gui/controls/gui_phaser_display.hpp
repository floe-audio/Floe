// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "base/foundation/foundation.hpp"

#include "gui/core/gui_fwd.hpp"

struct PhaserDisplayState {
    static constexpr u32 k_curve_points = 200;

    enum class SweepPosition : u8 { Centre, Lowest, Highest, Count };

    struct Inputs {
        f32 centre_semitones;
        f32 mod_depth_semitones;
        f32 feedback01;
        f32 blend;
        bool operator==(Inputs const&) const = default;
    };

    // The responses are only recomputed when the inputs change.
    bool valid = false;
    Inputs inputs {};
    Array<Array<f32, k_curve_points>, ToInt(SweepPosition::Count)> magnitude_db {};
};

// Picture of the phaser notches and the range they sweep over. The handle drags the centre frequency
// left/right and Feedback up/down; the wheel changes Mod Depth.
void DoPhaserDisplay(GuiState& g, Rect viewport_r, bool greyed_out);
