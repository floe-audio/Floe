// Copyright 2025-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "shared/app/preferences.hpp"

#include "gui/core/gui_frame_context.hpp"
#include "gui/core/gui_fwd.hpp"
#include "gui/overlays/gui_confirmation_dialog.hpp"
#include "gui/overlays/gui_rename_preset_dialog.hpp"
#include "gui/panels/gui_common_browser.hpp"
#include "servers/preset_server.hpp"

struct GuiBuilder;
struct PresetServer;

// Ephemeral
struct PresetBrowserContext {
    void Init(Arena& arena) {
        if (init++) return;
        StartScanningIfNeeded(preset_server);
        folders_scanning = AreFoldersScanning(preset_server);
        auto const [snapshot, handle] = BeginReadFolders(preset_server, arena);
        presets_snapshot = snapshot;
        preset_read_handle = handle;
        cached_current_loaded = k_nullopt; // It holds indices into the previous snapshot.
    }
    void Deinit() {
        if (--init != 0) return;
        EndReadFolders(preset_server, preset_read_handle);
    }

    sample_lib_server::Server& sample_library_server;
    PresetServer& preset_server;
    LibraryImagesTable& library_images;
    prefs::Preferences& prefs;
    Engine& engine;
    Notifications& notifications;
    persistent_store::Store& persistent_store;
    FileTrasher& file_trasher;
    ConfirmationDialogState& confirmation_dialog_state;
    RenamePresetDialogState& rename_preset_dialog_state;
    GuiFrameContext const& frame_context;

    u32 init = 0;
    bool folders_scanning {}; // Taken before the snapshot, so false means it's complete.
    PresetsSnapshot presets_snapshot;
    PresetServerReadHandle preset_read_handle;

    struct CachedCurrentLoaded {
        u64 uuid;
        Optional<usize> folder_index;
        Optional<usize> preset_index;
    };
    mutable Optional<CachedCurrentLoaded> cached_current_loaded {};
};

enum class PresetBrowserFilter : u8 {
    Author = (usize)BrowserFilter::CommonCount,
    PresetType,
    Count,
};

static_assert(ToInt(PresetBrowserFilter::Count) <= k_max_browser_filters);

// Persistent
struct PresetBrowserState {
    static constexpr u64 k_panel_id = HashFnv1a("preset-browser");
    static constexpr u64 k_store_id = HashFnv1a("preset-browser");

    CommonBrowserState common_state = [] {
        CommonBrowserState s {};
        InitCommonFilters(s);
        Append(s.filters, FilterSelection::Hashes("Author"_s));
        Append(s.filters, FilterSelection::Hashes("Preset Type"_s));
        return s;
    }();
};

void LoadAdjacentPreset(PresetBrowserContext const& context,
                        PresetBrowserState& state,
                        SearchDirection direction);

void LoadRandomPreset(PresetBrowserContext const& context, PresetBrowserState& state);

void DoPresetBrowser(GuiBuilder& builder, PresetBrowserContext& context, PresetBrowserState& state);
