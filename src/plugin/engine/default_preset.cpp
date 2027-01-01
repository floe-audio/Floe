// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "default_preset.hpp"

#include "base/testing/test_framework.hpp"

#include "shared/descriptors/preference_descriptors.hpp"

Optional<DefaultPreset> ResolveDefaultPreset(prefs::PreferencesTable const& prefs) {
    if (auto const v = prefs::GetValue(prefs, PreferenceDescriptor(Preference::DefaultPreset)); !v.is_default)
        return DefaultPreset {.path = v.value.Get<String>(), .is_user_set = true};
    if (auto const v = prefs::GetValue(prefs, PreferenceDescriptor(Preference::SuggestedDefaultPreset));
        !v.is_default)
        return DefaultPreset {.path = v.value.Get<String>(), .is_user_set = false};
    return k_nullopt;
}

void SetDefaultPreset(prefs::Preferences& prefs, String path) {
    prefs::SetValue(prefs, PreferenceDescriptor(Preference::DefaultPreset), path);
}

void SetSuggestedDefaultPreset(prefs::Preferences& prefs, String path) {
    prefs::SetValue(prefs, PreferenceDescriptor(Preference::SuggestedDefaultPreset), path);
}

void MoveDefaultPreset(prefs::Preferences& prefs, String from_path, String to_path) {
    for (auto const& descriptor : Array {PreferenceDescriptor(Preference::DefaultPreset),
                                         PreferenceDescriptor(Preference::SuggestedDefaultPreset)})
        if (auto const v = prefs::GetValue(prefs, descriptor);
            !v.is_default && path::Equal(v.value.Get<String>(), from_path))
            prefs::SetValue(prefs, descriptor, to_path);
}

void ClearDefaultPreset(prefs::Preferences& prefs) {
    prefs::Remove(prefs, PreferenceDescriptor(Preference::DefaultPreset).key);
    prefs::Remove(prefs, PreferenceDescriptor(Preference::SuggestedDefaultPreset).key);
}

bool IsDefaultPreset(prefs::PreferencesTable const& prefs, String path) {
    auto const resolved = ResolveDefaultPreset(prefs);
    return resolved && path::Equal(resolved->path, path);
}

TEST_CASE(TestDefaultPresetResolution) {
    prefs::Preferences prefs {};

    auto const user_path = IS_WINDOWS ? "C:/presets/User.floe-preset"_s : "/presets/User.floe-preset"_s;
    auto const suggested_path = IS_WINDOWS ? "C:/presets/Bank.floe-preset"_s : "/presets/Bank.floe-preset"_s;

    CHECK(!ResolveDefaultPreset(prefs));

    SetSuggestedDefaultPreset(prefs, suggested_path);
    {
        auto const resolved = ResolveDefaultPreset(prefs);
        REQUIRE(resolved);
        CHECK_EQ(resolved->path, suggested_path);
        CHECK(!resolved->is_user_set);
    }

    // An explicit choice wins over a suggestion.
    SetDefaultPreset(prefs, user_path);
    {
        auto const resolved = ResolveDefaultPreset(prefs);
        REQUIRE(resolved);
        CHECK_EQ(resolved->path, user_path);
        CHECK(resolved->is_user_set);
    }

    CHECK(IsDefaultPreset(prefs, user_path));
    CHECK(!IsDefaultPreset(prefs, suggested_path));

    {
        auto const renamed_path =
            IS_WINDOWS ? "C:/presets/Renamed.floe-preset"_s : "/presets/Renamed.floe-preset"_s;
        MoveDefaultPreset(prefs, suggested_path, renamed_path);
        CHECK(IsDefaultPreset(prefs, user_path));
        MoveDefaultPreset(prefs, user_path, renamed_path);
        CHECK(IsDefaultPreset(prefs, renamed_path));
        ClearDefaultPreset(prefs);
        CHECK(!ResolveDefaultPreset(prefs));

        SetSuggestedDefaultPreset(prefs, suggested_path);
        MoveDefaultPreset(prefs, user_path, renamed_path);
        CHECK(IsDefaultPreset(prefs, suggested_path));
    }

    ClearDefaultPreset(prefs);
    CHECK(!ResolveDefaultPreset(prefs));

    // Relative paths are rejected.
    SetDefaultPreset(prefs, "relative/Init.floe-preset"_s);
    CHECK(!ResolveDefaultPreset(prefs));

    return k_success;
}

TEST_REGISTRATION(RegisterDefaultPresetTests) { REGISTER_TEST(TestDefaultPresetResolution); }
