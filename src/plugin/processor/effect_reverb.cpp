// Copyright 2018-2025 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "effect_reverb.hpp"

void Reverb::ProcessChangesInternal(ProcessBlockChanges const& changes, AudioProcessingContext const&) {
    using namespace vitfx::reverb;
    if (auto p = changes.changed_params.ProjectedValue(ParamIndex::ReverbDecayTimeMs))
        args.params[ToInt(Params::DecayTimeSeconds)] = *p / 1000.0f;
    if (auto p = changes.changed_params.ProjectedValue(ParamIndex::ReverbPreLowPassCutoff))
        args.params[ToInt(Params::PreLowPassCutoffSemitones)] = *p;
    if (auto p = changes.changed_params.ProjectedValue(ParamIndex::ReverbPreHighPassCutoff))
        args.params[ToInt(Params::PreHighPassCutoffSemitones)] = *p;
    if (auto p = changes.changed_params.ProjectedValue(ParamIndex::ReverbLowShelfCutoff))
        args.params[ToInt(Params::LowShelfCutoffSemitones)] = *p;
    if (auto p = changes.changed_params.ProjectedValue(ParamIndex::ReverbLowShelfGain))
        args.params[ToInt(Params::LowShelfGainDb)] = *p;
    if (auto p = changes.changed_params.ProjectedValue(ParamIndex::ReverbHighShelfCutoff))
        args.params[ToInt(Params::HighShelfCutoffSemitones)] = *p;
    if (auto p = changes.changed_params.ProjectedValue(ParamIndex::ReverbHighShelfGain))
        args.params[ToInt(Params::HighShelfGainDb)] = *p;
    if (auto p = changes.changed_params.ProjectedValue(ParamIndex::ReverbChorusAmount))
        args.params[ToInt(Params::ChorusAmount)] = *p;
    if (auto p = changes.changed_params.ProjectedValue(ParamIndex::ReverbChorusFrequency))
        args.params[ToInt(Params::ChorusFrequency)] = *p;
    if (auto p = changes.changed_params.ProjectedValue(ParamIndex::ReverbSize))
        args.params[ToInt(Params::Size)] = *p;
    if (auto p = changes.changed_params.ProjectedValue(ParamIndex::ReverbDelay))
        args.params[ToInt(Params::DelaySeconds)] = *p / 1000.0f;
    if (auto p = changes.changed_params.ProjectedValue(ParamIndex::ReverbMix))
        args.params[ToInt(Params::Mix)] = *p;
}

EffectProcessResult
Reverb::ProcessBlock(Span<f32x2> io_frames, AudioProcessingContext const& context, void*) {
    ZoneNamedN(process_block, "Reverb ProcessBlock", true);

    if (!ShouldProcessBlock()) return EffectProcessResult::Done;

    UpdateSilentSeconds(silent_seconds, io_frames, context.sample_rate);

    f32x2 wet[k_block_size_max];
    CopyMemory(wet, io_frames.data, io_frames.size * sizeof(f32x2));

    auto num_frames = (u32)io_frames.size;
    u32 pos = 0;
    while (num_frames) {
        ZoneNamedN(in_chunk, "Reverb chunk", true);
        u32 const chunk_size = Min(num_frames, 64u);
        ZoneValueV(in_chunk, chunk_size);

        args.num_frames = (int)chunk_size;
        args.in_interleaved = (f32*)(io_frames.data + pos);
        args.out_interleaved = (f32*)(wet + pos);

        vitfx::reverb::Process(*reverb, args);

        num_frames -= chunk_size;
        pos += chunk_size;
    }

    for (auto const frame_index : Range((u32)io_frames.size))
        io_frames[frame_index] = ApplyBypassCrossfade(context, wet[frame_index], io_frames[frame_index]);

    return IsSilent() ? EffectProcessResult::Done : EffectProcessResult::ProcessingTail;
}
