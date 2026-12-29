// Copyright 2018-2025 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "base/diagnostics/tracy_wrapped.hpp"
#include "base/foundation/foundation.hpp"
#include "base/threading/atomic_queue.hpp"

#include "shared/audio/audio_data.hpp"
#include "shared/descriptors/param_descriptors.hpp"
#include "shared/sample_library/sample_library.hpp"

#include "FFTConvolver/wrapper.hpp"
#include "dsp/audio_processing_context.hpp"
#include "dsp/filters.hpp"
#include "effect.hpp"

class ConvolutionReverb final : public Effect {
  public:
    ConvolutionReverb() : Effect(EffectType::ConvolutionReverb) {}
    ~ConvolutionReverb() {
        DeletedUnusedConvolvers();
        DestroyIfConvolver(m_desired_convolver.Load(LoadMemoryOrder::Acquire));
        if (m_convolver) DestroyStereoConvolver(m_convolver);
    }

    // This effect's void *::effect_context.
    struct ConvoExtraContext {
        bool start_fade_out; // In parameter.
        bool changed_ir; // Out parameter.
    };

    void ProcessChangesInternal(ProcessBlockChanges const& changes,
                                AudioProcessingContext const& context) override;

    EffectProcessResult
    ProcessBlock(Span<f32x2> frames, AudioProcessingContext const& context, void* extra_context) override;

    // audio-thread
    bool IsSilent() const { return m_remaining_tail_length == 0; }

    // audio-thread
    bool ConvolverSwapIsPending() const {
        return (uintptr)m_desired_convolver.Load(LoadMemoryOrder::Relaxed) != k_desired_convolver_consumed;
    }

    // [audio-thread]
    bool SwapConvolversIfNeeded();

    // [main-thread]
    void ConvolutionIrDataLoaded(AudioData const* audio_data,
                                 sample_lib::ImpulseResponse::AudioProperties const& audio_props);

    // [main-thread]. Call this periodically
    void DeletedUnusedConvolvers() {
        for (auto c : m_convolvers_to_delete.PopAll())
            if (c) DestroyStereoConvolver(c);
    }

    // [main-thread]
    Optional<sample_lib::IrId> ir_id = k_nullopt; // May temporarily differ to what is actually loaded

  private:
    static void DestroyIfConvolver(StereoConvolver* desired_convolver) {
        if (desired_convolver && (uintptr)desired_convolver != k_desired_convolver_consumed)
            DestroyStereoConvolver(desired_convolver);
    }

    static StereoConvolver* CreateConvolver(AudioData const& audio_data,
                                            sample_lib::ImpulseResponse::AudioProperties const& audio_props);

    void UpdateRemainingTailLength(f32x2 frame);

    void ResetInternal() override;

    u32 m_remaining_tail_length {};
    u32 m_max_tail_length {};

    VolumeFade m_fade {VolumeFade::State::FullVolume};

    StereoConvolver* m_convolver {}; // audio-thread only

    static constexpr uintptr k_desired_convolver_consumed =
        1; // must be an invalid m_desired_convolver pointer
    Atomic<StereoConvolver*> m_desired_convolver {};

    static constexpr usize k_max_num_convolvers = 8;
    AtomicQueue<StereoConvolver*, k_max_num_convolvers> m_convolvers_to_delete;

    rbj_filter::StereoData m_filter {};
    rbj_filter::SmoothedCoefficients m_filter_coeffs {};
    EffectWetDryHelper m_wet_dry;
};
