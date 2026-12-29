// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "dsp/audio_processing_context.hpp"
#include "dsp/distortion.hpp"
#include "effect.hpp"

struct Distortion final : public Effect {
    Distortion() : Effect(EffectType::Distortion) {}

    void ProcessChangesInternal(ProcessBlockChanges const& changes, AudioProcessingContext const&) override;

    // The oversampled wet path lags the input, so this doesn't use the base class's ProcessBlockByFrame
    // helper:
    // - Mix is blended here against the delayed dry signal (blending against the undelayed input would
    //   comb-filter), so the base class's mix_param is left at 1 and bypass_mix tracks only the on/off state.
    // - The on/off transition is crossfaded against the undelayed input. The delay entering or leaving the
    //   signal path is an unavoidable time-shift; spreading it over the 10ms crossfade is far less audible
    //   than the hard cut you'd get from switching instantly.
    // - Once fully bypassed the DSP is reset so the delay lines don't hold stale audio that would otherwise
    //   replay when the effect is next enabled.
    EffectProcessResult
    ProcessBlock(Span<f32x2> frames, AudioProcessingContext const& context, void*) override;

    void ResetInternal() override;

    void PrepareToPlay(AudioProcessingContext const& context) override {
        for (auto& dsp : dsps)
            dsp.SetSampleRate(context.sample_rate);
    }

    // Returns the input delayed by the wet path's latency so it lines up with Process()'s output.
    f32x2 DelayDry(f32x2 input);

    static constexpr u32 k_dry_delay_size = NextPowerOf2(DistortionDsp::k_latency_base_samples + 1);
    static constexpr u32 k_dry_delay_mask = k_dry_delay_size - 1;

    f32 amount {};
    f32 punish {};
    f32 output_gain = 1;
    f32 mix = 1;
    bool auto_gain_param = true;
    f32 auto_gain = 1;
    OnePoleLowPassFilter<f32> amount_smoother {};
    OnePoleLowPassFilter<f32> punish_smoother {};
    OnePoleLowPassFilter<f32> auto_gain_smoother {};
    OnePoleLowPassFilter<f32> output_gain_smoother {};
    OnePoleLowPassFilter<f32> mix_smoother {};
    OnePoleLowPassFilter<f32> type_fade_smoother {};
    Array<DistortionDsp, 2> dsps {};
    u32 active_dsp_index = 0;
    Array<f32x2, k_dry_delay_size> dry_delay {};
    u32 dry_delay_pos = 0;
};
