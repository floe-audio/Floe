// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "base/foundation/foundation.hpp"

#include "dsp/limiter.hpp"
#include "effect.hpp"

// The limiter's output lags its input by a short lookahead delay, so this doesn't use the base class's
// ProcessBlockByFrame helper:
// - Mix is blended inside LimiterDsp against the delayed dry signal (blending against the undelayed
//   input would comb-filter), so the base class's mix_param is left at 1 and bypass_mix tracks only
//   the on/off state.
// - The on/off transition is crossfaded in both directions against the undelayed input. There's an
//   unavoidable time-shift at the moment the delay line enters or leaves the signal path; spreading it
//   over the 10ms crossfade is far less audible than the hard cut you'd get from switching instantly.
// - Once fully bypassed the DSP is reset so the delay line and meters don't hold stale audio that would
//   otherwise replay when the effect is next enabled.
class Limiter final : public Effect {
  public:
    Limiter() : Effect(EffectType::Limiter) {}

    void PrepareToPlay(AudioProcessingContext const& context) override {
        limiter_dsp.PrepareToPlay(context.sample_rate);
    }

    void ResetInternal() override { limiter_dsp.Reset(); }

    void ProcessChangesInternal(ProcessBlockChanges const& changes, AudioProcessingContext const&) override;

    EffectProcessResult
    ProcessBlock(Span<f32x2> io_frames, AudioProcessingContext const& context, void*) override;

    LimiterDsp limiter_dsp {};
};
