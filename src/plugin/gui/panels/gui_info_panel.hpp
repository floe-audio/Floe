// Copyright 2025-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "base/foundation/foundation.hpp"
#include "base/threading/error_notifications.hpp"

#include "shared/sample_library/sample_library.hpp"

#include "engine/check_for_update.hpp"
#include "gui/core/gui_fwd.hpp"
#include "gui/core/gui_subsystem.hpp"
#include "gui/overlays/gui_confirmation_dialog.hpp"
#include "gui/overlays/gui_notifications.hpp"
#include "servers/sample_library_server.hpp"

struct VoicePool;
struct FileTrasher;

struct InfoPanelState {
    enum class Tab : u8 {
        Libraries,
        About,
        Metrics,
        Legal,
        TermsOfUse,
        Count,
    };
    static constexpr u64 k_panel_id = SourceLocationHash();
    bool opened_before {};
    Tab tab {Tab::Libraries};
};

struct InfoPanelContext {
    sample_lib_server::Server& server;
    VoicePool& voice_pool;
    Arena& scratch_arena;
    check_for_update::State& check_for_update_state;
    prefs::Preferences& prefs;
    persistent_store::Store& persistent_store;
    Span<sample_lib_server::ResourcePointer<sample_lib::Library>> libraries;
    FileTrasher& file_trasher;
    ConfirmationDialogState& confirmation_dialog_state;
};

void DoInfoPanel(GuiBuilder& builder, InfoPanelContext& context, InfoPanelState& state);

extern GuiSubsystem<InfoPanelState> const g_info_panel_subsystem;
