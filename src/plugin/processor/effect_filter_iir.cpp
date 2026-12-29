// Copyright 2018-2025 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "effect_filter_iir.hpp"

void FilterEffect::ProcessChangesInternal(ProcessBlockChanges const& changes, AudioProcessingContext const&) {
    bool set_params = false;
    if (auto p = changes.changed_params.ProjectedValueLegacyAware(ParamIndex::FilterCutoff)) {
        m_filter_params.fc = *p;
        set_params = true;
    }
    if (auto p = changes.changed_params.LinearValueLegacyAware(ParamIndex::FilterResonance)) {
        m_filter_params.q = rbj_filter::EffectFilterResonanceToQ(*p);
        set_params = true;
    }
    if (auto p = changes.changed_params.ProjectedValueLegacyAware(ParamIndex::FilterGain)) {
        // IMPORTANT: for now we assume everyone using the peak_gain are running a 2-stage filter and
        // therefore we need half the dB.
        m_filter_params.peak_gain = *p / 2;
        set_params = true;
    }
    if (auto p = changes.changed_params.IntValueLegacyAware<param_values::EffectFilterType>(
            ParamIndex::FilterType)) {
        m_filter_params.type = EffectFilterTypeToRbjType(*p);
        m_num_stages = EffectFilterStageCount(*p);
        set_params = true;
    }

    if (set_params) m_smoothed_coeffs.Set(m_filter_params);

    if (auto p = changes.changed_params.ProjectedValue(ParamIndex::FilterMix)) mix_param = *p;
}

EffectProcessResult
FilterEffect::ProcessBlock(Span<f32x2> frames, AudioProcessingContext const& context, void*) {
    if (!ShouldProcessBlock()) return EffectProcessResult::Done;

    for (auto& frame : frames) {
        auto const [coeffs, filter_mix] = m_smoothed_coeffs.Value();
        f32x2 out = frame * filter_mix;
        out = Process(m_filter1, coeffs, out);
        if (m_num_stages == 2) out = Process(m_filter2, coeffs, out);
        frame = ApplyBypassCrossfade(context, out, frame);
    }

    return IsSilent() ? EffectProcessResult::Done : EffectProcessResult::ProcessingTail;
}
