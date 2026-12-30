// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "base/foundation/foundation.hpp"

// Brings a musical pitch out of any sound by passing it through narrow band-pass filters tuned to a note
// and its harmonics.
//
// Each harmonic has a filter for the left channel and one for the right, which can be tuned slightly apart
// and drift slowly. How much of a sound falls inside such narrow bands varies enormously: almost all of a
// note that's already at the pitch, almost none of noise. So the filtered signal is continuously scaled to
// carry the same energy as the unfiltered one.
namespace resonator {

constexpr u32 k_num_harmonics = 8;
// 2 harmonics, each with a left and a right filter: {a left, a right, b left, b right}.
constexpr u32 k_num_filter_groups = k_num_harmonics / 2;
constexpr u32 k_control_interval_frames = 32;

struct Params {
    bool on;
    f32 mix_01;
    f32 focus_01;
    f32 harmonics_01;
    f32 detune_01;
};

struct CoefficientInputs {
    bool operator==(CoefficientInputs const&) const = default;
    f32 midi_note;
    f32 sample_rate;
    f32 focus_01;
    f32 harmonics_01;
    f32 detune_01;
};

struct State {
    Array<f32x4, k_num_filter_groups> integrator_1;
    Array<f32x4, k_num_filter_groups> integrator_2;

    Array<f32x4, k_num_filter_groups> a1;
    Array<f32x4, k_num_filter_groups> a2;
    Array<f32x4, k_num_filter_groups> a3;
    Array<f32x4, k_num_filter_groups> output_gain;
    CoefficientInputs coefficient_inputs;
    u8 num_active_groups;

    Array<f32x4, k_num_filter_groups> drift_phase;
    Array<f32x4, k_num_filter_groups> drift_hz;

    bool is_running;
    u8 frames_until_control_update;

    // Energy matching.
    f32 interval_dry_energy;
    f32 interval_wet_energy;
    f32 dry_energy_slowed_to_filter_rise;
    f32 dry_energy_slowing_coeff;
    f32 dry_energy;
    f32 wet_energy;
    f32 makeup_gain;
    f32 makeup_gain_target;
    bool makeup_gain_is_set;

    f32x2 dry_wet_gains;

    f32 interval_wet_peak;
    f32 wet_peak;
};

// Call when a note starts. The seed decides how the note's filters drift.
void Start(State& state, Params const& params, u64 seed);

struct ProcessArgs {
    Span<f32x2> frames; // Processed in place.
    Params const& params;
    f32 sample_rate;
    f32 midi_note; // Fractional. The pitch of the first harmonic.
};

void Process(State& state, ProcessArgs const& args);

// True once there's nothing left ringing, so that a note can end without cutting anything off.
bool IsSilent(State const& state);

// The gain of the filter for one harmonic, relative to the first.
f32 HarmonicGain(f32 harmonics_01, u32 harmonic_number);

// Width of each filter's pass band, between its -3 dB points.
f32 BandwidthCents(f32 focus_01);

// How far apart the left and right filters of a harmonic are tuned.
f32 StereoDetuneCents(f32 detune_01);

// For drawing: roughly how much of a sound at a frequency gets through for a note. Level matching depends
// on the sound, so the gain it gives the filters is passed in. Detune isn't shown.
struct ResponseArgs {
    Params const& params;
    f32 midi_note;
    f32 sample_rate;
    f32 makeup_gain_db;
};
f32 ResponseDb(ResponseArgs const& args, f32 hz);

} // namespace resonator
