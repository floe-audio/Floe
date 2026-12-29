// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "effect_limiter.hpp"

void Limiter::ProcessChangesInternal(ProcessBlockChanges const& changes, AudioProcessingContext const&) {
    limiter_dsp.OnParamChange({
        .gain_db = changes.changed_params.ProjectedValue(ParamIndex::LimiterGain),
        .ceiling_db = changes.changed_params.ProjectedValue(ParamIndex::LimiterCeiling),
        .mix_01 = changes.changed_params.ProjectedValue(ParamIndex::LimiterMix),
    });
}

EffectProcessResult
Limiter::ProcessBlock(Span<f32x2> io_frames, AudioProcessingContext const& context, void*) {
    auto const starting_from_reset = is_reset;
    if (!ShouldProcessBlock()) {
        Reset();
        return EffectProcessResult::Done;
    }
    if (starting_from_reset) bypass_smoother.prev_output = 0;

    limiter_dsp.input_peak_meter.AddBuffer(io_frames);

    f32x2 wet[k_block_size_max];
    for (auto const frame_index : Range((u32)io_frames.size)) {
        auto const processed = limiter_dsp.Process(io_frames[frame_index]);
        wet[frame_index] = limiter_dsp.CurrentWet();
        io_frames[frame_index] = ApplyBypassCrossfade(context, processed, io_frames[frame_index]);
    }
    // Meter the fully-limited signal rather than io_frames: io_frames is diluted by the Mix knob,
    // which would otherwise make the output meter (and its ceiling marker) misleading below 100% mix.
    limiter_dsp.output_peak_meter.AddBuffer({wet, io_frames.size});
    limiter_dsp.PublishGuiStats((u32)io_frames.size);

    // Keep being called while the delay line still holds audio, so it flushes through rather than
    // sitting there until the next note starts.
    return limiter_dsp.HasPendingAudio() ? EffectProcessResult::ProcessingTail : EffectProcessResult::Done;
}
