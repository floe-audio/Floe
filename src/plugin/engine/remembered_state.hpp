// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "base/foundation/foundation.hpp"

#include "shared/app/persistent_store.hpp"
#include "shared/app/preferences.hpp"

// State that Floe remembers between sessions for the user's convenience: where they left off, rather than
// something they'd want to edit by hand, back up, or take to another computer. That's what makes these belong
// in the persistent store rather than the preferences.

constexpr persistent_store::Id k_window_width_store_id = HashFnv1a("gui.window-width-logical");
constexpr persistent_store::Id k_keyboard_octave_store_id = HashFnv1a("gui.keyboard-octave");
constexpr persistent_store::Id k_browser_mode_store_id = HashFnv1a("browser.mode");
constexpr persistent_store::Id k_browser_filter_mode_store_id = HashFnv1a("browser.filter-mode");
constexpr persistent_store::Id k_ignore_updates_until_after_store_id =
    HashFnv1a("updates.ignore-until-after");

// Some of the state above was once saved as preferences. Copies any that's found, unless the store already
// has a value. The preferences are left as they are, for older versions of Floe that share the file.
void CopyRememberedStateFromPreferences(prefs::PreferencesTable const& prefs, persistent_store::Store& store);
