// Copyright 2025-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "base/foundation/foundation.hpp"

#include "engine/engine.hpp"
#include "gui/core/gui_frame_context.hpp"
#include "gui/core/gui_library_images.hpp"
#include "gui/framework/gui_builder.hpp"
#include "gui/overlays/gui_confirmation_dialog.hpp"
#include "gui/panels/gui_common_browser.hpp"

struct IrBrowserState {
    static constexpr u64 k_panel_id = SourceLocationHash();
    static constexpr u64 k_store_id = HashFnv1a("ir-browser");
    CommonBrowserState common_state = [] {
        CommonBrowserState s {};
        InitCommonFilters(s);
        return s;
    }();
};

struct IrBrowserContext {
    sample_lib_server::Server& sample_library_server;
    LibraryImagesTable& library_images;
    ItemPreviewsTable& item_previews;
    Engine& engine;
    prefs::Preferences& prefs;
    Notifications& notifications;
    persistent_store::Store& persistent_store;
    FileTrasher& file_trasher;
    ConfirmationDialogState& confirmation_dialog_state;
    GuiFrameContext const& frame_context;
};

struct IrCursor {
    bool operator==(IrCursor const& o) const = default;
    usize lib_index;
    usize ir_index;
};

void LoadAdjacentIr(IrBrowserContext const& context, IrBrowserState& state, SearchDirection direction);

void LoadRandomIr(IrBrowserContext const& context, IrBrowserState& state);

void DoIrBrowserPopup(GuiBuilder& builder, IrBrowserContext& context, IrBrowserState& state);
