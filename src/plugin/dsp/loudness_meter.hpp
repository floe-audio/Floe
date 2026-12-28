// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "base/foundation/foundation.hpp"
#include "base/os/threading.hpp"

// EBU R128 (ITU-R BS.1770) momentary and short-term loudness of a stereo signal. Storage is fixed-size and
// inline: nothing here allocates.
class LufsMeter {
  public:
    // The EBU R128 absolute silence gate: values quieter than this (including true silence, which is -inf)
    // are clamped here.
    static constexpr f32 k_silence_floor_lufs = -70.0f;

    struct Snapshot {
        f32 momentary_lufs = k_silence_floor_lufs;
        f32 short_term_lufs = k_silence_floor_lufs;
    };

    // [main-thread, not while the audio thread is running]
    void PrepareToPlay(f32 sample_rate);

    // [audio-thread]
    void AddBuffer(Span<f32x2> frames);

    // Discards the accumulated loudness history, e.g. when resuming metering after it was paused: without
    // this, stale momentary/short-term values would otherwise be reported until enough new audio has been
    // processed to overwrite them.
    // [audio-thread]
    void Reset();

    // [audio-thread]
    void Zero() { m_snapshot.Store({}, StoreMemoryOrder::Relaxed); }

    // thread-safe
    Snapshot GetSnapshot() const { return m_snapshot.Load(LoadMemoryOrder::Relaxed); }

    // Energy is summed into blocks of this length. A new snapshot is published each time one completes, and
    // the loudness windows are whole numbers of them.
    static constexpr u32 k_block_ms = 50;
    static constexpr u32 k_momentary_window_blocks = 400 / k_block_ms;
    static constexpr u32 k_short_term_window_blocks = 3000 / k_block_ms;

  private:
    static constexpr u32 k_num_channels = 2;
    static constexpr u32 k_num_weighting_stages = 2; // high-shelf, then high-pass

    struct BiquadCoefficients {
        f64 b0, b1, b2, a1, a2;
    };

    struct BiquadState {
        f64 z1, z2;
    };

    static Array<BiquadCoefficients, k_num_weighting_stages> KWeightingCoefficients(f64 sample_rate);
    void CompleteBlock();

    f32 m_sample_rate = 0;
    u32 m_frames_per_block = 0;
    Array<BiquadCoefficients, k_num_weighting_stages> m_weighting_coefficients {};

    Array<Array<BiquadState, k_num_weighting_stages>, k_num_channels> m_weighting_states {};
    f64 m_block_energy = 0;
    u32 m_frames_in_block = 0;
    // Ring buffer. Each is the sum over all channels of the squared K-weighted samples in a block.
    Array<f64, k_short_term_window_blocks> m_block_energies {};
    u32 m_next_block_index = 0;

    Atomic<Snapshot> m_snapshot {};
};
