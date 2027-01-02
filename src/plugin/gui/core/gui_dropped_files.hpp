// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "base/foundation/foundation.hpp"

#include "shared/app/preferences.hpp"
#include "shared/descriptors/constants.hpp"

#include "gui/core/gui_file_picker.hpp"
#include "gui/framework/gui_builder.hpp"
#include "gui/framework/gui_frame.hpp"

struct Engine;
struct Notifications;

// Where each layer was on screen in the last frame that showed it, in window coordinates.
using LayerDropRects = Array<Optional<Rect>, k_num_layers>;

struct DroppedFilesContext {
    Engine& engine;
    prefs::Preferences& prefs;
    LicenseFileReadOperation& license_file_read;
    Notifications& notifications;
    LayerDropRects const& layer_rects;
    f32x2 drop_pos;
};

// Opens files that were dropped on our window: packages, license files and presets. Other files are passed
// on to a drop handler, if one is registered for them, along with the layer that they were dropped on.
void HandleDroppedFiles(Span<String const> paths, DroppedFilesContext const& context);

// Whether HandleDroppedFiles() would do something with any of the files. The paths are null if we don't know
// them yet, in which case they might be usable.
bool CanDropFiles(Engine& engine, Optional<Span<String const>> paths);

// Shows what will happen if the files are dropped, or why they can't be.
void DoFileDragOverlay(GuiBuilder& builder,
                       Engine& engine,
                       GuiFrameInput::FileDrag const& file_drag,
                       LayerDropRects const& layer_rects);

// Shows what a drop handler has to say about files that were passed on to it.
void DoDropHandlerNotifications(Engine& engine, Notifications& notifications);

// What to show in place of a layer's instrument while a drop handler is working on files that were dropped
// on it. Null if there's nothing waiting.
Optional<String> LayerPendingDropText(Engine& engine, u8 layer_index, Arena& arena);
