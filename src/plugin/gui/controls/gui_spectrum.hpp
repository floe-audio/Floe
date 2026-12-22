// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "base/foundation/foundation.hpp"
#include "base/os/misc.hpp"

#include "shared/descriptors/param_descriptors.hpp"

#include "dsp/spectrum_tap.hpp"
#include "gui/core/gui_fwd.hpp"

struct RealFft;

constexpr u32 k_max_spectrum_fft_size = 8192;
constexpr usize k_spectrum_points = 160;

struct SpectrumDisplayState {
    Array<f32, k_spectrum_points> target_db {};
    Array<f32, k_spectrum_points> smoothed_db {};
    u32 last_write_index {};
    TimePoint last_audio_time {};
    TimePoint last_update_time {};
};

struct EqSpectrumDisplayState {
    SpectrumDisplayState pre {};
    SpectrumDisplayState post {};
};

struct SpectrumAnalyser {
    NON_COPYABLE(SpectrumAnalyser);
    SpectrumAnalyser() = default;
    ~SpectrumAnalyser();

    // The range of FFT bins that a point on the graph covers.
    struct PointBins {
        f32 first;
        f32 centre;
        f32 last;
    };

    // Everything here depends only on the sample rate.
    f32 sample_rate {};
    RealFft* fft {};
    u32 fft_size {};
    Array<f32, k_max_spectrum_fft_size> window {};
    Array<PointBins, k_spectrum_points> point_bins {};
    Array<f32, k_spectrum_points> point_tilt_db {};
};

// Draws the live spectrum after the EQ, with the spectrum before it as a faint line behind. Animates for as
// long as there's something to show. freq_param_info defines the X-axis, as with filter_graph_draw.
void DoEqSpectrum(GuiState& g,
                  EqSpectrumDisplayState& state,
                  EqSpectrumTaps& taps,
                  Rect viewport_r,
                  ParamDescriptor const& freq_param_info,
                  bool greyed_out);
