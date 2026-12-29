// Copyright 2018-2025 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "shared/descriptors/param_descriptors.hpp"

#include "effect.hpp"

struct BitCrushProcessor {
    // Recomputing the step count is a transcendental call, so it's cached here rather than redone every
    // sample. The quantiser has 2^(bit_depth - 1) steps per unit and always keeps zero as a level.
    void SetBitDepth(f32 bit_depth);

    // The quantiser of the legacy Bits parameter, reproduced exactly so that existing DAW automation sounds
    // identical: 2^bit_depth - 1 steps per unit, applied to the input shifted up by one.
    void SetLegacyBitDepth(f32 bit_depth);

    void SetSampleRate(f32 rate_hz, f32 host_sample_rate);

    // The timing of the legacy Sample Rate parameter, reproduced exactly so that existing DAW automation
    // sounds identical, quirks included: the hold length is a whole number of host samples, and the counter
    // wraps at the rate value rather than at the hold length.
    void SetLegacySampleRate(f32 rate_hz, f32 host_sample_rate);

    void Reset() {
        m_phase = 1.0f;
        m_legacy_pos = 0;
        m_held_sample = 0;
    }

    f32x2 BitCrush(f32x2 input) {
        if (ShouldResample()) m_held_sample = Quantise(input);
        return m_held_sample;
    }

  private:
    f32x2 Quantise(f32x2 input) const;

    bool ShouldResample();

    f32 m_phase = 1.0f;
    f32 m_phase_increment = 1.0f;
    s32 m_legacy_rate = 0;
    s32 m_legacy_step = 0;
    s32 m_legacy_pos = 0;
    f32x2 m_held_sample = 0;
    f32 m_bit_depth = 32.0f;
    f32 m_half_levels = 0.0f;
    f32 m_legacy_resolution = 0.0f;
};

class BitCrush final : public Effect {
  public:
    BitCrush() : Effect(EffectType::BitCrush) {}

  private:
    void ProcessChangesInternal(ProcessBlockChanges const& changes,
                                AudioProcessingContext const& context) override;

    EffectProcessResult
    ProcessBlock(Span<f32x2> frames, AudioProcessingContext const& context, void*) override;

    void ResetInternal() override {
        m_wet_dry.Reset();
        m_bit_crusher.Reset();
    }

    f32 m_rate_hz = 44100.0f;
    bool m_legacy_rate_overriding = false;
    f32 m_host_sample_rate_at_timing = 0.0f;
    BitCrushProcessor m_bit_crusher;
    EffectWetDryHelper m_wet_dry;
};
