// Copyright 2018-2025 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "effect_phaser.hpp"

void Phaser::ProcessChangesInternal(ProcessBlockChanges const& changes, AudioProcessingContext const&) {
    using namespace vitfx::phaser;

    if (auto p = changes.changed_params.ProjectedValue(ParamIndex::PhaserFeedback))
        args.params[ToInt(Params::FeedbackAmount)] = *p;
    if (auto p = changes.changed_params.ProjectedValue(ParamIndex::PhaserModFreqHz))
        args.params[ToInt(Params::FrequencyHz)] = *p;
    if (auto p = changes.changed_params.ProjectedValue(ParamIndex::PhaserCenterSemitones))
        args.params[ToInt(Params::CenterSemitones)] = *p;
    if (auto p = changes.changed_params.ProjectedValue(ParamIndex::PhaserShape))
        args.params[ToInt(Params::Blend)] = *p * 2;
    if (auto p = changes.changed_params.ProjectedValue(ParamIndex::PhaserModDepth))
        args.params[ToInt(Params::ModDepthSemitones)] = *p;
    if (auto p = changes.changed_params.ProjectedValue(ParamIndex::PhaserStereoAmount))
        args.params[ToInt(Params::PhaseOffset)] = *p / 2;
    if (auto p = changes.changed_params.ProjectedValue(ParamIndex::PhaserMix))
        args.params[ToInt(Params::Mix)] = *p;
}

EffectProcessResult
Phaser::ProcessBlock(Span<f32x2> io_frames, AudioProcessingContext const& context, void*) {
    ZoneNamedN(process_block, "Phaser ProcessBlock", true);

    if (!ShouldProcessBlock()) return EffectProcessResult::Done;

    f32x2 wet[k_block_size_max];

    CopyMemory(wet, io_frames.data, io_frames.size * sizeof(f32x2));

    auto num_frames = (u32)io_frames.size;
    u32 pos = 0;
    while (num_frames) {
        u32 const chunk_size = Min(num_frames, 64u);

        args.num_frames = (int)chunk_size;
        args.in_interleaved = (f32*)(io_frames.data + pos);
        args.out_interleaved = (f32*)(wet + pos);
        // TODO(1.0): use center_semitones_buffered

        vitfx::phaser::Process(*phaser, args);

        num_frames -= chunk_size;
        pos += chunk_size;
    }

    for (auto const frame_index : Range((u32)io_frames.size))
        io_frames[frame_index] = ApplyBypassCrossfade(context, wet[frame_index], io_frames[frame_index]);

    return EffectProcessResult::Done;
}
