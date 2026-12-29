// Copyright 2018-2025 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "effect_delay.hpp"

void Delay::ProcessChangesInternal(ProcessBlockChanges const& changes,
                                   AudioProcessingContext const& context) {
    using namespace vitfx::delay;
    bool update_time_l = false;
    bool update_time_r = false;

    if (auto p = changes.changed_params.BoolValue(ParamIndex::DelayTimeSyncSwitch)) {
        is_synced = *p;
        update_time_l = true;
        update_time_r = true;
    }

    if (auto p = changes.changed_params.ProjectedValue(ParamIndex::DelayFeedback))
        args.params[ToInt(Params::Feedback)] = *p;

    if (auto p = changes.changed_params.IntValueLegacyAware<param_values::DelaySyncedTime>(
            ParamIndex::DelayTimeSyncedL)) {
        synced_time_l = ToSyncedTime(*p);
        update_time_l = true;
    }

    if (auto p = changes.changed_params.IntValueLegacyAware<param_values::DelaySyncedTime>(
            ParamIndex::DelayTimeSyncedR)) {
        synced_time_r = ToSyncedTime(*p);
        update_time_r = true;
    }

    if (auto p = changes.changed_params.ProjectedValue(ParamIndex::DelayTimeLMs)) {
        free_time_hz_l = MsToHz(*p);
        update_time_l = true;
    }

    if (auto p = changes.changed_params.ProjectedValue(ParamIndex::DelayTimeRMs)) {
        free_time_hz_r = MsToHz(*p);
        update_time_r = true;
    }

    if (auto p = changes.changed_params.IntValue<param_values::DelayMode>(ParamIndex::DelayMode)) {
        auto mode = *p;
        args.params[ToInt(Params::Mode)] = (f32)mode;
    }

    if (auto p = changes.changed_params.ProjectedValue(ParamIndex::DelayFilterCutoffSemitones))
        args.params[ToInt(Params::FilterCutoffSemitones)] = *p;
    if (auto p = changes.changed_params.ProjectedValue(ParamIndex::DelayFilterSpread))
        args.params[ToInt(Params::FilterSpread)] = *p;
    if (auto p = changes.changed_params.ProjectedValue(ParamIndex::DelayMix))
        args.params[ToInt(Params::Mix)] = *p;
    if (auto p = changes.changed_params.ProjectedValue(ParamIndex::DelayFeedback))
        args.params[ToInt(Params::Feedback)] = *p;

    if (is_synced && changes.tempo_changed) {
        update_time_l = true;
        update_time_r = true;
    }

    if (update_time_l) {
        args.params[ToInt(Params::TimeLeftHz)] =
            is_synced ? SyncedTimeToHz(context.tempo, synced_time_l) : free_time_hz_l;
    }
    if (update_time_r) {
        args.params[ToInt(Params::TimeRightHz)] =
            is_synced ? SyncedTimeToHz(context.tempo, synced_time_r) : free_time_hz_r;
    }
}

EffectProcessResult Delay::ProcessBlock(Span<f32x2> frames, AudioProcessingContext const& context, void*) {
    ZoneNamedN(process_block, "Delay ProcessBlock", true);

    if (!ShouldProcessBlock()) return EffectProcessResult::Done;

    f32x2 wet[k_block_size_max];

    CopyMemory(wet, frames.data, frames.size * sizeof(f32x2));

    auto num_frames = (u32)frames.size;
    u32 pos = 0;
    while (num_frames) {
        u32 const chunk_size = Min(num_frames, 64u);

        args.num_frames = (int)chunk_size;
        args.in_interleaved = (f32*)(frames.data + pos);
        args.out_interleaved = (f32*)(wet + pos);

        vitfx::delay::Process(*delay, args);

        num_frames -= chunk_size;
        pos += chunk_size;
    }

    for (auto const frame_index : Range((u32)frames.size))
        frames[frame_index] = ApplyBypassCrossfade(context, wet[frame_index], frames[frame_index]);

    // Check for silence on the output.
    UpdateSilentSeconds(silent_seconds, frames, context.sample_rate);

    return IsSilent() ? EffectProcessResult::Done : EffectProcessResult::ProcessingTail;
}

SyncedTimes Delay::ToSyncedTime(param_values::DelaySyncedTime t) {
    // Remapping enum values like this allows us to separate values that cannot change (the
    // parameter value), with values that we have more control over (DSP code)
    switch (t) {
        case param_values::DelaySyncedTime::_1_64T: return SyncedTimes::_1_64T;
        case param_values::DelaySyncedTime::_1_64: return SyncedTimes::_1_64;
        case param_values::DelaySyncedTime::_1_64D: return SyncedTimes::_1_64D;
        case param_values::DelaySyncedTime::_1_32T: return SyncedTimes::_1_32T;
        case param_values::DelaySyncedTime::_1_32: return SyncedTimes::_1_32;
        case param_values::DelaySyncedTime::_1_32D: return SyncedTimes::_1_32D;
        case param_values::DelaySyncedTime::_1_16T: return SyncedTimes::_1_16T;
        case param_values::DelaySyncedTime::_1_16: return SyncedTimes::_1_16;
        case param_values::DelaySyncedTime::_1_16D: return SyncedTimes::_1_16D;
        case param_values::DelaySyncedTime::_1_8T: return SyncedTimes::_1_8T;
        case param_values::DelaySyncedTime::_1_8: return SyncedTimes::_1_8;
        case param_values::DelaySyncedTime::_1_8D: return SyncedTimes::_1_8D;
        case param_values::DelaySyncedTime::_1_4T: return SyncedTimes::_1_4T;
        case param_values::DelaySyncedTime::_1_4: return SyncedTimes::_1_4;
        case param_values::DelaySyncedTime::_1_4D: return SyncedTimes::_1_4D;
        case param_values::DelaySyncedTime::_1_2T: return SyncedTimes::_1_2T;
        case param_values::DelaySyncedTime::_1_2: return SyncedTimes::_1_2;
        case param_values::DelaySyncedTime::_1_2D: return SyncedTimes::_1_2D;
        case param_values::DelaySyncedTime::_1_1T: return SyncedTimes::_1_1T;
        case param_values::DelaySyncedTime::_1_1: return SyncedTimes::_1_1;
        case param_values::DelaySyncedTime::_1_1D: return SyncedTimes::_1_1D;
        case param_values::DelaySyncedTime::Count: break;
    }
    PanicIfReached();
    return {};
}

bool Delay::IsSilent() const {
    constexpr f32 k_extra_seconds = 0.1f; // ensure that we detect echos in the buffer
    return silent_seconds > ((1.0f / Max(args.params[ToInt(vitfx::delay::Params::TimeLeftHz)],
                                         args.params[ToInt(vitfx::delay::Params::TimeRightHz)])) +
                             k_extra_seconds);
}
