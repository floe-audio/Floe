// Copyright 2018-2025 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include <vitfx/wrapper.hpp>

#include "shared/audio/audio_utils.hpp"
#include "shared/descriptors/param_descriptors.hpp"

#include "dsp/peak_meter.hpp"
#include "dsp_stillwell_majortom.hpp"
#include "effect.hpp"

class Compressor final : public Effect {
  public:
    Compressor() : Effect(EffectType::Compressor), m_vital(vitfx::compressor::Create()) {}
    ~Compressor() override { vitfx::compressor::Destroy(m_vital); }

    // thread-safe: current gain reduction in dB (0 = no reduction, positive = amount reduced by). Both
    // compressor types report their compression envelope alone, so this is unaffected by the Gain and
    // Mix params.
    f32 GainReductionDb() const { return m_gain_reduction_db_atomic.Load(LoadMemoryOrder::Relaxed); }

    // audio-thread: fed with the block's input and its fully-compressed output; safe to read from another
    // thread for display.
    StereoPeakMeter input_peak_meter {};
    StereoPeakMeter output_peak_meter {};

  private:
    void ProcessChangesInternal(ProcessBlockChanges const& changes,
                                AudioProcessingContext const& context) override;

    EffectProcessResult
    ProcessBlock(Span<f32x2> io_frames, AudioProcessingContext const& context, void*) override;

    // audio-thread: call once per processed block, after all its frames. Metering the fully-compressed
    // signal rather than io_frames keeps the output meter meaningful regardless of the Mix setting.
    void PublishMeterStats(Span<f32x2> wet_frames, f32 sample_rate);

    void ResetMeters();

    void ResetInternal() override;

    void PrepareToPlay(AudioProcessingContext const& context) override;

    param_values::CompressorType m_type {param_values::CompressorType::Modern};
    StillwellMajorTom m_major_tom;
    vitfx::compressor::Compressor* m_vital {};
    vitfx::compressor::ProcessCompressorArgs m_vital_args {};
    f32 m_target_threshold_db {};
    f32 m_target_ratio {};
    f32 m_target_gain_db {};
    OnePoleLowPassFilter<f32> m_threshold_smoother {};
    OnePoleLowPassFilter<f32> m_ratio_smoother {};
    OnePoleLowPassFilter<f32> m_gain_smoother {};

    f32 m_worst_gain_reduction_db {};
    f32 m_gain_reduction_meter_db {};
    Atomic<f32> m_gain_reduction_db_atomic {0.0f};
};
