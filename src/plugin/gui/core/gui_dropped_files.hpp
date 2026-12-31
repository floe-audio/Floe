// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "base/foundation/foundation.hpp"

#include "shared/app/preferences.hpp"

#include "gui/core/gui_file_picker.hpp"

struct Engine;
struct Notifications;

struct DroppedFilesContext {
    Engine& engine;
    prefs::Preferences& prefs;
    LicenseFileReadOperation& license_file_read;
    Notifications& notifications;
};

// Opens files that were dropped on our window: packages, license files and presets.
void HandleDroppedFiles(ArenaAppendList<String> const& paths, DroppedFilesContext const& context);
