// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "effect_compressor.hpp"

#include "base/testing/test_framework.hpp"

constexpr f32 k_compressor_gain_reduction_meter_falldown_db_per_second = 40.0f;

void Compressor::ProcessChangesInternal(ProcessBlockChanges const& changes,
                                        AudioProcessingContext const& context) {
    if (auto p = changes.changed_params.IntValue<param_values::CompressorType>(ParamIndex::CompressorType))
        m_type = *p;

    bool major_tom_changed = false;

    if (auto p = changes.changed_params.ProjectedValueLegacyAware(ParamIndex::CompressorThreshold)) {
        m_major_tom.slider_threshold = *p;
        m_target_threshold_db = *p;
        major_tom_changed = true;
    }
    if (auto p = changes.changed_params.ProjectedValueLegacyAware(ParamIndex::CompressorRatio)) {
        m_major_tom.slider_ratio = *p;
        // Map traditional ratio (1..20) to Vital's 0..1 normalised ratio: 1 - 1/r.
        m_target_ratio = 1.0f - (1.0f / *p);
        major_tom_changed = true;
    }
    if (auto p = changes.changed_params.ProjectedValue(ParamIndex::CompressorGain)) {
        m_target_gain_db = *p;
        m_vital_args.params[ToInt(vitfx::compressor::Params::OutputGainDb)] = *p;
        major_tom_changed = true;
    }
    if (auto p = changes.changed_params.BoolValue(ParamIndex::CompressorAutoGain)) {
        m_major_tom.slider_auto_gain = *p;
        major_tom_changed = true;
    }
    if (auto p = changes.changed_params.ProjectedValue(ParamIndex::CompressorAttack))
        m_vital_args.params[ToInt(vitfx::compressor::Params::Attack)] = *p;
    if (auto p = changes.changed_params.ProjectedValue(ParamIndex::CompressorRelease))
        m_vital_args.params[ToInt(vitfx::compressor::Params::Release)] = *p;
    if (auto p = changes.changed_params.ProjectedValue(ParamIndex::CompressorMix)) mix_param = *p;

    if (major_tom_changed) m_major_tom.Update(context.sample_rate);
}

EffectProcessResult
Compressor::ProcessBlock(Span<f32x2> io_frames, AudioProcessingContext const& context, void*) {
    if (!ShouldProcessBlock()) {
        ResetMeters();
        return EffectProcessResult::Done;
    }

    input_peak_meter.AddBuffer(io_frames);

    switch (m_type) {
        case param_values::CompressorType::Vintage: {
            f32x2 wet[k_block_size_max];
            u32 wet_index = 0;
            auto const result = ProcessBlockByFrame(
                io_frames,
                [&](f32x2 in) {
                    alignas(f32x2) f32 out[2];
                    m_major_tom.slider_gain =
                        m_gain_smoother.LowPass(m_target_gain_db, context.one_pole_smoothing_cutoff_10ms);
                    m_major_tom.UpdateMakeupGain();
                    m_major_tom.Process(context.sample_rate, in.x, in.y, out[0], out[1]);
                    m_worst_gain_reduction_db = Max(m_worst_gain_reduction_db, m_major_tom.gain_reduction_db);
                    auto const wet_frame = LoadAlignedToType<f32x2>(out);
                    wet[wet_index++] = wet_frame;
                    return wet_frame;
                },
                context);
            PublishMeterStats({wet, io_frames.size}, context.sample_rate);
            return result;
        }

        case param_values::CompressorType::Modern: {
            f32x2 wet[k_block_size_max];
            CopyMemory(wet, io_frames.data, io_frames.size * sizeof(f32x2));

            auto num_frames = (u32)io_frames.size;
            u32 pos = 0;
            f32 chunk_min_gain_mult = 1;
            m_vital_args.out_min_gain_mult = &chunk_min_gain_mult;
            while (num_frames) {
                u32 const chunk_size = Min(num_frames, 64u);

                // vitfx::compressor::Process holds threshold/ratio fixed for the whole chunk
                // (no internal ramping), so smooth them here to avoid stepping the gain
                // multiplier abruptly when the params change quickly (e.g. dragging a knob).
                // The cutoff is compensated for being applied once per chunk rather than once
                // per sample.
                auto const chunk_cutoff =
                    1 - Pow(1 - context.one_pole_smoothing_cutoff_10ms, (f32)chunk_size);
                m_vital_args.params[ToInt(vitfx::compressor::Params::UpperThresholdDb)] =
                    m_threshold_smoother.LowPass(m_target_threshold_db, chunk_cutoff);
                m_vital_args.params[ToInt(vitfx::compressor::Params::UpperRatio)] =
                    m_ratio_smoother.LowPass(m_target_ratio, chunk_cutoff);

                m_vital_args.num_frames = (int)chunk_size;
                m_vital_args.in_interleaved = (f32*)(io_frames.data + pos);
                m_vital_args.out_interleaved = (f32*)(wet + pos);
                // Lower threshold/ratio pinned to neutral so this acts as a downward-only
                // compressor.
                m_vital_args.params[ToInt(vitfx::compressor::Params::LowerThresholdDb)] = -100.0f;
                m_vital_args.params[ToInt(vitfx::compressor::Params::LowerRatio)] = 0.0f;
                // Wet/dry blend is handled outside via the Effect base's user_mix.
                m_vital_args.params[ToInt(vitfx::compressor::Params::Mix)] = 1.0f;

                vitfx::compressor::Process(*m_vital, m_vital_args);
                m_worst_gain_reduction_db = Max(m_worst_gain_reduction_db, -AmpToDb(chunk_min_gain_mult));

                num_frames -= chunk_size;
                pos += chunk_size;
            }
            m_vital_args.out_min_gain_mult = nullptr;

            for (auto const frame_index : Range((u32)io_frames.size))
                io_frames[frame_index] =
                    ApplyBypassCrossfade(context, wet[frame_index], io_frames[frame_index]);

            PublishMeterStats({wet, io_frames.size}, context.sample_rate);
            return EffectProcessResult::Done;
        }

        case param_values::CompressorType::Count: break;
    }
    PanicIfReached();
    return EffectProcessResult::Done;
}

void Compressor::PublishMeterStats(Span<f32x2> wet_frames, f32 sample_rate) {
    output_peak_meter.AddBuffer(wet_frames);

    // Peak-hold with a steady falldown, like a peak meter.
    auto const num_frames_in_block = (u32)wet_frames.size;
    auto const worst_db = m_worst_gain_reduction_db;
    m_worst_gain_reduction_db = 0;
    m_gain_reduction_meter_db =
        Max(worst_db,
            m_gain_reduction_meter_db - (((f32)num_frames_in_block / sample_rate) *
                                         k_compressor_gain_reduction_meter_falldown_db_per_second));
    m_gain_reduction_db_atomic.Store(m_gain_reduction_meter_db, StoreMemoryOrder::Relaxed);
}

void Compressor::ResetMeters() {
    m_worst_gain_reduction_db = 0;
    m_gain_reduction_meter_db = 0;
    m_gain_reduction_db_atomic.Store(0.0f, StoreMemoryOrder::Relaxed);
    input_peak_meter.Zero();
    output_peak_meter.Zero();
}

void Compressor::ResetInternal() {
    m_major_tom.Reset();
    vitfx::compressor::HardReset(*m_vital);
    m_threshold_smoother.Reset();
    m_ratio_smoother.Reset();
    m_gain_smoother.Reset();
    ResetMeters();
}

void Compressor::PrepareToPlay(AudioProcessingContext const& context) {
    m_major_tom.SetSampleRate(context.sample_rate);
    vitfx::compressor::SetSampleRate(*m_vital, (int)context.sample_rate);
    input_peak_meter.PrepareToPlay(context.sample_rate);
    output_peak_meter.PrepareToPlay(context.sample_rate);
}

// Both compressor engines report their compression envelope so the effect can drive a gain reduction
// meter. The exact readings differ between them (different detectors and envelopes), so these check the
// properties the meter relies on rather than specific dB values.

TEST_CASE(TestVintageCompressorGainReductionReporting) {
    constexpr f32 k_sample_rate = 44100.0f;

    auto const reduction_after_loud_signal = [&](f32 ratio) {
        StillwellMajorTom compressor {};
        compressor.SetSampleRate(k_sample_rate);
        compressor.slider_threshold = -20;
        compressor.slider_ratio = ratio;
        compressor.slider_auto_gain = false;
        compressor.slider_gain = 0;
        compressor.Update(k_sample_rate);

        f32 out_l;
        f32 out_r;
        for (auto _ : Range(4096u))
            compressor.Process(k_sample_rate, 1.0f, 1.0f, out_l, out_r);
        return compressor.gain_reduction_db;
    };

    StillwellMajorTom quiet {};
    quiet.SetSampleRate(k_sample_rate);
    quiet.slider_threshold = -20;
    quiet.slider_ratio = 4;
    quiet.Update(k_sample_rate);
    REQUIRE_APPROX_EQ(quiet.gain_reduction_db, 0.0f, 0.001f);

    f32 out_l;
    f32 out_r;
    for (auto _ : Range(4096u))
        quiet.Process(k_sample_rate, 0.0f, 0.0f, out_l, out_r);
    REQUIRE_APPROX_EQ(quiet.gain_reduction_db, 0.0f, 0.001f);

    auto const gentle = reduction_after_loud_signal(2);
    auto const heavy = reduction_after_loud_signal(16);
    REQUIRE(gentle > 0.0f);
    REQUIRE(heavy > gentle);

    // A signal under the threshold shouldn't report any reduction.
    StillwellMajorTom under_threshold {};
    under_threshold.SetSampleRate(k_sample_rate);
    under_threshold.slider_threshold = -20;
    under_threshold.slider_ratio = 4;
    under_threshold.Update(k_sample_rate);
    for (auto _ : Range(4096u))
        under_threshold.Process(k_sample_rate, 0.001f, 0.001f, out_l, out_r);
    REQUIRE_APPROX_EQ(under_threshold.gain_reduction_db, 0.0f, 0.001f);

    return k_success;
}

TEST_CASE(TestModernCompressorGainReductionReporting) {
    constexpr int k_num_frames = 64;

    auto const min_gain_mult_after_loud_signal = [&](f32 ratio_01, f32 input_amp) {
        auto* compressor = vitfx::compressor::Create();
        DEFER { vitfx::compressor::Destroy(compressor); };
        vitfx::compressor::SetSampleRate(*compressor, 44100);

        Array<f32, k_num_frames * 2> in {};
        Array<f32, k_num_frames * 2> out {};
        for (auto& f : in)
            f = input_amp;

        f32 min_gain_mult = 1;
        vitfx::compressor::ProcessCompressorArgs args {};
        args.num_frames = k_num_frames;
        args.in_interleaved = in.data;
        args.out_interleaved = out.data;
        args.params[ToInt(vitfx::compressor::Params::UpperThresholdDb)] = -20;
        args.params[ToInt(vitfx::compressor::Params::LowerThresholdDb)] = -100;
        args.params[ToInt(vitfx::compressor::Params::UpperRatio)] = ratio_01;
        args.params[ToInt(vitfx::compressor::Params::LowerRatio)] = 0;
        args.params[ToInt(vitfx::compressor::Params::OutputGainDb)] = 0;
        args.params[ToInt(vitfx::compressor::Params::Attack)] = 0.5f;
        args.params[ToInt(vitfx::compressor::Params::Release)] = 0.5f;
        args.params[ToInt(vitfx::compressor::Params::Mix)] = 1;
        args.out_min_gain_mult = &min_gain_mult;

        f32 worst = 1;
        for (auto _ : Range(64u)) {
            vitfx::compressor::Process(*compressor, args);
            worst = Min(worst, min_gain_mult);
        }
        return worst;
    };

    REQUIRE_APPROX_EQ(min_gain_mult_after_loud_signal(0.75f, 0.0f), 1.0f, 0.001f);

    auto const gentle = min_gain_mult_after_loud_signal(0.25f, 1.0f);
    auto const heavy = min_gain_mult_after_loud_signal(1.0f, 1.0f);
    REQUIRE(gentle < 1.0f);
    REQUIRE(heavy < gentle);

    return k_success;
}

TEST_REGISTRATION(RegisterCompressorTests) {
    REGISTER_TEST(TestVintageCompressorGainReductionReporting);
    REGISTER_TEST(TestModernCompressorGainReductionReporting);
}
