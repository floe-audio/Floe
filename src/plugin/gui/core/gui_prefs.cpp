// Copyright 2025-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "gui/core/gui_prefs.hpp"

#include "base/testing/test_framework.hpp"

#include "shared/descriptors/preference_descriptors.hpp"

#include "gui/framework/app_window_sizes.hpp"

bool ShowCutoffInSemitones(prefs::Preferences const& preferences) {
    return prefs::GetBool(preferences, PreferenceDescriptor(Preference::ShowCutoffInSemitones));
}

Optional<u16> DesiredLogicalWindowWidth(Optional<u16> remembered_width,
                                        prefs::Preferences const& preferences,
                                        f64 scale_factor) {
    ASSERT(g_is_logical_main_thread);
    ASSERT(IsUsableScaleFactor(scale_factor));

    // Only loosely bounded: the usable range depends on the display's scale factor.
    if (remembered_width)
        return Clamp<u16>(*remembered_width, k_min_logical_window_width, (u16)k_max_gui_width);

    // Older versions saved the width as a preference, in physical pixels. That's only
    // meaningful with the scale factor of the display it was saved on, which wasn't recorded; the current
    // one is the best guess and is right whenever all displays have the same scale factor. The legacy key
    // is left alone so that older versions sharing the preferences file keep working.
    prefs::Descriptor const legacy_physical_width {
        .key = PreferenceKey(Preference::ObsoleteWindowWidth),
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

    CHECK(!DesiredLogicalWindowWidth(k_nullopt, preferences, 1).HasValue());

    // A width saved by an older version: physical pixels.
    prefs::SetValue(preferences, PreferenceKey(Preference::ObsoleteWindowWidth), (s64)1600);
    CHECK_EQ(*DesiredLogicalWindowWidth(k_nullopt, preferences, 1), 1600);
    CHECK_EQ(*DesiredLogicalWindowWidth(k_nullopt, preferences, 1.5), 1067);
    CHECK_EQ(*DesiredLogicalWindowWidth(k_nullopt, preferences, 2), 800);

    // Once there's a logical width, it's used whatever the scale factor, and the old value is ignored.
    CHECK_EQ(*DesiredLogicalWindowWidth((u16)900, preferences, 1), 900);
    CHECK_EQ(*DesiredLogicalWindowWidth((u16)900, preferences, 2), 900);
    CHECK_EQ(*DesiredLogicalWindowWidth((u16)1, preferences, 1), k_min_logical_window_width);

    // The old value is left for older versions that share the preferences file.
    CHECK_EQ(prefs::LookupInt(preferences, PreferenceKey(Preference::ObsoleteWindowWidth)).ValueOr(0), 1600);

    return k_success;
}

TEST_REGISTRATION(RegisterGuiPrefsTests) { REGISTER_TEST(TestDesiredLogicalWindowWidth); }
