// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "base/foundation/foundation.hpp"

#include "shared/app/preferences.hpp"

#include "gui/core/gui_file_picker.hpp"
#include "gui/framework/gui_builder.hpp"
#include "gui/framework/gui_frame.hpp"

struct Engine;
struct Notifications;

struct DroppedFilesContext {
    Engine& engine;
    prefs::Preferences& prefs;
    LicenseFileReadOperation& license_file_read;
    Notifications& notifications;
};

// Opens files that were dropped on our window: packages, license files and presets.
void HandleDroppedFiles(Span<String const> paths, DroppedFilesContext const& context);

// Whether HandleDroppedFiles() would do something with any of the files. The paths are null if we don't know
// them yet, in which case they might be usable.
bool CanDropFiles(Engine& engine, Optional<Span<String const>> paths);

// Shows what will happen if the files are dropped, or why they can't be.
void DoFileDragOverlay(GuiBuilder& builder, Engine& engine, GuiFrameInput::FileDrag const& file_drag);
