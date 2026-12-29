// Copyright 2018-2025 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include <vitfx/wrapper.hpp>

#include "base/diagnostics/tracy_wrapped.hpp"

#include "dsp/synced_timings.hpp"
#include "effect.hpp"

class Delay final : public Effect {
  public:
    Delay() : Effect(EffectType::Delay), delay(vitfx::delay::Create()) {}
    ~Delay() override { vitfx::delay::Destroy(delay); }

    void ResetInternal() override {
        ZoneNamedN(hard_reset, "Delay HardReset", true);
        vitfx::delay::HardReset(*delay);
        silent_seconds = 0;
    }

    void PrepareToPlay(AudioProcessingContext const& context) override {
        vitfx::delay::SetSampleRate(*delay, (int)context.sample_rate);
    }

    void ProcessChangesInternal(ProcessBlockChanges const& changes,
                                AudioProcessingContext const& context) override;

    EffectProcessResult
    ProcessBlock(Span<f32x2> frames, AudioProcessingContext const& context, void*) override;

    static SyncedTimes ToSyncedTime(param_values::DelaySyncedTime t);

    bool IsSilent() const;

    f32 silent_seconds = 0;
    vitfx::delay::Delay* delay {};
    SyncedTimes synced_time_l {};
    SyncedTimes synced_time_r {};
    f32 free_time_hz_l {};
    f32 free_time_hz_r {};
    bool is_synced = false;
    vitfx::delay::ProcessDelayArgs args {};
};
