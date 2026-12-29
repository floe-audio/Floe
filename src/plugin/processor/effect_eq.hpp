// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "base/diagnostics/tracy_wrapped.hpp"
#include "base/foundation/foundation.hpp"

#include "dsp/eq_bands.hpp"
#include "dsp/spectrum_tap.hpp"
#include "effect.hpp"

class Eq final : public Effect {
  public:
    Eq() : Effect(EffectType::Eq) { eq_bands.SetOn(true); }

    void ResetInternal() override { eq_bands.Reset(); }

    void ProcessChangesInternal(ProcessBlockChanges const& changes,
                                AudioProcessingContext const& context) override;

    EffectProcessResult
    ProcessBlock(Span<f32x2> io_frames, AudioProcessingContext const& context, void*) override;

    EqBands eq_bands {};
    EqSpectrumTaps spectrum_taps {};
};
