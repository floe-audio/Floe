// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "dsp/filters.hpp"
#include "dsp/stereo_widen.hpp"
#include "effect.hpp"

struct StereoWiden final : public Effect {
    StereoWiden() : Effect(EffectType::StereoWiden) {}

    void ProcessChangesInternal(ProcessBlockChanges const& changes,
                                AudioProcessingContext const& context) override;

    EffectProcessResult
    ProcessBlock(Span<f32x2> frames, AudioProcessingContext const& context, void*) override;

    void ResetInternal() override;

    f32 width_param {};
    param_values::StereoWidenMode mode = param_values::StereoWidenMode::Balanced;
    f32 bass_mono_hz = 120;
    OnePoleLowPassFilter<f32> width_smoother {};

    f32 sample_rate_at_coeffs = 0;
    rbj_filter::Coeffs lp_coeffs {};
    rbj_filter::Coeffs hp_coeffs {};
    Array<rbj_filter::StereoData, 2> lp_data {};
    Array<rbj_filter::StereoData, 2> hp_data {};
};
