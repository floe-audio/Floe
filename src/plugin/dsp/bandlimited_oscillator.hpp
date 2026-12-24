// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "base/foundation/foundation.hpp"

// Saw, square and triangle oscillators that are free of audible aliasing.
//
// The naive (trivially computed) waveform is written out a fixed number of frames late, and every corner
// it has is replaced by a band-limited one: a correction that is the difference between a
// windowed-sinc-filtered corner and the naive corner, placed with sub-sample accuracy (BLEP for the jumps
// of saw and square, BLAMP for the slope changes of triangle). The corrections are read from tables built
// by EnsureTablesBuilt().
//
// Cost is a few operations per frame plus k_num_taps additions per corner, of which there are 1 or 2 per
// cycle.
namespace bandlimited_osc {

// The correction reaches this many frames either side of a corner, so the output is this many frames late.
constexpr u32 k_latency_frames = 16;
constexpr u32 k_num_taps = k_latency_frames * 2;

enum class Shape : u8 { Saw, Square, Triangle };

struct State {
    // Saw: turns since the last jump. Square and triangle: half-turns since the last corner.
    f64 phase;
    // Square and triangle: the sign of the current half of the cycle.
    f32 polarity;
    // Corrections already made to frames that haven't been rendered yet.
    alignas(16) Array<f32, k_num_taps> pending;
};

// Every shape starts at a zero crossing, rising.
constexpr State InitialState(Shape shape) {
    switch (shape) {
        case Shape::Saw: return {.phase = 0.5, .polarity = 1, .pending = {}};
        case Shape::Square: return {.phase = 0, .polarity = 1, .pending = {}};
        case Shape::Triangle: return {.phase = 0.5, .polarity = 1, .pending = {}};
    }
    return {};
}

// Not real-time safe the first time it's called. Must have returned before Render() is used.
void EnsureTablesBuilt();

// Writes a waveform with a peak of roughly 1 (band-limiting overshoots a little). Each frame advances the
// phase by its own turns_per_frame, which is treated as no more than half a turn.
void Render(State& state, Shape shape, Span<f64 const> turns_per_frame, Span<f32> out);

} // namespace bandlimited_osc
