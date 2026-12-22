// Copyright 2018-2024 Sam Windell
// SPDX-License-Identifier: MIT

#include "AudioFFT.h"
#include "TwoStageFFTConvolver.h"

struct StereoConvolver {
    int num_frames;
    fftconvolver::TwoStageFFTConvolver convolvers[2];
};

StereoConvolver* CreateStereoConvolver() { return new StereoConvolver(); }

int NumFrames(StereoConvolver& convolver) { return convolver.num_frames; }

void DestroyStereoConvolver(StereoConvolver* convolver) { delete convolver; }

void Init(StereoConvolver& convolver, float const* samples, float gain_db, int num_frames, int num_channels) {
    convolver.num_frames = num_frames;

    auto channel_samples = new float[(unsigned)num_frames];

    assert(num_channels == 1 || num_channels == 2);

    float gain = powf(10.0f, gain_db / 20.0f);

    // IMPROVE: probably more efficent ways to handle mono audio

    for (int chan = 0; chan < 2; ++chan) {
        int const source_chan = num_channels == 1 ? 0 : chan;
        for (int frame = 0; frame < num_frames; ++frame)
            channel_samples[frame] = samples[frame * num_channels + source_chan] * gain;

        // Just trial and error with these values; these seem to be most efficient
        constexpr size_t k_head_block_size = 512;
        constexpr size_t k_tail_block_size = 16384;

        convolver.convolvers[chan].init(k_head_block_size, k_tail_block_size, channel_samples, num_frames);
    }

    delete[] channel_samples;
}

void Process(StereoConvolver& convolver,
             float const* input_l,
             float const* input_r,
             float* output_l,
             float* output_r,
             int num_frames) {
    convolver.convolvers[0].process(input_l, output_l, (unsigned)num_frames);
    convolver.convolvers[1].process(input_r, output_r, (unsigned)num_frames);
}

void Zero(StereoConvolver& convolver) {
    convolver.convolvers[0].zero();
    convolver.convolvers[1].zero();
}

struct RealFft {
    audiofft::AudioFFT fft;
};

RealFft* CreateRealFft(int size) {
    auto result = new RealFft();
    result->fft.init((size_t)size);
    return result;
}

void DestroyRealFft(RealFft* fft) { delete fft; }

void ForwardRealFft(RealFft& fft, float const* input, float* re, float* im) { fft.fft.fft(input, re, im); }
