// Copyright 2025-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "shared/app/preferences.hpp"

enum class GuiPreference : u8 {
    ShowTooltips,
    InstantValueReadouts,
    HighContrastGui,
    ShowInstanceName,
    ShowLufsMeter,
    ShowCutoffInSemitones,
    DefaultBackgroundForMixedLibraries,
    Count,
};

prefs::Descriptor SettingDescriptor(GuiPreference);

// Resolves the ShowCutoffInSemitones preference. Only affects params with flags.cutoff_frequency set.
bool ShowCutoffInSemitones(prefs::Preferences const&);

// The user's chosen window width in logical pixels, if they have one. The preferences and scale factor are
// only used if there's no remembered width, for a width saved by an older version of Floe.
Optional<u16> DesiredLogicalWindowWidth(Optional<u16> remembered_width,
                                        prefs::Preferences const& preferences,
                                        f64 scale_factor);
