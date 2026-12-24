// Copyright 2025-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "base/foundation/foundation.hpp"

#include "gui/panels/gui_save_preset_panel.hpp"

struct Engine;
struct GuiBuilder;
struct Notifications;

struct LibraryDevPanelContext {
    Engine& engine;
    Notifications& notifications;
};

struct LibraryDevPanelState {
    enum class Tab : u8 {
        TagBuilder,
        TuningBuilder,
        Utilities,
        Count,
    };
    static constexpr u64 k_panel_id = SourceLocationHash();
    Tab tab = Tab::TagBuilder;
    TagsGuiState tags_gui {};
    bool modeless = true;
};

void DoLibraryDevPanel(GuiBuilder& builder, LibraryDevPanelContext& context, LibraryDevPanelState& state);
