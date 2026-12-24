// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "param_descriptors.hpp"

#include <vitfx/wrapper.hpp>

#include "base/foundation/foundation.hpp"
#include "base/testing/test_framework.hpp"

#include "shared/audio/audio_utils.hpp"

Span<String const> ParameterMenuItems(ParamIndex param_index) {
    auto const& param = k_param_descriptors[ToInt(param_index)];
    ASSERT_EQ(param.value_type, ParamValueType::Menu);
    return MenuItems(param.menu_type);
}

Optional<String> ParameterMenuItemDescription(ParamIndex param_index, u32 item_index) {
    auto const& param = k_param_descriptors[ToInt(param_index)];
    ASSERT_EQ(param.value_type, ParamValueType::Menu);
    switch (param.menu_type) {
        case ParamDescriptor::MenuType::LayerFilterType:
            return LayerFilterTypeDescription((param_values::LayerFilterType)item_index);
        case ParamDescriptor::MenuType::LfoShape: {
            auto const description = LfoShapeDescription((param_values::LfoShape)item_index);
            return description.size ? Optional<String> {description} : k_nullopt;
        }
        case ParamDescriptor::MenuType::LfoDestination:
            return LfoDestinationDescription((param_values::LfoDestination)item_index);
        case ParamDescriptor::MenuType::LfoRestartMode:
            return LfoRestartModeDescription((param_values::LfoRestartMode)item_index);
        case ParamDescriptor::MenuType::ArpNoteOrder: {
            auto const description = ArpNoteOrderDescription((param_values::ArpNoteOrder)item_index);
            return description.size ? Optional<String> {description} : k_nullopt;
        }
        case ParamDescriptor::MenuType::MonophonicMode:
            return MonophonicModeDescription((param_values::MonophonicMode)item_index);
        case ParamDescriptor::MenuType::StereoWidenMode:
            return StereoWidenModeDescription((param_values::StereoWidenMode)item_index);
        case ParamDescriptor::MenuType::DelayMode:
            return DelayModeDescription((param_values::DelayMode)item_index);
        case ParamDescriptor::MenuType::MpeDestination: {
            auto const description = MpeDestinationDescription((param_values::MpeDestination)item_index);
            return description.size ? Optional<String> {description} : k_nullopt;
        }
        case ParamDescriptor::MenuType::GranularVariationMode:
            return GranularVariationModeDescription((param_values::VariationMode)item_index);
        case ParamDescriptor::MenuType::LfoVariationMode:
            return LfoVariationModeDescription((param_values::VariationMode)item_index);
        case ParamDescriptor::MenuType::ArpOctavePolyrate: {
            auto const description =
                ArpOctavePolyrateDescription((param_values::ArpOctavePolyrate)item_index);
            return description.size ? Optional<String> {description} : k_nullopt;
        }
        default: return k_nullopt;
    }
}

static f32 HzToSemitones(f32 hz) { return (12.0f * Log2(hz / 440.0f)) + 69.0f; }
static f32 SemitonesToHz(f32 semitones) { return 440.0f * Exp2((semitones - 69.0f) / 12.0f); }

Optional<f32> ParamDescriptor::StringToLinearValue(String str,
                                                   Optional<bool> show_cutoff_in_semitones) const {
    str = WhitespaceStripped(str);

    // flags.cutoff_frequency params can be displayed/parsed as Hz or a note name independently of their
    // native storage format, driven by the "show filter/EQ cutoff in semitones" preference.
    if (flags.cutoff_frequency && show_cutoff_in_semitones) {
        f32 hz;
        if (*show_cutoff_in_semitones) {
            f32 note_number;
            if (auto const midi_note = MidiNoteFromName(str)) {
                note_number = (f32)*midi_note;
            } else {
                auto const opt_value = ParseFloat(str);
                if (!opt_value) return k_nullopt;
                note_number = (f32)*opt_value;
            }
            hz = SemitonesToHz(note_number);
        } else {
            usize num_chars_read = 0;
            auto const opt_value = ParseFloat(str, &num_chars_read);
            if (!opt_value) return k_nullopt;
            auto const suffix = WhitespaceStripped(str.SubSpan(num_chars_read));
            hz = (f32)*opt_value;
            if (StartsWithCaseInsensitiveAscii(suffix, "k"_s)) hz *= 1000.0f;
        }

        auto const native_value = display_format == ParamDisplayFormat::Semitones ? HzToSemitones(hz) : hz;
        return LineariseValue(native_value, true);
    }

    switch (display_format) {
        case ParamDisplayFormat::Float2dp: break;
        case ParamDisplayFormat::None: {
            switch (value_type) {
                case ParamValueType::Float: {
                    break;
                }
                case ParamValueType::Menu: {
                    auto const items = ParameterMenuItems(ParamIdToIndex(id).Value());
                    for (auto [menu_index, menu_item] : Enumerate(items))
                        if (IsEqualToCaseInsensitiveAscii(str, menu_item)) return (f32)menu_index;
                    break;
                }
                case ParamValueType::Bool: {
                    if (IsEqualToCaseInsensitiveAscii(str, "on"_s) || str == "1"_s) return 1.0f;
                    if (IsEqualToCaseInsensitiveAscii(str, "off"_s) || str == "0"_s) return 0.0f;
                    break;
                }
                case ParamValueType::Int: {
                    break;
                }
            }
            break;
        }
        case ParamDisplayFormat::Percent:
        case ParamDisplayFormat::Percent2dp: {
            if (auto const opt_value = ParseFloat(str)) return LineariseValue((f32)*opt_value / 100.0f, true);
            break;
        }
        case ParamDisplayFormat::Pan: {
            usize num_chars_read = 0;
            if (auto const opt_value = ParseFloat(str, &num_chars_read)) {
                auto const val = opt_value.Value();
                auto const suffix = WhitespaceStripped(str.SubSpan(num_chars_read));
                bool right = true;
                if (StartsWithCaseInsensitiveAscii(suffix, "L"_s)) right = false;

                if (right)
                    return LineariseValue((f32)val / 100.0f, true);
                else
                    return LineariseValue(-(f32)val / 100.0f, true);
            }
            break;
        }
        case ParamDisplayFormat::SinevibesFilter: {
            if (IsEqualToCaseInsensitiveAscii(str, "off"_s)) return 0.0f;

            auto const lo_prefix = "lo-cut"_s;
            auto const hi_prefix = "hi-cut"_s;
            if (StartsWithCaseInsensitiveAscii(str, lo_prefix)) {
                str.RemovePrefix(lo_prefix.size);
                if (auto const opt_value = ParseFloat(str))
                    return LineariseValue(-(f32)*opt_value / 100.0f, true);
            } else if (StartsWithCaseInsensitiveAscii(str, hi_prefix)) {
                str.RemovePrefix(hi_prefix.size);
                if (auto const opt_value = ParseFloat(str))
                    return LineariseValue((f32)*opt_value / 100.0f, true);
            }
            break;
        }
        case ParamDisplayFormat::Ms: {
            usize num_chars_read = 0;
            if (auto const opt_value = ParseFloat(str, &num_chars_read)) {
                auto suffix = WhitespaceStripped(str.SubSpan(num_chars_read));

                auto value = (f32)*opt_value;
                if (StartsWithCaseInsensitiveAscii(suffix, "s"_s)) value *= 1000.0f;

                return LineariseValue(value, true);
            }
            break;
        }
        case ParamDisplayFormat::VolumeAmp: {
            if (str == "-\u221E"_s) return 0.0f;
            if (auto const opt_value = ParseFloat(str)) {
                auto const amp = DbToAmp((f32)*opt_value);
                return LineariseValue(amp, true);
            }
            break;
        }
        case ParamDisplayFormat::Hz: {
            usize num_chars_read = 0;
            if (auto const opt_value = ParseFloat(str, &num_chars_read)) {
                auto suffix = WhitespaceStripped(str.SubSpan(num_chars_read));

                auto value = (f32)*opt_value;
                if (StartsWithCaseInsensitiveAscii(suffix, "k"_s)) value *= 1000.0f;

                return LineariseValue(value, true);
            }
            break;
        }
        case ParamDisplayFormat::VolumeDbRange: {
            if (auto const opt_value = ParseFloat(str)) {
                auto const val = opt_value.Value();
                return LineariseValue((f32)val, true);
            }
            break;
        }
        case ParamDisplayFormat::Cents: {
            break;
        }
        case ParamDisplayFormat::Semitones: {
            break;
        }
        case ParamDisplayFormat::Ratio: {
            break;
        }
        case ParamDisplayFormat::CompressorAttackMs:
        case ParamDisplayFormat::CompressorReleaseMs: {
            usize num_chars_read = 0;
            if (auto const opt_value = ParseFloat(str, &num_chars_read)) {
                auto suffix = WhitespaceStripped(str.SubSpan(num_chars_read));
                auto ms = (f32)*opt_value;
                if (StartsWithCaseInsensitiveAscii(suffix, "s"_s)) ms *= 1000.0f;
                auto const p = (display_format == ParamDisplayFormat::CompressorAttackMs)
                                   ? vitfx::compressor::AttackMsToParam(ms)
                                   : vitfx::compressor::ReleaseMsToParam(ms);
                return LineariseValue(p, true);
            }
            break;
        }
    }

    if (auto const opt_value = ParseFloat(str)) return LineariseValue((f32)*opt_value, true);
    return {};
}

static bool NumberStartsWithNegativeZero(String str) {
    if (str[0] == '-') {
        usize zero_end_index = 1;
        for (auto const i : ::Range(1uz, str.size))
            if (str[i] == '0' || str[i] == '.')
                zero_end_index++;
            else
                break;
        if (zero_end_index == str.size || str[zero_end_index] == ' ') return true;
    }
    return false;
}

TEST_CASE(TestNumberStartsWithNegativeZero) {
    CHECK(NumberStartsWithNegativeZero("-0"_s));
    CHECK(NumberStartsWithNegativeZero("-0.0"_s));
    CHECK(NumberStartsWithNegativeZero("-0.000"_s));
    CHECK(NumberStartsWithNegativeZero("-0.000 "_s));
    CHECK(NumberStartsWithNegativeZero("-0.000  "_s));
    CHECK(NumberStartsWithNegativeZero("-0.000 1"_s));
    CHECK(!NumberStartsWithNegativeZero("-0.0001"_s));
    CHECK(!NumberStartsWithNegativeZero("-0.0001 "_s));
    CHECK(!NumberStartsWithNegativeZero("-0.0001  "_s));
    return k_success;
}

String ParamDescriptor::LinearValueToString(Span<char> buffer,
                                            f32 linear_value,
                                            ParamValueToStringOptions options) const {
    String result;
    auto const value = ProjectValue(linear_value);

    // In full-precision mode, "{.N}" becomes enough decimal places for about 7 significant figures - the
    // precision of an f32.
    auto const format_to_buffer = [&](String format_string, auto const&... args) -> String {
        usize size = 0;
        FormatAdvanceTruncating(size, buffer, format_string, args...);
        return {buffer.data, size};
    };
    auto const format = [&](String format_string, f32 number) -> String {
        if (!options.full_precision) return format_to_buffer(format_string, number);
        auto const decimal_places = number == 0 ? 6 : Clamp(6 - (int)Floor(Log10(Abs(number))), 0, 9);
        Array<char, 32> full_precision_format_storage;
        FixedWriter full_precision_format {full_precision_format_storage};
        for (usize index = 0; index < format_string.size; ++index) {
            full_precision_format.AppendChar(format_string[index]);
            if (index >= 1 && format_string[index - 1] == '{' && format_string[index] == '.' &&
                index + 1 < format_string.size && IsDigit(format_string[index + 1])) {
                full_precision_format.AppendChar((char)('0' + decimal_places));
                ++index;
            }
        }
        return format_to_buffer(full_precision_format.WrittenString(), number);
    };

    // Values this close to zero display as "0", "Off", etc.
    auto const in_zero_snap_zone = [&](f32 scaled_value) {
        if (options.full_precision) return scaled_value == 0;
        return scaled_value > -0.5f && scaled_value < 0.5f;
    };

    if (flags.cutoff_frequency && options.show_cutoff_in_semitones) {
        auto const hz = display_format == ParamDisplayFormat::Semitones ? SemitonesToHz(value) : value;
        if (*options.show_cutoff_in_semitones) {
            auto const note_number = RoundPositiveFloat(HzToSemitones(hz));
            result = format_to_buffer("{} (note {})", NoteName(note_number), note_number);
        } else if (RoundPositiveFloat(hz) >= 1000)
            result = format("{.1} kHz", hz / 1000);
        else
            result = format("{.0} Hz", hz);

        if (NumberStartsWithNegativeZero(result)) result.RemovePrefix(1);
        return result;
    }

    switch (display_format) {
        case ParamDisplayFormat::Float2dp: {
            result = format("{.2}", value);
            break;
        }
        case ParamDisplayFormat::None: {
            switch (value_type) {
                case ParamValueType::Float: {
                    result = format("{.1}", value);
                    break;
                }
                case ParamValueType::Menu: {
                    result = ParameterMenuItems(
                        ParamIdToIndex(id).Value())[CheckedCast<u32>(ParamToInt<u32>(linear_value))];
                    break;
                }
                case ParamValueType::Bool: {
                    result = (value >= 0.5f) ? "On"_s : "Off"_s;
                    break;
                }
                case ParamValueType::Int: {
                    result = format_to_buffer("{}", ParamToInt<int>(linear_value));
                    break;
                }
            }
            break;
        }
        case ParamDisplayFormat::Percent: {
            result = format("{.1}%", value * 100.0f);
            break;
        }
        case ParamDisplayFormat::Percent2dp: {
            result = format("{.2}%", value * 100.0f);
            break;
        }
        case ParamDisplayFormat::Pan: {
            auto const scaled_value = value * 100.0f;
            if (in_zero_snap_zone(scaled_value))
                result = "0"_s;
            else if (scaled_value < 0)
                result = format("{.0} L", -scaled_value);
            else
                result = format("{.0} R", scaled_value);
            break;
        }
        case ParamDisplayFormat::SinevibesFilter: {
            auto const scaled_value = value * 100.0f;
            if (in_zero_snap_zone(scaled_value))
                result = "Off"_s;
            else if (scaled_value < 0)
                result = format("Lo-cut {.0}%", -scaled_value);
            else
                result = format("Hi-cut {.0}%", scaled_value);
            break;
        }
        case ParamDisplayFormat::Ms: {
            if (RoundPositiveFloat(value) >= 1000)
                result = format("{.1} s", value / 1000);
            else if (value < 20)
                result = format("{.2} ms", value);
            else
                result = format("{.0} ms", value);
            break;
        }
        case ParamDisplayFormat::VolumeAmp: {
            if (value > k_silence_amp_80) {
                result = format("{.1} dB", AmpToDb(value));
                break;
            } else
                result = "-\u221E"_s;
            break;
        }
        case ParamDisplayFormat::Hz: {
            if (RoundPositiveFloat(value) >= 1000)
                result = format("{.1} kHz", value / 1000);
            else if (projection->range.min < 0.01f && value < 0.01f)
                result = format("{.6} Hz", value);
            else if (projection->range.min < 0.01f && value < 0.5f)
                result = format("{.3} Hz", value);
            else if (value < 0.5f)
                result = format("{.2} Hz", value);
            else if (projection->range.Delta() > 100)
                result = format("{.0} Hz", value);
            else
                result = format("{.1} Hz", value);
            break;
        }
        case ParamDisplayFormat::VolumeDbRange: {
            result = format("{.1} dB", value);
            break;
        }
        case ParamDisplayFormat::Cents: {
            result = format("{.0} cents", value);
            break;
        }
        case ParamDisplayFormat::Semitones: {
            result = format("{.0} semitones", value);
            break;
        }
        case ParamDisplayFormat::Ratio: {
            result = format("{.2} : 1", value);
            break;
        }
        case ParamDisplayFormat::CompressorAttackMs:
        case ParamDisplayFormat::CompressorReleaseMs: {
            auto const ms = (display_format == ParamDisplayFormat::CompressorAttackMs)
                                ? vitfx::compressor::AttackParamToMs(value)
                                : vitfx::compressor::ReleaseParamToMs(value);
            if (RoundPositiveFloat(ms) >= 1000)
                result = format("{.1} s", ms / 1000);
            else if (ms < 10)
                result = format("{.2} ms", ms);
            else
                result = format("{.0} ms", ms);
            break;
        }
    }

    if (!result.size) result = format("{.1}", value);

    if (NumberStartsWithNegativeZero(result)) result.RemovePrefix(1);

    return result;
}

bool IsParamCurrentlyRelevant(ParamIndex index, StaticSpan<f32 const, k_num_parameters> linear_param_values) {
    auto const linear = [&](ParamIndex i) { return linear_param_values[ToInt(i)]; };
    auto const layer_linear = [&](u32 layer, LayerParamIndex p) {
        return linear_param_values[ToInt(ParamIndexFromLayerParamIndex(layer, p))];
    };
    auto const is_on = [&](ParamIndex i) { return ParamToBool(linear(i)); };
    auto const layer_is_on = [&](u32 layer, LayerParamIndex p) {
        return ParamToBool(layer_linear(layer, p));
    };

    if (k_param_descriptors[ToInt(index)].flags.legacy) return false;

    if (auto const layer_info = LayerParamIndexAndLayerFor(index)) {
        auto const lp = layer_info->param;
        auto const ln = layer_info->layer_num;

        auto const play_mode =
            ParamToInt<param_values::PlayMode>(layer_linear(ln, LayerParamIndex::PlayMode));
        auto const is_granular = play_mode == param_values::PlayMode::GranularPlayback ||
                                 play_mode == param_values::PlayMode::GranularFixed;
        auto const lfo_is_random_shape = [&](u32 layer) {
            return layer_is_on(layer, LayerParamIndex::LfoOn) &&
                   param_values::LfoShapeIsRandom(
                       ParamToInt<param_values::LfoShape>(layer_linear(layer, LayerParamIndex::LfoShape)));
        };

        switch (lp) {
            case LayerParamIndex::Volume:
            case LayerParamIndex::Mute:
            case LayerParamIndex::Solo:
            case LayerParamIndex::Pan:
            case LayerParamIndex::StereoWidth:
            case LayerParamIndex::TuneCents:
            case LayerParamIndex::TuneSemitone:
            case LayerParamIndex::Reverse:
            case LayerParamIndex::VolEnvOn:
            case LayerParamIndex::FilterOn:
            case LayerParamIndex::LfoOn:
            case LayerParamIndex::EqOn:
            case LayerParamIndex::Keytrack:
            case LayerParamIndex::MonophonicMode:
            case LayerParamIndex::MidiTranspose:
            case LayerParamIndex::PitchBendRange:
            case LayerParamIndex::KeyRangeLow:
            case LayerParamIndex::KeyRangeHigh:
            case LayerParamIndex::KeyRangeLowFade:
            case LayerParamIndex::KeyRangeHighFade:
            case LayerParamIndex::PlayMode:
            case LayerParamIndex::ArpOn: return true;

            case LayerParamIndex::LoopMode:
            case LayerParamIndex::SampleOffset: return play_mode != param_values::PlayMode::GranularFixed;

            case LayerParamIndex::LoopStart:
            case LayerParamIndex::LoopEnd:
            case LayerParamIndex::LoopCrossfade: {
                if (play_mode == param_values::PlayMode::GranularFixed) return false;
                auto const loop_mode =
                    ParamToInt<param_values::LoopMode>(layer_linear(ln, LayerParamIndex::LoopMode));
                return loop_mode != param_values::LoopMode::None;
            }

            case LayerParamIndex::VolumeAttack:
            case LayerParamIndex::VolumeDecay:
            case LayerParamIndex::VolumeSustain:
            case LayerParamIndex::VolumeRelease: return layer_is_on(ln, LayerParamIndex::VolEnvOn);

            case LayerParamIndex::FilterCutoff:
            case LayerParamIndex::FilterResonance:
            case LayerParamIndex::FilterType:
            case LayerParamIndex::FilterEnvAmount: return layer_is_on(ln, LayerParamIndex::FilterOn);

            case LayerParamIndex::FilterAttack:
            case LayerParamIndex::FilterDecay:
            case LayerParamIndex::FilterSustain:
            case LayerParamIndex::FilterRelease:
                return layer_is_on(ln, LayerParamIndex::FilterOn) &&
                       layer_linear(ln, LayerParamIndex::FilterEnvAmount) != 0;

            case LayerParamIndex::LfoRestart:
            case LayerParamIndex::LfoAmount:
            case LayerParamIndex::LfoSyncSwitch:
            case LayerParamIndex::LfoShape:
            case LayerParamIndex::LfoDestination: return layer_is_on(ln, LayerParamIndex::LfoOn);

            case LayerParamIndex::LfoVariationMode: return lfo_is_random_shape(ln);
            case LayerParamIndex::LfoSeed:
                return lfo_is_random_shape(ln) && ParamToInt<param_values::VariationMode>(
                                                      layer_linear(ln, LayerParamIndex::LfoVariationMode)) !=
                                                      param_values::VariationMode::DifferentOnEveryNote;

            case LayerParamIndex::LfoRateTempoSynced:
                return layer_is_on(ln, LayerParamIndex::LfoOn) &&
                       layer_is_on(ln, LayerParamIndex::LfoSyncSwitch);
            case LayerParamIndex::LfoRateHz:
                return layer_is_on(ln, LayerParamIndex::LfoOn) &&
                       !layer_is_on(ln, LayerParamIndex::LfoSyncSwitch);

            case LayerParamIndex::EqFreq1:
            case LayerParamIndex::EqResonance1:
            case LayerParamIndex::EqType1:
            case LayerParamIndex::EqFreq2:
            case LayerParamIndex::EqResonance2:
            case LayerParamIndex::EqType2:
            case LayerParamIndex::EqFreq3:
            case LayerParamIndex::EqResonance3:
            case LayerParamIndex::EqType3: return layer_is_on(ln, LayerParamIndex::EqOn);

            case LayerParamIndex::EqGain1:
                return layer_is_on(ln, LayerParamIndex::EqOn) &&
                       param_values::EqTypeUsesGain(
                           ParamToInt<param_values::EqType>(layer_linear(ln, LayerParamIndex::EqType1)));
            case LayerParamIndex::EqGain2:
                return layer_is_on(ln, LayerParamIndex::EqOn) &&
                       param_values::EqTypeUsesGain(
                           ParamToInt<param_values::EqType>(layer_linear(ln, LayerParamIndex::EqType2)));
            case LayerParamIndex::EqGain3:
                return layer_is_on(ln, LayerParamIndex::EqOn) &&
                       param_values::EqTypeUsesGain(
                           ParamToInt<param_values::EqType>(layer_linear(ln, LayerParamIndex::EqType3)));

            case LayerParamIndex::GranularSpeed: return play_mode == param_values::PlayMode::GranularPlayback;
            case LayerParamIndex::GranularPosition: return play_mode == param_values::PlayMode::GranularFixed;
            case LayerParamIndex::GranularDensity:
            case LayerParamIndex::GranularLength:
            case LayerParamIndex::GranularSpread:
            case LayerParamIndex::GranularSmoothing:
            case LayerParamIndex::GranularRandomPan:
            case LayerParamIndex::GranularRandomDetune:
            case LayerParamIndex::GranularRandomDirection:
            case LayerParamIndex::GranularHarmony:
            case LayerParamIndex::GranularVariationMode:
            case LayerParamIndex::GranularShareGrains: return is_granular;
            case LayerParamIndex::GranularSeed:
                return is_granular && ParamToInt<param_values::VariationMode>(
                                          layer_linear(ln, LayerParamIndex::GranularVariationMode)) !=
                                          param_values::VariationMode::DifferentOnEveryNote;

            case LayerParamIndex::ArpMode:
            case LayerParamIndex::ArpNoteOrder:
            case LayerParamIndex::ArpTriggerMode:
            case LayerParamIndex::ArpRate:
            case LayerParamIndex::ArpAutoRate:
            case LayerParamIndex::ArpLength:
            case LayerParamIndex::ArpHumanise:
            case LayerParamIndex::ArpOctavePolyrate:
            case LayerParamIndex::ArpOneShot: return layer_is_on(ln, LayerParamIndex::ArpOn);

            case LayerParamIndex::LegatoTime:
                return ParamToInt<param_values::MonophonicMode>(
                           layer_linear(ln, LayerParamIndex::MonophonicMode)) ==
                       param_values::MonophonicMode::Legato;

            case LayerParamIndex::MpePressDestination:
            case LayerParamIndex::MpeSlideDestination: return true;
            case LayerParamIndex::MpePressAmount:
                return ParamToInt<param_values::MpeDestination>(
                           layer_linear(ln, LayerParamIndex::MpePressDestination)) !=
                       param_values::MpeDestination::Off;
            case LayerParamIndex::MpeSlideAmount:
                return ParamToInt<param_values::MpeDestination>(
                           layer_linear(ln, LayerParamIndex::MpeSlideDestination)) !=
                       param_values::MpeDestination::Off;

            case LayerParamIndex::LegacyTuneSemitone:
            case LayerParamIndex::LegacyFilterCutoff:
            case LayerParamIndex::LegacyFilterResonance:
            case LayerParamIndex::LegacyFilterType:
            case LayerParamIndex::LegacyLfoShape:
            case LayerParamIndex::LegacyLfoDestination:
            case LayerParamIndex::LegacyLfoShapeV2:
            case LayerParamIndex::LegacyEqFreq1:
            case LayerParamIndex::LegacyEqResonance1:
            case LayerParamIndex::LegacyEqType1:
            case LayerParamIndex::LegacyEqFreq2:
            case LayerParamIndex::LegacyEqResonance2:
            case LayerParamIndex::LegacyEqType2:
            case LayerParamIndex::LegacyEqFreq3:
            case LayerParamIndex::LegacyVelocityMapping:
            case LayerParamIndex::LegacyLfoRateTempoSynced:
            case LayerParamIndex::LegacyArpRate:
            case LayerParamIndex::LegacyMonophonicBool:
            case LayerParamIndex::LegacyMonophonicMode: return false;

            case LayerParamIndex::Count: PanicIfReached();
        }
        PanicIfReached();
    }

    switch (index) {
        case ParamIndex::MasterVolume:
        case ParamIndex::MasterTimbre:
        case ParamIndex::MasterTimbre2:
        case ParamIndex::Macro1:
        case ParamIndex::Macro2:
        case ParamIndex::Macro3:
        case ParamIndex::Macro4:
        case ParamIndex::Macro5:
        case ParamIndex::Macro6:
        case ParamIndex::Macro7:
        case ParamIndex::Macro8:
        case ParamIndex::Macro9:
        case ParamIndex::Macro10:
        case ParamIndex::Macro11:
        case ParamIndex::Macro12:
        case ParamIndex::Macro13:
        case ParamIndex::Macro14:
        case ParamIndex::Macro15:
        case ParamIndex::Macro16:
        case ParamIndex::DistortionOn:
        case ParamIndex::BitCrushOn:
        case ParamIndex::CompressorOn:
        case ParamIndex::FilterOn:
        case ParamIndex::StereoWidenOn:
        case ParamIndex::ChorusOn:
        case ParamIndex::DelayOn:
        case ParamIndex::PhaserOn:
        case ParamIndex::EqOn:
        case ParamIndex::ConvolutionReverbOn:
        case ParamIndex::ReverbOn:
        case ParamIndex::LimiterOn: return true;

        case ParamIndex::DistortionType:
        case ParamIndex::DistortionDrive:
        case ParamIndex::DistortionPunish:
        case ParamIndex::DistortionTilt:
        case ParamIndex::DistortionGain:
        case ParamIndex::DistortionAutoGain:
        case ParamIndex::DistortionMix: return is_on(ParamIndex::DistortionOn);

        case ParamIndex::BitCrushBits:
        case ParamIndex::BitCrushBitRate:
        case ParamIndex::BitCrushMix:
        case ParamIndex::BitCrushOutput: return is_on(ParamIndex::BitCrushOn);

        case ParamIndex::CompressorThreshold:
        case ParamIndex::CompressorRatio:
        case ParamIndex::CompressorGain:
        case ParamIndex::CompressorType:
        case ParamIndex::CompressorMix: return is_on(ParamIndex::CompressorOn);

        case ParamIndex::CompressorAttack:
        case ParamIndex::CompressorRelease:
            return is_on(ParamIndex::CompressorOn) &&
                   ParamToInt<param_values::CompressorType>(linear(ParamIndex::CompressorType)) ==
                       param_values::CompressorType::Modern;
        case ParamIndex::CompressorAutoGain:
            return is_on(ParamIndex::CompressorOn) &&
                   ParamToInt<param_values::CompressorType>(linear(ParamIndex::CompressorType)) ==
                       param_values::CompressorType::Vintage;

        case ParamIndex::FilterCutoff:
        case ParamIndex::FilterResonance:
        case ParamIndex::FilterType:
        case ParamIndex::FilterMix: return is_on(ParamIndex::FilterOn);

        case ParamIndex::FilterGain:
            return is_on(ParamIndex::FilterOn) &&
                   param_values::EffectFilterTypeUsesGain(
                       ParamToInt<param_values::EffectFilterType>(linear(ParamIndex::FilterType)));

        case ParamIndex::StereoWidenWidth:
        case ParamIndex::StereoWidenMode:
        case ParamIndex::StereoWidenMix: return is_on(ParamIndex::StereoWidenOn);
        case ParamIndex::StereoWidenBassMono:
            return is_on(ParamIndex::StereoWidenOn) &&
                   ParamToInt<param_values::StereoWidenMode>(linear(ParamIndex::StereoWidenMode)) ==
                       param_values::StereoWidenMode::BassMono;

        case ParamIndex::ChorusRate:
        case ParamIndex::ChorusHighpass:
        case ParamIndex::ChorusDepth:
        case ParamIndex::ChorusMix:
        case ParamIndex::ChorusOutput: return is_on(ParamIndex::ChorusOn);

        case ParamIndex::DelayMode:
        case ParamIndex::DelayFilterCutoffSemitones:
        case ParamIndex::DelayFilterSpread:
        case ParamIndex::DelayMix:
        case ParamIndex::DelayFeedback:
        case ParamIndex::DelayTimeSyncSwitch: return is_on(ParamIndex::DelayOn);
        case ParamIndex::DelayTimeLMs:
        case ParamIndex::DelayTimeRMs:
            return is_on(ParamIndex::DelayOn) && !is_on(ParamIndex::DelayTimeSyncSwitch);
        case ParamIndex::DelayTimeSyncedL:
        case ParamIndex::DelayTimeSyncedR:
            return is_on(ParamIndex::DelayOn) && is_on(ParamIndex::DelayTimeSyncSwitch);

        case ParamIndex::PhaserCenterSemitones:
        case ParamIndex::PhaserModFreqHz:
        case ParamIndex::PhaserModDepth:
        case ParamIndex::PhaserFeedback:
        case ParamIndex::PhaserShape:
        case ParamIndex::PhaserStereoAmount:
        case ParamIndex::PhaserMix: return is_on(ParamIndex::PhaserOn);

        case ParamIndex::EqMix:
        case ParamIndex::EqType1:
        case ParamIndex::EqFreq1:
        case ParamIndex::EqResonance1:
        case ParamIndex::EqType2:
        case ParamIndex::EqFreq2:
        case ParamIndex::EqResonance2:
        case ParamIndex::EqType3:
        case ParamIndex::EqFreq3:
        case ParamIndex::EqResonance3: return is_on(ParamIndex::EqOn);

        case ParamIndex::EqGain1:
            return is_on(ParamIndex::EqOn) && param_values::EqTypeUsesGain(ParamToInt<param_values::EqType>(
                                                  linear(ParamIndex::EqType1)));
        case ParamIndex::EqGain2:
            return is_on(ParamIndex::EqOn) && param_values::EqTypeUsesGain(ParamToInt<param_values::EqType>(
                                                  linear(ParamIndex::EqType2)));
        case ParamIndex::EqGain3:
            return is_on(ParamIndex::EqOn) && param_values::EqTypeUsesGain(ParamToInt<param_values::EqType>(
                                                  linear(ParamIndex::EqType3)));

        case ParamIndex::ConvolutionReverbHighpass:
        case ParamIndex::ConvolutionReverbMix:
        case ParamIndex::ConvolutionReverbOutput: return is_on(ParamIndex::ConvolutionReverbOn);

        case ParamIndex::ReverbDecayTimeMs:
        case ParamIndex::ReverbSize:
        case ParamIndex::ReverbDelay:
        case ParamIndex::ReverbMix:
        case ParamIndex::ReverbPreLowPassCutoff:
        case ParamIndex::ReverbPreHighPassCutoff:
        case ParamIndex::ReverbLowShelfCutoff:
        case ParamIndex::ReverbLowShelfGain:
        case ParamIndex::ReverbHighShelfCutoff:
        case ParamIndex::ReverbHighShelfGain:
        case ParamIndex::ReverbChorusFrequency:
        case ParamIndex::ReverbChorusAmount: return is_on(ParamIndex::ReverbOn);

        case ParamIndex::LimiterMix:
        case ParamIndex::LimiterGain:
        case ParamIndex::LimiterCeiling: return is_on(ParamIndex::LimiterOn);

        case ParamIndex::LegacyMasterVelocity:
        case ParamIndex::LegacyBitCrushBits:
        case ParamIndex::LegacyBitCrushBitRate:
        case ParamIndex::LegacyBitCrushWet:
        case ParamIndex::LegacyBitCrushDry:
        case ParamIndex::LegacyCompressorThreshold:
        case ParamIndex::LegacyCompressorRatio:
        case ParamIndex::LegacyFilterCutoff:
        case ParamIndex::LegacyFilterResonance:
        case ParamIndex::LegacyFilterGain:
        case ParamIndex::LegacyFilterType:
        case ParamIndex::LegacyDistortionType:
        case ParamIndex::LegacyChorusHighpass:
        case ParamIndex::LegacyChorusWet:
        case ParamIndex::LegacyChorusDry:
        case ParamIndex::LegacyConvolutionReverbHighpass:
        case ParamIndex::LegacyConvolutionReverbWet:
        case ParamIndex::LegacyConvolutionReverbDry:
        case ParamIndex::LegacyDelayTimeSyncedL:
        case ParamIndex::LegacyDelayTimeSyncedR: return false;

        case ParamIndex::CountHelper:
        case ParamIndex::NonLayerParamsCount: PanicIfReached();
    }
    PanicIfReached();
    return true;
}

String ParamMenuText(ParamIndex index, f32 value) {
    auto const menu_items = ParameterMenuItems(index);
    ASSERT(menu_items.size);
    auto text_index = ParamToInt<int>(value);
    ASSERT(text_index >= 0 && text_index < (int)menu_items.size);
    return menu_items[(usize)text_index];
}

namespace legacy_params {

namespace still_exists {

struct LayerParamId {
    String id_suffix;
    LayerParamIndex index;
};

// The legacy layer parameter were prefixed with L0, L1, L2, etc., where the number is the layer index. In
// this array we just store the suffixes. The prefix is programmatically handled when needed.
constexpr auto k_layer_params = ArrayT<LayerParamId>({
    {"Vol", LayerParamIndex::Volume},
    {"Mute", LayerParamIndex::Mute},
    {"Solo", LayerParamIndex::Solo},
    {"Pan", LayerParamIndex::Pan},
    {"Detune", LayerParamIndex::TuneCents},
    {"Pitch", LayerParamIndex::LegacyTuneSemitone},
    {"LpStrt", LayerParamIndex::LoopStart},
    {"LpEnd", LayerParamIndex::LoopEnd},
    {"LpXf", LayerParamIndex::LoopCrossfade},
    {"Offs", LayerParamIndex::SampleOffset},
    {"Rev", LayerParamIndex::Reverse},
    {"VlEnOn", LayerParamIndex::VolEnvOn},
    {"Att", LayerParamIndex::VolumeAttack},
    {"Dec", LayerParamIndex::VolumeDecay},
    {"Sus", LayerParamIndex::VolumeSustain},
    {"Rel", LayerParamIndex::VolumeRelease},
    {"FlOn", LayerParamIndex::FilterOn},
    {"FlCut", LayerParamIndex::LegacyFilterCutoff},
    {"FfRes", LayerParamIndex::LegacyFilterResonance},
    {"FlTy", LayerParamIndex::LegacyFilterType},
    {"FlAm", LayerParamIndex::FilterEnvAmount},
    {"FlAtt", LayerParamIndex::FilterAttack},
    {"FLDec", LayerParamIndex::FilterDecay},
    {"FlSus", LayerParamIndex::FilterSustain},
    {"FlRel", LayerParamIndex::FilterRelease},
    {"LfoOn", LayerParamIndex::LfoOn},
    {"LfoSh", LayerParamIndex::LegacyLfoShape},
    {"LfoMd", LayerParamIndex::LfoRestart},
    {"LfoAm", LayerParamIndex::LfoAmount},
    {"LfoTg", LayerParamIndex::LegacyLfoDestination},
    {"LfoSyt", LayerParamIndex::LfoRateTempoSynced},
    {"LfoHZ", LayerParamIndex::LfoRateHz},
    {"LfoSyO", LayerParamIndex::LfoSyncSwitch},
    {"EqOn", LayerParamIndex::EqOn},
    {"EqFr0", LayerParamIndex::LegacyEqFreq1},
    {"EqRs0", LayerParamIndex::LegacyEqResonance1},
    {"EqGn0", LayerParamIndex::EqGain1},
    {"EqTy0", LayerParamIndex::LegacyEqType1},
    {"EqFr1", LayerParamIndex::LegacyEqFreq2},
    {"EqRs1", LayerParamIndex::LegacyEqResonance2},
    {"EqGn1", LayerParamIndex::EqGain2},
    {"EqTy1", LayerParamIndex::LegacyEqType2},
    {"Vel", LayerParamIndex::LegacyVelocityMapping},
    {"KTr", LayerParamIndex::Keytrack},
    {"Mono", LayerParamIndex::LegacyMonophonicBool},
    {"Trn", LayerParamIndex::MidiTranspose},
});

struct NonLayerParamId {
    String id;
    ParamIndex index;
};

constexpr auto k_non_layer_params = ArrayT<NonLayerParamId>({
    {"MastVol", ParamIndex::MasterVolume},
    {"MastVel", ParamIndex::LegacyMasterVelocity},
    {"MastDyn", ParamIndex::MasterTimbre},
    {"DistType", ParamIndex::LegacyDistortionType},
    {"DistDrive", ParamIndex::DistortionDrive},
    {"DistOn", ParamIndex::DistortionOn},
    {"BitcBits", ParamIndex::LegacyBitCrushBits},
    {"BitcRate", ParamIndex::LegacyBitCrushBitRate},
    {"BitcWet", ParamIndex::LegacyBitCrushWet},
    {"BitcDry", ParamIndex::LegacyBitCrushDry},
    {"BitcOn", ParamIndex::BitCrushOn},
    {"CompThr", ParamIndex::LegacyCompressorThreshold},
    {"CompRt", ParamIndex::LegacyCompressorRatio},
    {"CompGain", ParamIndex::CompressorGain},
    {"CompAuto", ParamIndex::CompressorAutoGain},
    {"CompOn", ParamIndex::CompressorOn},
    {"FlOn", ParamIndex::FilterOn},
    {"FlCut", ParamIndex::LegacyFilterCutoff},
    {"FlRes", ParamIndex::LegacyFilterResonance},
    {"FlGain", ParamIndex::LegacyFilterGain},
    {"FlType", ParamIndex::LegacyFilterType},
    {"SterWd", ParamIndex::StereoWidenWidth},
    {"SterOn", ParamIndex::StereoWidenOn},
    {"ChorRate", ParamIndex::ChorusRate},
    {"ChorHP", ParamIndex::LegacyChorusHighpass},
    {"ChorDpth", ParamIndex::ChorusDepth},
    {"ChorWet", ParamIndex::LegacyChorusWet},
    {"ChorDry", ParamIndex::LegacyChorusDry},
    {"ChorOn", ParamIndex::ChorusOn},
    {"ConvHP", ParamIndex::LegacyConvolutionReverbHighpass},
    {"ConvWet", ParamIndex::LegacyConvolutionReverbWet},
    {"ConvDry", ParamIndex::LegacyConvolutionReverbDry},
    {"ConvOn", ParamIndex::ConvolutionReverbOn},
});

} // namespace still_exists

namespace no_longer_exists {

struct NoLongerExistsParam {
    String id;
    NoLongerExistingParam index;
};

constexpr auto k_params = ArrayT<NoLongerExistsParam>({
    {"L0LpOn", NoLongerExistingParam::Layer1LoopOnSwitch},
    {"L0LpPP", NoLongerExistingParam::Layer1LoopPingPongOnSwitch},
    {"L1LpOn", NoLongerExistingParam::Layer2LoopOnSwitch},
    {"L1LpPP", NoLongerExistingParam::Layer2LoopPingPongOnSwitch},
    {"L2LpOn", NoLongerExistingParam::Layer3LoopOnSwitch},
    {"L2LpPP", NoLongerExistingParam::Layer3LoopPingPongOnSwitch},
    {"ConvIR", NoLongerExistingParam::ConvolutionLegacyMirageIrName},
    {"RvDamp", NoLongerExistingParam::ReverbFreeverbDampingPercent},
    {"RvWidth", NoLongerExistingParam::ReverbFreeverbWidthPercent},
    {"RvWet", NoLongerExistingParam::ReverbFreeverbWetPercent},
    {"RvDry", NoLongerExistingParam::ReverbDryDb},
    {"RvSize", NoLongerExistingParam::ReverbSizePercent},
    {"RvOn", NoLongerExistingParam::ReverbOnSwitch},
    {"RvLeg", NoLongerExistingParam::ReverbUseFreeverbSwitch},
    {"SvRvPre", NoLongerExistingParam::ReverbSvPreDelayMs},
    {"SvRvMs", NoLongerExistingParam::ReverbSvModFreqHz},
    {"SvRvMd", NoLongerExistingParam::ReverbSvModDepthPercent},
    {"SvRvDm", NoLongerExistingParam::ReverbSvFilterBidirectionalPercent},
    {"SvRvWet", NoLongerExistingParam::ReverbSvWetDb},
    {"SvPhFr", NoLongerExistingParam::SvPhaserFreqHz},
    {"SvPhMf", NoLongerExistingParam::SvPhaserModFreqHz},
    {"SvPhMd", NoLongerExistingParam::SvPhaserModDepth},
    {"SvPhFd", NoLongerExistingParam::SvPhaserFeedback},
    {"SvPhSg", NoLongerExistingParam::SvPhaserNumStages},
    {"SvPhSt", NoLongerExistingParam::SvPhaserModStereo},
    {"SvPhWet", NoLongerExistingParam::SvPhaserWet},
    {"SvPhDry", NoLongerExistingParam::SvPhaserDry},
    {"SvPhOn", NoLongerExistingParam::SvPhaserOn},
    {"DlMsL", NoLongerExistingParam::DelayOldDelayTimeLMs},
    {"DlMsR", NoLongerExistingParam::DelayOldDelayTimeRMs},
    {"DlDamp", NoLongerExistingParam::DelayOldDamping},
    {"DlSyncL", NoLongerExistingParam::DelayTimeSyncedL},
    {"DlSyncR", NoLongerExistingParam::DelayTimeSyncedR},
    {"DlFeed", NoLongerExistingParam::DelayFeedback},
    {"DlSyncOn", NoLongerExistingParam::DelayTimeSyncSwitch},
    {"DlWet", NoLongerExistingParam::DelayWet},
    {"DlOn", NoLongerExistingParam::DelayOn},
    {"DlLeg", NoLongerExistingParam::DelayLegacyAlgorithm},
    {"SvDlMode", NoLongerExistingParam::DelaySinevibesMode},
    {"SvDlMsL", NoLongerExistingParam::DelaySinevibesDelayTimeLMs},
    {"SvDlMsR", NoLongerExistingParam::DelaySinevibesDelayTimeRMs},
    {"SvDlFl", NoLongerExistingParam::DelaySinevibesFilter},
});

} // namespace no_longer_exists

} // namespace legacy_params

Optional<String> ParamToLegacyId(Span<char> buffer, LegacyParam index) {
    switch (index.tag) {
        case ParamExistance::StillExists: {
            auto const i = index.Get<ParamIndex>();
            if (auto const layer_param_desc = LayerParamIndexAndLayerFor(i)) {
                for (auto const& legacy : legacy_params::still_exists::k_layer_params) {
                    if (layer_param_desc->param == legacy.index) {
                        usize size = 0;
                        WriteAdvance(size, buffer, 'L');
                        WriteAdvance(size, buffer, (char)('0' + layer_param_desc->layer_num));
                        WriteAdvance(size, buffer, legacy.id_suffix);
                        return String {buffer.data, size};
                    }
                }
            } else {
                for (auto const& legacy : legacy_params::still_exists::k_non_layer_params)
                    if (index == legacy.index) return legacy.id;
            }
            break;
        }
        case ParamExistance::NoLongerExists: {
            for (auto const& legacy : legacy_params::no_longer_exists::k_params)
                if (index == legacy.index) return legacy.id;
            break;
        }
    }

    return k_nullopt;
}

Optional<LegacyParam> ParamFromLegacyId(String id) {
    for (auto const i : Range(3u)) {
        if (StartsWithSpan(id, Array {'L', (char)('0' + i)})) {
            String const str = id.SubSpan(2);
            for (auto const& p : legacy_params::still_exists::k_layer_params)
                if (p.id_suffix == str) return ParamIndexFromLayerParamIndex(i, p.index);
        }
    }

    for (auto const& p : legacy_params::still_exists::k_non_layer_params)
        if (p.id == id) return p.index;

    for (auto const& p : legacy_params::no_longer_exists::k_params)
        if (p.id == id) return p.index;

    return k_nullopt;
}

TEST_CASE(TestParamStringConversion) {
    {
        auto const& attack_param =
            k_param_descriptors[ToInt(ParamIndexFromLayerParamIndex(0, LayerParamIndex::VolumeAttack))];
        tester.log.Debug("Attack param id: {}", attack_param.id);
        Array<char, k_max_param_value_string_size> buffer;
        Array<char, k_max_param_value_string_size> buffer2;
        auto const str = attack_param.LinearValueToString(buffer, 0.4708353049341293f);
        auto const val = attack_param.StringToLinearValue(str);
        REQUIRE(val);
        auto const str2 = attack_param.LinearValueToString(buffer2, *val);
        tester.log.Debug("Attack param str: {}, value: {}, str2: {}", str, *val, str2);
    }
    {
        auto const& detune_param =
            k_param_descriptors[ToInt(ParamIndexFromLayerParamIndex(0, LayerParamIndex::TuneCents))];
        tester.log.Debug("Detune param id: {}", detune_param.id);
        Array<char, k_max_param_value_string_size> buffer;
        Array<char, k_max_param_value_string_size> buffer2;
        auto const str = detune_param.LinearValueToString(buffer, -0.010595884688319623f);
        auto const val = detune_param.StringToLinearValue(str);
        REQUIRE(val);
        auto const str2 = detune_param.LinearValueToString(buffer2, *val);
        tester.log.Debug("Detune param str: {}, value: {}, str2: {}", str, *val, str2);
    }
    return k_success;
}

TEST_CASE(TestFullPrecisionStringRoundTrip) {
    for (auto const& descriptor : k_param_descriptors) {
        auto const& range = descriptor.linear_range;
        for (auto const position_01 : Array {0.0f, 0.001f, 0.1234f, 0.5f, 0.777f, 0.999f, 1.0f}) {
            auto const linear_value = ({
                auto v = range.min + (position_01 * range.Delta());
                switch (descriptor.value_type) {
                    case ParamValueType::Float: break;
                    case ParamValueType::Menu:
                    case ParamValueType::Bool:
                    case ParamValueType::Int: v = Round(v); break;
                }
                v;
            });
            Array<char, k_max_param_value_string_size> buffer;
            auto const str = descriptor.LinearValueToString(buffer, linear_value, {.full_precision = true});
            auto const parsed = descriptor.StringToLinearValue(str);
            if (!parsed) {
                tester.log.Error("{}: failed to parse '{}'", descriptor.id_string, str);
                REQUIRE(false);
            }
            // Compare projected values: some projections are flat near their ends, so different linear values
            // can share one projected value.
            auto const projected = descriptor.ProjectValue(linear_value);
            auto const parsed_projected = descriptor.ProjectValue(*parsed);
            auto const projected_range_delta =
                descriptor.projection ? descriptor.projection->range.Delta() : range.Delta();
            auto const tolerance = projected_range_delta * 0.00001f;
            if (Abs(parsed_projected - projected) > tolerance)
                tester.log.Error("{}: {} -> '{}' -> {}",
                                 descriptor.id_string,
                                 projected,
                                 str,
                                 parsed_projected);
            CHECK_APPROX_EQ(parsed_projected, projected, tolerance);
        }
    }
    return k_success;
}

TEST_CASE(TestCutoffSemitonesNoteNameDisplay) {
    auto const& cutoff_param = k_param_descriptors[ToInt(ParamIndex::FilterCutoff)];
    REQUIRE(cutoff_param.flags.cutoff_frequency);

    // 440 Hz is MIDI note 69, which is A3 in Floe's naming (middle C is C3).
    auto const linear_value = cutoff_param.LineariseValue(440.0f, true);
    REQUIRE(linear_value);

    Array<char, k_max_param_value_string_size> buffer;
    auto const str =
        cutoff_param.LinearValueToString(buffer, *linear_value, {.show_cutoff_in_semitones = true});
    tester.log.Debug("Cutoff note-name display: {}", str);
    CHECK_EQ(str, "A3 (note 69)"_s);

    // Parsing the displayed note name should round-trip back to the same linear value.
    auto const val_from_note_name = cutoff_param.StringToLinearValue(str, true);
    REQUIRE(val_from_note_name);
    CHECK_APPROX_EQ(*val_from_note_name, *linear_value, 0.001f);

    // Parsing a bare note name (as if the user typed it) should also work.
    auto const val_from_bare_name = cutoff_param.StringToLinearValue("A3"_s, true);
    REQUIRE(val_from_bare_name);
    CHECK_APPROX_EQ(*val_from_bare_name, *linear_value, 0.001f);

    // Parsing a plain number should still be treated as a note number, as before.
    auto const val_from_number = cutoff_param.StringToLinearValue("69"_s, true);
    REQUIRE(val_from_number);
    CHECK_APPROX_EQ(*val_from_number, *linear_value, 0.001f);

    return k_success;
}

TEST_CASE(TestLegacyConversion) {
    auto const i = ParamFromLegacyId("L0Vol");
    REQUIRE(i.HasValue());
    REQUIRE(i.Value().tag == ParamExistance::StillExists);
    auto const p = i.Value().Get<ParamIndex>();
    CHECK(p == ParamIndexFromLayerParamIndex(0, LayerParamIndex::Volume));
    Array<char, k_max_legacy_param_id_size> buffer;
    auto const b = ParamToLegacyId(buffer, p);
    REQUIRE(b);
    CHECK(*b == "L0Vol"_s);
    return k_success;
}

TEST_CASE(TestParamIdStringsUnique) {
    for (auto const i : Range(k_num_parameters)) {
        auto const& a = k_param_descriptors[i];
        CHECK(a.id_string.size != 0);
        for (auto const j : Range(i + 1, k_num_parameters)) {
            auto const& b = k_param_descriptors[j];
            CHECK_OP(a.id_string, !=, b.id_string);
        }
    }
    return k_success;
}

TEST_CASE(TestParamGenerationsMatchSnapshot) {
    // The AUv2 parameter order is derived from added_in_generation, so a released generation's ids must never
    // change. New params go in the latest generation if it's unreleased, otherwise append a new one. Ids are
    // relative to their region; layer ids apply to every layer.
    struct GenerationIds {
        Span<u8 const> master;
        Span<u8 const> layer;
    };

    static constexpr u8 k_gen0_master[] = {
        0,  1,  2,  3,  4,  5,  6,  7,  8,  9,  10, 11, 12, 13, 14, 15, 16, 17, 18,  19,  20,  21,  22,
        23, 24, 25, 26, 27, 28, 65, 66, 67, 68, 69, 70, 71, 72, 73, 74, 75, 76, 77,  78,  79,  80,  81,
        82, 83, 84, 85, 86, 87, 88, 89, 90, 91, 92, 93, 94, 95, 96, 97, 98, 99, 100, 101, 102, 103, 104,
    };
    static constexpr u8 k_gen0_layer[] = {
        0,  1,  2,  3,  4,  5,  7,  8,  9,  11, 12, 13, 14, 15, 16, 17, 18, 19,
        20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35, 36, 37,
        38, 39, 40, 41, 42, 43, 44, 45, 46, 48, 49, 50, 51, 52, 53, 54, 55,
    };
    static constexpr u8 k_gen1_master[] = {
        29,  30,  31,  32,  33,  34,  35,  36,  105, 106, 107, 108, 109, 110, 111, 112, 113, 114, 115,
        116, 117, 118, 119, 120, 121, 122, 123, 124, 125, 126, 127, 128, 129, 130, 131, 132, 133,
    };
    static constexpr u8 k_gen1_layer[] = {
        56, 57, 58, 59, 60, 61, 62, 63, 64, 65, 66, 67, 68, 69, 70, 71, 72, 73, 74, 75,
        76, 77, 78, 79, 80, 81, 82, 84, 85, 86, 87, 88, 89, 90, 91, 92, 93, 94, 95,
    };
    static constexpr u8 k_gen2_layer[] = {96, 97, 98, 99};
    static constexpr u8 k_gen3_layer[] = {100, 101};
    static constexpr u8 k_gen5_master[] = {146, 147};
    static constexpr u8 k_gen6_master[] = {140, 141, 142, 143, 148, 149, 150, 151, 152};
    static constexpr u8 k_gen6_layer[] = {102};
    static constexpr u8 k_gen7_master[] = {153, 154};
    static constexpr u8 k_gen8_layer[] = {103, 104, 105, 106};
    static constexpr u8 k_gen9_layer[] = {107};
    static constexpr u8 k_gen10_master[] = {155, 40, 41, 42, 43, 44, 45, 46, 47, 48, 49, 50, 51};
    static constexpr u8 k_gen10_layer[] = {108, 109};

    static constexpr GenerationIds k_generations[] = {
        {.master = k_gen0_master, .layer = k_gen0_layer},
        {.master = k_gen1_master, .layer = k_gen1_layer},
        {.layer = k_gen2_layer},
        {.layer = k_gen3_layer},
        {},
        {.master = k_gen5_master},
        {.master = k_gen6_master, .layer = k_gen6_layer},
        {.master = k_gen7_master},
        {.layer = k_gen8_layer},
        {.layer = k_gen9_layer},
        {.master = k_gen10_master, .layer = k_gen10_layer},
    };

    usize num_snapshot_params = 0;
    for (auto const& generation : k_generations)
        num_snapshot_params += generation.master.size + (generation.layer.size * k_num_layers);
    CHECK_EQ(num_snapshot_params, (usize)k_num_parameters);

    for (auto const& desc : k_param_descriptors) {
        CAPTURE(desc.id_string);
        auto const id_in_region = (u8)(desc.id % k_param_ids_per_region);
        u32 num_matches = 0;
        for (auto const [generation_index, generation] : Enumerate<u8>(k_generations)) {
            if (!Contains(desc.IsLayerParam() ? generation.layer : generation.master, id_in_region)) continue;
            ++num_matches;
            CHECK_EQ(desc.added_in_generation, generation_index);
        }
        CHECK_EQ(num_matches, 1u);
    }

    return k_success;
}

TEST_CASE(TestDistortionTypeCategoriesComplete) {
    using namespace param_values;

    Array<u8, ToInt(DistortionType::Count)> num_appearances {};

    for (auto const& category : k_distortion_type_categories)
        for (auto const type : category.members)
            ++num_appearances[ToInt(type)];

    for (auto const i : Range(ToInt(DistortionType::Count)))
        CHECK_EQ(num_appearances[i], 1u);

    return k_success;
}

TEST_REGISTRATION(RegisterParamDescriptorTests) {
    REGISTER_TEST(TestNumberStartsWithNegativeZero);
    REGISTER_TEST(TestLegacyConversion);
    REGISTER_TEST(TestParamStringConversion);
    REGISTER_TEST(TestFullPrecisionStringRoundTrip);
    REGISTER_TEST(TestParamIdStringsUnique);
    REGISTER_TEST(TestParamGenerationsMatchSnapshot);
    REGISTER_TEST(TestDistortionTypeCategoriesComplete);
    REGISTER_TEST(TestCutoffSemitonesNoteNameDisplay);
}
