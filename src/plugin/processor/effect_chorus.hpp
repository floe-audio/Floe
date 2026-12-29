// Copyright 2018-2025 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

// This effect will be replaced by something much better sounding. We will keep this around though so old
// presets still sound the same. It deserves to be buried away in some 'legacy' folder.

#pragma once
#include "base/foundation/foundation.hpp"
#include "base/os/misc.hpp"

#include "shared/descriptors/param_descriptors.hpp"

#include "dsp/filters.hpp"
#include "dsp/lfo.hpp"
#include "effect.hpp"

struct ChorusProcessor {
    ChorusProcessor() { chorus_lfo.SetWaveform(LFO::Waveform::Sine); }

    ~ChorusProcessor() {
        if (delay_line.buffer.size) PageAllocator::Instance().Free(delay_line.buffer.ToByteSpan());
    }

    // rate_hz sounds good from 0.001 to 10
    void SetRate(f32 sample_rate, f32 rate_hz) { chorus_lfo.SetRate(sample_rate, rate_hz); }

    void SetDelayTime(f32 sample_rate, f32 new_delay_time_ms);

    f32x2 Process(f32x2 in,
                  f32 depth01,
                  rbj_filter::Coeffs const& lowpass_coeffs,
                  rbj_filter::Coeffs const& highpass_coeffs);

    void SetPhase(u32 val) { chorus_lfo.phase = val; }

    void Reset();

    f32x2 z1 {};
    LFO chorus_lfo {};
    rbj_filter::StereoData highpass {}, lowpass {};

    struct {
        f32x2* current;
        f32 size_float;
        Span<f32x2> buffer {};
    } delay_line;
};

class Chorus final : public Effect {
  public:
    Chorus() : Effect(EffectType::Chorus) {}

  private:
    void PrepareToPlay(AudioProcessingContext const& context) override;

    void ProcessChangesInternal(ProcessBlockChanges const& changes,
                                AudioProcessingContext const& context) override;

    EffectProcessResult
    ProcessBlock(Span<f32x2> frames, AudioProcessingContext const& context, void*) override;

    void ResetInternal() override;

    enum class ChorusIndexes : u8 { First, Second, Count };

    rbj_filter::Coeffs m_lowpass_filter_coeffs {};
    rbj_filter::SmoothedCoefficients m_highpass_filter_coeffs {};

    f32 m_depth_01 {};
    OnePoleLowPassFilter<f32> m_depth_01_smoother {};
    EffectWetDryHelper m_wet_dry;
    Array<ChorusProcessor, ToInt(ChorusIndexes::Count)> m_c;
};
