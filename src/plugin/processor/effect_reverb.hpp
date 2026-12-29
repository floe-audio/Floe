// Copyright 2018-2025 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include <vitfx/wrapper.hpp>

#include "base/diagnostics/debug.hpp"
#include "base/diagnostics/tracy_wrapped.hpp"

#include "effect.hpp"

class Reverb final : public Effect {
  public:
    Reverb() : Effect(EffectType::Reverb), reverb(vitfx::reverb::Create()) {}
    ~Reverb() override { vitfx::reverb::Destroy(reverb); }

    void ResetInternal() override {
        ZoneNamedN(hard_reset, "Reverb HardReset", true);
        vitfx::reverb::HardReset(*reverb);
        silent_seconds = 0;
    }

    void PrepareToPlay(AudioProcessingContext const& context) override {
        vitfx::reverb::SetSampleRate(*reverb, (int)context.sample_rate);
    }

    void ProcessChangesInternal(ProcessBlockChanges const& changes, AudioProcessingContext const&) override;

    EffectProcessResult
    ProcessBlock(Span<f32x2> io_frames, AudioProcessingContext const& context, void*) override;

    bool IsSilent() const {
        return silent_seconds > args.params[ToInt(vitfx::reverb::Params::DecayTimeSeconds)];
    }

    f32 silent_seconds = 0;
    vitfx::reverb::Reverb* reverb {};
    vitfx::reverb::ProcessReverbArgs args {};
};
