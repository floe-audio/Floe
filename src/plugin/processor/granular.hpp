// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "foundation/foundation.hpp"

#include "common_infrastructure/descriptors/param_descriptors.hpp"

#include "processing_utils/filters.hpp"
#include "sample_processing.hpp"

constexpr u32 k_max_grains_per_voice = 150;

constexpr u32 k_grain_steal_threshold = k_max_grains_per_voice * 3 / 4;
constexpr f32 k_grain_steal_fadeout_ms = 5.0f;

// One grain stream per layer, with each grain handed to one of the layer's voices, so a chord has the same
// grain density as a single note.
struct SharedGrainClock {
    f32 phase_01 {};
    u32x4 random_seed {1, 2, 3, 4};
};

inline bool IsGranular(param_values::PlayMode mode) {
    switch (mode) {
        case param_values::PlayMode::Standard: return false;
        case param_values::PlayMode::GranularPlayback: return true;
        case param_values::PlayMode::GranularFixed: return true;
        case param_values::PlayMode::Count: return false;
    }
    return false;
}

inline String HarmonyIntervalName(int semitones, ArenaAllocator& arena) {
    // Interval names for semitones 1-12 (positive direction)
    constexpr Array k_interval_names = {
        "Min 2nd"_s, // 1
        "Maj 2nd"_s, // 2
        "Min 3rd"_s, // 3
        "Maj 3rd"_s, // 4
        "Perfect 4th"_s, // 5
        "Tritone"_s, // 6
        "Perfect 5th"_s, // 7
        "Min 6th"_s, // 8
        "Maj 6th"_s, // 9
        "Min 7th"_s, // 10
        "Maj 7th"_s, // 11
        "Octave"_s, // 12
    };

    auto const abs_semi = Abs(semitones);
    auto const sign = semitones > 0 ? "+"_s : ""_s;

    if (abs_semi >= 1 && abs_semi <= 12)
        return fmt::Format(arena, "{}{} {}", sign, semitones, k_interval_names[(usize)(abs_semi - 1)]);
    return fmt::Format(arena, "{}{}", sign, semitones);
}

constexpr HarmonyIntervalsBitset MakeHarmonyPreset(Span<int const> semitones_from_root = {}) {
    HarmonyIntervalsBitset result {};
    result.Set(k_harmony_interval_centre_bit);
    for (auto const s : semitones_from_root)
        result.Set(HarmonyIntervalBitIndex(s));
    return result;
}

constexpr HarmonyIntervalsBitset MakeHarmonyPresetRange(int min_semitone, int max_semitone) {
    HarmonyIntervalsBitset result {};
    result.Set(k_harmony_interval_centre_bit);
    for (int s = min_semitone; s <= max_semitone; ++s)
        if (s != 0) result.Set(HarmonyIntervalBitIndex(s));
    return result;
}

struct HarmonyPreset {
    String name;
    String tooltip;
    HarmonyIntervalsBitset intervals;
    bool divider_before = false;
};

// clang-format off
constexpr Array k_harmony_presets = {
    HarmonyPreset {"None"_s,            "Clear all intervals"_s,                                     MakeHarmonyPreset({})},

    HarmonyPreset {"Octave"_s,          "Octave above"_s,                                            MakeHarmonyPreset(Array {12}),               true},
    HarmonyPreset {"Octaves"_s,         "Octave above and below"_s,                                  MakeHarmonyPreset(Array {-12, 12})},
    HarmonyPreset {"Wide Octaves"_s,    "Two octaves above and below"_s,                             MakeHarmonyPreset(Array {-24, -12, 12, 24})},
    HarmonyPreset {"Sub + Octave"_s,    "Octave above with deep sub three octaves below"_s,          MakeHarmonyPreset(Array {12, -36})},

    HarmonyPreset {"Fifth"_s,           "Perfect 5th above"_s,                                       MakeHarmonyPreset(Array {7}),                true},
    HarmonyPreset {"Fifths"_s,          "Perfect 5th above, doubled an octave lower"_s,              MakeHarmonyPreset(Array {-5, 7})},
    HarmonyPreset {"Power Chord"_s,     "Root + 5th + octave"_s,                                     MakeHarmonyPreset(Array {7, 12})},

    HarmonyPreset {"Major Triad"_s,     "Root + major 3rd + 5th"_s,                                  MakeHarmonyPreset(Array {4, 7}),             true},
    HarmonyPreset {"Minor Triad"_s,     "Root + minor 3rd + 5th"_s,                                  MakeHarmonyPreset(Array {3, 7})},
    HarmonyPreset {"Pentatonic"_s,      "Major pentatonic scale intervals"_s,                        MakeHarmonyPreset(Array {2, 4, 7, 9, 12})},

    HarmonyPreset {"Whole Tone"_s,      "Whole tone scale: dreamy, ambiguous"_s,                     MakeHarmonyPreset(Array {2, 4, 6, 8, 10, 12}), true},
    HarmonyPreset {"Chromatic"_s,       "All 12 semitones within one octave"_s,                      MakeHarmonyPreset(Array {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12})},
    HarmonyPreset {"Dissonant"_s,       "Minor 2nd + tritone + minor 7th"_s,                         MakeHarmonyPreset(Array {1, 6, 10})},
    HarmonyPreset {"Cluster"_s,         "Dense semitone cluster around root"_s,                      MakeHarmonyPreset(Array {-3, -2, -1, 1, 2, 3})},
    HarmonyPreset {"Jagged"_s,          "Repeating semitone-tone pattern across two octaves"_s,      MakeHarmonyPreset(Array {1, 3, 4, 6, 7, 9, 10, 12, 13, 15, 16, 18, 19, 21, 22, 24})},
    HarmonyPreset {"Dense"_s,           "Every semitone within one octave above and below"_s,        MakeHarmonyPresetRange(-12, 12)},
    HarmonyPreset {"All"_s,             "Every interval selected"_s,                                 MakeHarmonyPresetRange(-48, 48)},
};
// clang-format on

inline String HarmonyIntervalsLabel(HarmonyIntervalsBitset const& intervals, ArenaAllocator& arena) {
    // Check if the intervals match a named preset
    for (auto const& preset : k_harmony_presets)
        if (intervals == preset.intervals) return preset.name;

    // Count set bits excluding the unison bit
    auto non_unison = intervals;
    non_unison.Clear(k_harmony_interval_centre_bit);
    auto const num_set = non_unison.NumSet();

    if (num_set == 0) return "None"_s;

    if (num_set >= 5) return fmt::Format(arena, "{} intervals", num_set);

    // 1-4 intervals: list them
    Array<char, 64> label_storage;
    FixedWriter label {label_storage};
    non_unison.ForEachSetBit([&](usize bit) {
        auto const semitones = HarmonyIntervalSemitones(bit);
        auto _ = fmt::FormatToWriter(label.writer,
                                     "{}{}{}",
                                     label.writer.buffer_used ? ", "_s : ""_s,
                                     semitones > 0 ? "+"_s : ""_s,
                                     semitones);
    });
    return arena.Clone(label.WrittenString());
}

struct Grain {
    PlayHead playhead {};
    f64 detune_ratio {1}; // pitch multiplier, assigned randomly at grain spawn

    // Envelope phase: advances from 0→1 over the grain's lifetime. Using f32 avoids
    // per-sample u32→f32 casts in the hot loop and enables branchless processing.
    f32 env_phase {};
    f32 env_phase_inc {}; // = 1.0f / duration_samples, pre-computed at spawn

    f32 pan_pos {}; // -1 (left) to +1 (right), assigned randomly at grain spawn
    f32 amp {1.0f}; // subtle random amplitude jitter per grain
    u8 source_index {};

    // Steal fade: starts at 1.0 and decreases towards 0 when the grain is being stolen.
    // steal_fade_dec is 0 for non-stealing grains, making the subtraction a branchless no-op.
    // When steal_fade reaches 0 the grain is deactivated.
    f32 steal_fade {1.0f};
    f32 steal_fade_dec {};

    bool IsStealing() const { return steal_fade_dec > 0.0f; }
};

struct GrainPool {
    void DeactivateAllGrains() {
        active_grains.ClearAll();
        for (auto& c : spawn_counters)
            c = 0;
        num_active_non_stealing = 0;
    }

    void Reset(f32 sample_rate) {
        DeactivateAllGrains();
        steal_fade_dec_value = 1.0f / Max(1.0f, k_grain_steal_fadeout_ms * 0.001f * sample_rate);
        smoothing_smoother.Reset();
    }

    Array<Grain, k_max_grains_per_voice> grains {};

    // Which slots of 'grains' are in use. Kept separate from the grains so that finding the active ones
    // doesn't touch every slot.
    Bitset<k_max_grains_per_voice> active_grains {};

    Array<u32, k_max_num_voice_sound_sources> spawn_counters {};

    // Per-sample decrement applied to Grain::steal_fade when a grain is being stolen.
    // Pre-computed from k_grain_steal_fadeout_ms and the sample rate.
    f32 steal_fade_dec_value {};

    // Cached count of grains that are active and not being stolen. Maintained
    // incrementally to avoid scanning all grain slots every sample.
    u32 num_active_non_stealing {};

    // Low-pass filter to smooth the granular smoothing parameter, preventing clicks when
    // the user adjusts the knob while grains are playing.
    OnePoleLowPassFilter<f32> smoothing_smoother {};
};
