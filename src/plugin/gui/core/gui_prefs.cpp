// Copyright 2025-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "gui/core/gui_prefs.hpp"

#include "base/testing/test_framework.hpp"

#include "shared/app/engine_prefs.hpp"

#include "gui/framework/app_window_sizes.hpp"

prefs::Descriptor SettingDescriptor(GuiPreference setting) {
    ASSERT(g_is_logical_main_thread);
    switch (setting) {
        case GuiPreference::ShowTooltips:
            return {
                .key = prefs::key::k_show_tooltips,
                .value_requirements = prefs::ValueType::Bool,
                .default_value = true,
                .gui_label = "Show tooltips",
                .long_description =
                    "Show help descriptions after hovering over a control for a moment. Value readouts are always shown.",
            };
        case GuiPreference::InstantValueReadouts:
            return {
                .key = prefs::key::k_instant_value_readouts,
                .value_requirements = prefs::ValueType::Bool,
                .default_value = true,
                .gui_label = "Instant value readouts",
                .long_description =
                    "Show a control's value as soon as the mouse is over it. When off, the value is shown only after a moment or while the control is held down.",
            };
        case GuiPreference::HighContrastGui:
            return {
                .key = prefs::key::k_high_contrast_gui,
                .value_requirements = prefs::ValueType::Bool,
                .default_value = false,
                .gui_label = "High contrast GUI",
                .long_description = "Use a high contrast colour scheme.",
            };
        case GuiPreference::ShowInstanceName:
            return {
                .key = "show-instance-name"_s,
                .value_requirements = prefs::ValueType::Bool,
                .default_value = false,
                .gui_label = "Show instance name",
                .long_description = "Show the name of the instance in the top panel GUI.",
            };
        case GuiPreference::ShowLufsMeter:
            return {
                .key = prefs::key::k_show_lufs_meter,
                .value_requirements = prefs::ValueType::Bool,
                .default_value = false,
                .gui_label = "Show Loudness (LUFS) meter",
                .long_description = "Show the loudness (LUFS) meter and readouts in the top panel GUI.",
            };
        case GuiPreference::ShowCutoffInSemitones:
            return {
                .key = "show-cutoff-in-semitones"_s,
                .value_requirements = prefs::ValueType::Bool,
                .default_value = false,
                .gui_label = "Show filter/EQ cutoff in semitones",
                .long_description =
                    "Display filter and EQ cutoff/centre frequency parameters in semitones instead of Hz.",
            };
        case GuiPreference::DefaultBackgroundForMixedLibraries:
            return {
                .key = "default-background-for-mixed-libraries"_s,
                .value_requirements = prefs::ValueType::Bool,
                .default_value = false,
                .gui_label = "Use Floe's background when layers use different libraries",
                .long_description =
                    "When layers use Instruments from different libraries, show Floe's default background behind every layer on the Layers page rather than each layer's own library background.",
            };
        case GuiPreference::WindowWidth:
            return {
                .key = prefs::key::k_window_width_logical,
                .value_requirements =
                    prefs::Descriptor::IntRequirements {
                        .validator =
                            [](s64& value) {
                                // Only loosely bounded: the usable range depends on the display's
                                // scale factor, and is enforced where the preference is applied.
                                value = Clamp<s64>(value, k_min_logical_window_width, k_max_gui_width);
                                return true;
                            },
                    },
                .default_value = (s64)0,
                .gui_label = "Window width",
                .long_description = "The size and scaling of Floe's window.",
            };
        case GuiPreference::Count: PanicIfReached();
    }
}

bool ShowCutoffInSemitones(prefs::Preferences const& preferences) {
    return prefs::GetBool(preferences, SettingDescriptor(GuiPreference::ShowCutoffInSemitones));
}

Optional<u16> DesiredLogicalWindowWidth(prefs::Preferences const& preferences, f64 scale_factor) {
    ASSERT(g_is_logical_main_thread);
    ASSERT(IsUsableScaleFactor(scale_factor));

    if (auto const val = prefs::GetValue(preferences, SettingDescriptor(GuiPreference::WindowWidth));
        !val.is_default)
        return (u16)val.value.Get<s64>();

    // Versions before the logical-width preference saved the width in physical pixels. That's only
    // meaningful with the scale factor of the display it was saved on, which wasn't recorded; the current
    // one is the best guess and is right whenever all displays have the same scale factor. The legacy key
    // is left alone so that older versions sharing the preferences file keep working.
    prefs::Descriptor const legacy_physical_width {
        .key = prefs::key::k_window_width,
        .value_requirements =
            prefs::Descriptor::IntRequirements {
                .validator =
                    [](s64& value) {
                        value = Clamp<s64>(value, k_min_gui_width, k_max_gui_width);
                        return true;
                    },
            },
        .default_value = (s64)0,
    };
    if (auto const val = prefs::GetValue(preferences, legacy_physical_width); !val.is_default)
        return ScaleDimension((u16)val.value.Get<s64>(), 1.0 / scale_factor);

    return k_nullopt;
}

TEST_CASE(TestDesiredLogicalWindowWidth) {
    prefs::Preferences preferences;

    CHECK(!DesiredLogicalWindowWidth(preferences, 1).HasValue());

    // A width saved by an older version: physical pixels.
    prefs::SetValue(preferences, prefs::key::k_window_width, (s64)1600);
    CHECK_EQ(*DesiredLogicalWindowWidth(preferences, 1), 1600);
    CHECK_EQ(*DesiredLogicalWindowWidth(preferences, 1.5), 1067);
    CHECK_EQ(*DesiredLogicalWindowWidth(preferences, 2), 800);

    // Once there's a logical width, it's used whatever the scale factor, and the old value is ignored.
    prefs::SetValue(preferences, SettingDescriptor(GuiPreference::WindowWidth), (s64)900);
    CHECK_EQ(*DesiredLogicalWindowWidth(preferences, 1), 900);
    CHECK_EQ(*DesiredLogicalWindowWidth(preferences, 2), 900);

    // The old value is left for older versions that share the preferences file.
    CHECK_EQ(prefs::LookupInt(preferences, prefs::key::k_window_width).ValueOr(0), 1600);

    return k_success;
}

TEST_REGISTRATION(RegisterGuiPrefsTests) { REGISTER_TEST(TestDesiredLogicalWindowWidth); }
