// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "gui/controls/gui_spectrum.hpp"

#include <FFTConvolver/wrapper.hpp>

#include "base/testing/test_framework.hpp"

#include "gui/core/gui_state.hpp"
#include "gui/elements/gui_common_elements.hpp"
#include "gui/elements/gui_constants.hpp"
#include "gui/elements/gui_element_drawing.hpp"
#include "processor/effect_eq.hpp"

constexpr f32 k_bottom_db = -78.0f;
// Below the bottom of the graph so that decaying levels leave the graph rather than creep towards its edge.
constexpr f32 k_floor_db = -100.0f;

SpectrumAnalyser::~SpectrumAnalyser() {
    if (fft) DestroyRealFft(fft);
}

static void
PrepareForSampleRate(SpectrumAnalyser& analyser, f32 sample_rate, ParamDescriptor const& freq_param_info) {
    if (analyser.sample_rate == sample_rate) return;
    analyser.sample_rate = sample_rate;

    // Higher sample rates get a longer FFT so that the low end keeps its detail.
    analyser.fft_size = sample_rate > 60000.0f ? k_max_spectrum_fft_size : 4096;
    if (analyser.fft) DestroyRealFft(analyser.fft);
    analyser.fft = CreateRealFft((int)analyser.fft_size);

    // The Hann window halves the amplitude, and half of a sine's energy is in the negative frequencies. We
    // compensate here so that a full-scale sine reads as 0 dB.
    auto const amp_scale = 4.0f / (f32)analyser.fft_size;
    for (auto const sample_index : Range(analyser.fft_size)) {
        auto const phase = k_tau<> * (f32)sample_index / (f32)analyser.fft_size;
        analyser.window[sample_index] = amp_scale * (0.5f - (0.5f * Cos(phase)));
    }

    auto const hz_at = [&](f32 point) {
        return freq_param_info.ProjectValue(Clamp01(point / (f32)(k_spectrum_points - 1)));
    };
    auto const bins_per_hz = (f32)analyser.fft_size / sample_rate;
    for (auto const point_index : Range(k_spectrum_points)) {
        auto const point = (f32)point_index;
        analyser.point_bins[point_index] = {
            .first = hz_at(point - 0.5f) * bins_per_hz,
            .centre = hz_at(point) * bins_per_hz,
            .last = hz_at(point + 0.5f) * bins_per_hz,
        };
        // Music has less energy the higher you go; tilting makes the whole range fill the graph evenly.
        analyser.point_tilt_db[point_index] = 4.5f * Log2(hz_at(point) / 1000.0f);
    }
}

static f32 PowerToDb(f32 power) {
    // Written so that NaN gives the floor.
    return power > 1e-10f ? Min(10.0f * Log10(power), 24.0f) : k_floor_db;
}

static f32 PointLevelDb(Span<f32 const> bin_powers, SpectrumAnalyser::PointBins const& point) {
    auto const max_bin = (s32)bin_powers.size - 1;
    if (point.centre >= (f32)max_bin) return k_floor_db;

    f32 loudest_power = 0;
    for (auto bin = (s32)Ceil(point.first); bin <= Min((s32)point.last, max_bin); ++bin)
        loudest_power = Max(loudest_power, bin_powers[(usize)bin]);
    auto const loudest_db = PowerToDb(loudest_power);
    if (point.last - point.first >= 2) return loudest_db;

    // At low frequencies there are several points per bin, so we need a smooth curve between bins.
    auto const base = (s32)point.centre;
    auto const db_at = [&](s32 bin) { return PowerToDb(bin_powers[(usize)Clamp(bin, 0, max_bin)]); };
    auto const p0 = db_at(base - 1);
    auto const p1 = db_at(base);
    auto const p2 = db_at(base + 1);
    auto const p3 = db_at(base + 2);
    auto const t = point.centre - (f32)base;
    auto const catmull_rom =
        p1 + (0.5f * t *
              ((p2 - p0) + (t * ((2 * p0) - (5 * p1) + (4 * p2) - p3 + (t * ((3 * (p1 - p2)) + p3 - p0))))));
    return Max(catmull_rom, loudest_db);
}

static Array<f32, k_spectrum_points>
PointLevelsDb(SpectrumAnalyser& analyser, SpectrumTap const& tap, ParamDescriptor const& freq_param_info) {
    PrepareForSampleRate(analyser, tap.sample_rate.Load(LoadMemoryOrder::Relaxed), freq_param_info);

    alignas(32) Array<f32, k_max_spectrum_fft_size> samples; // the FFT needs SIMD alignment
    tap.ReadLatest({samples.data, analyser.fft_size});
    for (auto const sample_index : Range(analyser.fft_size))
        samples[sample_index] *= analyser.window[sample_index];

    Array<f32, (k_max_spectrum_fft_size / 2) + 1> re;
    Array<f32, (k_max_spectrum_fft_size / 2) + 1> im;
    ForwardRealFft(*analyser.fft, samples.data, re.data, im.data);

    auto& bin_powers = re;
    auto const num_bins = (analyser.fft_size / 2) + 1;
    for (auto const bin : Range(num_bins))
        bin_powers[bin] = (re[bin] * re[bin]) + (im[bin] * im[bin]);

    Array<f32, k_spectrum_points> result;
    for (auto const point_index : Range(k_spectrum_points))
        result[point_index] = PointLevelDb({bin_powers.data, num_bins}, analyser.point_bins[point_index]);
    return result;
}

// Returns true if there's something to show, or there might be soon.
static bool UpdateSpectrum(SpectrumAnalyser& analyser,
                           SpectrumDisplayState& state,
                           SpectrumTap& tap,
                           ParamDescriptor const& freq_param_info,
                           TimePoint now) {
    tap.KeepActive();
    auto const write_index = tap.write_index.Load(LoadMemoryOrder::Acquire);

    // Whatever the tap holds when we've not been drawn for a while is old.
    if (!state.last_update_time || now - state.last_update_time > 0.5) {
        Fill(state.target_db, k_floor_db);
        Fill(state.smoothed_db, k_floor_db);
        state.last_write_index = write_index;
        state.last_audio_time = {};
        state.last_update_time = now;
        return false;
    }

    if (Exchange(state.last_write_index, write_index) != write_index) {
        state.last_audio_time = now;

        state.target_db = PointLevelsDb(analyser, tap, freq_param_info);
        for (auto const point_index : Range(k_spectrum_points)) {
            auto& level = state.target_db[point_index];
            level = Max(level + analyser.point_tilt_db[point_index], k_floor_db);
        }
    }

    // Large host block sizes leave gaps of several GUI frames between writes, so only a longer gap is
    // silence.
    auto const receiving_audio = state.last_audio_time && now - state.last_audio_time < 0.2;
    if (!receiving_audio) Fill(state.target_db, k_floor_db);

    auto const delta_seconds = (f32)(now - Exchange(state.last_update_time, now));
    auto const rise_retain = Exp(-delta_seconds / 0.02f);
    auto const fall_retain = Exp(-delta_seconds / 0.25f);
    bool any_visible = false;
    for (auto const point_index : Range(k_spectrum_points)) {
        auto& level = state.smoothed_db[point_index];
        auto const target = state.target_db[point_index];
        level = target + ((level - target) * (target > level ? rise_retain : fall_retain));
        if (level > k_bottom_db) any_visible = true;
    }
    return any_visible || receiving_audio;
}

struct SpectrumStyle {
    f32 fill_alpha;
    f32 line_alpha;
};

static void DoSpectrum(GuiState& g,
                       SpectrumDisplayState& state,
                       SpectrumTap& tap,
                       Rect viewport_r,
                       ParamDescriptor const& freq_param_info,
                       SpectrumStyle const& style) {
    auto const now = GuiIo().in.current_time;
    if (!UpdateSpectrum(g.spectrum_analyser, state, tap, freq_param_info, now)) return;
    GuiIo().out.SetTimedWakeup(SourceLocationHash(), now + (1.0 / k_gui_refresh_rate_hz));

    auto& imgui = g.imgui;
    auto const window_r = imgui.ViewportRectToWindowRect(viewport_r);
    imgui.draw_list->PushClipRect(window_r.Min(), window_r.Max(), true);
    DEFER { imgui.draw_list->PopClipRect(); };

    auto const height_01 = [&](usize point_index) {
        return Clamp01(MapTo01(state.smoothed_db[point_index], k_bottom_db, 0.0f));
    };
    // Louder is brighter, fading to nothing at the bottom.
    auto const fill_col = [&](f32 height) {
        return ToU32({.c = Col::White, .alpha = (u8)(height * style.fill_alpha)});
    };
    auto const bottom_col = ToU32({.c = Col::White, .alpha = 0});

    Array<f32x2, k_spectrum_points> line;
    for (auto const point_index : Range(k_spectrum_points))
        line[point_index] = {
            window_r.x + (window_r.w * (f32)point_index / (f32)(k_spectrum_points - 1)),
            window_r.Bottom() - (window_r.h * height_01(point_index)),
        };

    for (auto const left : Range(style.fill_alpha > 0 ? k_spectrum_points - 1 : 0)) {
        auto const right = left + 1;
        imgui.draw_list->AddQuadFilledMultiColor(line[left],
                                                 line[right],
                                                 {line[right].x, window_r.Bottom()},
                                                 {line[left].x, window_r.Bottom()},
                                                 fill_col(height_01(left)),
                                                 fill_col(height_01(right)),
                                                 bottom_col,
                                                 bottom_col);
    }

    imgui.draw_list->AddPolyline(line,
                                 ToU32({.c = Col::White, .alpha = (u8)style.line_alpha}),
                                 false,
                                 CurveLineThickness(1.0f),
                                 true);
}

void DoEqSpectrum(GuiState& g,
                  EqSpectrumDisplayState& state,
                  EqSpectrumTaps& taps,
                  Rect viewport_r,
                  ParamDescriptor const& freq_param_info,
                  bool greyed_out) {
    auto const opacity = greyed_out ? 0.4f : 1.0f;
    DoSpectrum(g,
               state.pre,
               taps.pre,
               viewport_r,
               freq_param_info,
               {.fill_alpha = 0, .line_alpha = 45 * opacity});
    DoSpectrum(g,
               state.post,
               taps.post,
               viewport_r,
               freq_param_info,
               {.fill_alpha = 95 * opacity, .line_alpha = 80 * opacity});
}

TEST_CASE(TestSpectrum) {
    auto const& freq_info = k_param_descriptors[ToInt(ParamIndex::EqFreq1)];
    SpectrumAnalyser analyser;

    auto const write_sine = [](SpectrumTap& tap, f32 hz, f32 sample_rate) {
        Array<f32x2, 256> block;
        usize frame_index = 0;
        for (auto const _ : Range(SpectrumTap::k_capacity / block.size)) {
            for (auto& frame : block)
                frame = Sin(k_tau<f32> * (f32)Fmod((f64)hz * (f64)frame_index++ / (f64)sample_rate, 1.0));
            tap.Write(block, sample_rate);
        }
    };

    SUBCASE("a full-scale sine peaks at 0 dB at its own frequency") {
        for (auto const sample_rate : Array {44100.0f, 48000.0f, 96000.0f}) {
            for (auto const hz : Array {100.0f, 1000.0f, 9000.0f}) {
                CAPTURE(sample_rate);
                CAPTURE(hz);
                SpectrumTap tap;
                tap.KeepActive();
                write_sine(tap, hz, sample_rate);

                auto const levels = PointLevelsDb(analyser, tap, freq_info);

                usize loudest = 0;
                for (auto const point_index : Range(k_spectrum_points))
                    if (levels[point_index] > levels[loudest]) loudest = point_index;

                // The Hann window's worst-case loss between bins is 1.4 dB.
                CHECK_APPROX_EQ(levels[loudest], 0.0f, 1.6f);
                auto const loudest_hz = freq_info.ProjectValue((f32)loudest / (f32)(k_spectrum_points - 1));
                CHECK_APPROX_EQ(Log2(loudest_hz / hz), 0.0f, 0.1f);
            }
        }
    }

    SUBCASE("tap ignores audio unless kept active") {
        SpectrumTap tap;
        write_sine(tap, 1000, 48000);
        CHECK_EQ(tap.write_index.Load(LoadMemoryOrder::Relaxed), 0u);
    }

    SUBCASE("EQ effect taps the sound before and after its bands") {
        Eq eq;
        clap_host_t const host {};
        AudioProcessingContext const context {.sample_rate = 48000, .host = host};
        for (auto const band_index : Range(k_num_eq_bands))
            eq.eq_bands.OnParamChange(band_index,
                                      {
                                          .freq_hz = 1000.0f,
                                          .resonance_linear = 0.0f,
                                          .gain_db = band_index == 0 ? -12.0f : 0.0f,
                                          .new_type = param_values::EqType::Peak,
                                      },
                                      context.sample_rate);

        auto const post_minus_pre_db = [&](bool on) {
            eq.bypass_mix = on ? 1.0f : 0.0f;
            eq.spectrum_taps.pre.KeepActive();
            eq.spectrum_taps.post.KeepActive();
            Array<f32x2, 256> block;
            usize frame_index = 0;
            for (auto const _ : Range(SpectrumTap::k_capacity / block.size)) {
                for (auto& frame : block)
                    frame = Sin(k_tau<f32> * (f32)Fmod((f64)frame_index++ / 48.0, 1.0));
                eq.ProcessBlock(block, context, nullptr);
            }

            auto const level_at_1k = [&](SpectrumTap const& tap) {
                auto const levels = PointLevelsDb(analyser, tap, freq_info);
                f32 loudest = k_floor_db;
                for (auto const level : levels)
                    loudest = Max(loudest, level);
                return loudest;
            };
            return level_at_1k(eq.spectrum_taps.post) - level_at_1k(eq.spectrum_taps.pre);
        };

        CHECK_APPROX_EQ(post_minus_pre_db(false), 0.0f, 0.1f);
        CHECK_APPROX_EQ(post_minus_pre_db(true), -12.0f, 0.5f);
    }

    SUBCASE("display shows audio and then decays to nothing") {
        SpectrumTap tap;
        SpectrumDisplayState state;
        auto now = TimePoint::Now();
        auto const update = [&]() {
            now = now + (1.0 / 60.0);
            return UpdateSpectrum(analyser, state, tap, freq_info, now);
        };

        CHECK(!update());
        write_sine(tap, 1000, 48000);
        for (auto const _ : Range(10))
            CHECK(update());

        f32 loudest = k_floor_db;
        for (auto const level : state.smoothed_db)
            loudest = Max(loudest, level);
        CHECK_APPROX_EQ(loudest, 0.0f, 2.0f);

        for (auto const _ : Range(180))
            update();
        CHECK(!update());
    }

    return k_success;
}

TEST_REGISTRATION(RegisterSpectrumTests) { REGISTER_TEST(TestSpectrum); }
