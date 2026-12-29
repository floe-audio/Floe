// Copyright 2018-2025 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include <vitfx/wrapper.hpp>

#include "base/diagnostics/tracy_wrapped.hpp"

#include "effect.hpp"

class Phaser final : public Effect {
  public:
    Phaser() : Effect(EffectType::Phaser), phaser(vitfx::phaser::Create()) {}
    ~Phaser() override { vitfx::phaser::Destroy(phaser); }

    void ResetInternal() override {
        ZoneNamedN(hard_reset, "Phaser HardReset", true);
        vitfx::phaser::HardReset(*phaser);
    }

    void PrepareToPlay(AudioProcessingContext const& context) override {
        vitfx::phaser::SetSampleRate(*phaser, (int)context.sample_rate);
    }

    void ProcessChangesInternal(ProcessBlockChanges const& changes, AudioProcessingContext const&) override;

    EffectProcessResult
    ProcessBlock(Span<f32x2> io_frames, AudioProcessingContext const& context, void*) override;

    vitfx::phaser::Phaser* phaser {};
    vitfx::phaser::ProcessPhaserArgs args {};
};
