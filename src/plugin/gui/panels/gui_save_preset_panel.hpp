// Copyright 2025-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "base/os/misc.hpp"

#include "shared/app/persistent_store.hpp"
#include "shared/app/preferences.hpp"
#include "shared/descriptors/constants.hpp"
#include "shared/sample_library/tags.hpp"
#include "shared/state/state_coding.hpp"
#include "shared/state/state_snapshot.hpp"

#include "gui/core/gui_fwd.hpp"

struct FilePickerState;
struct Engine;
struct GuiBuilder;
struct Box;
struct FloePaths;
struct ConfirmationDialogState;

struct SavePresetPanelContext {
    Engine& engine;
    FilePickerState& file_picker_state;
    FloePaths const& paths;
    prefs::Preferences& prefs;
    ConfirmationDialogState& confirmation_dialog_state;
    // Pixels. 0 if the top panel hasn't been laid out yet.
    f32 top_panel_description_width;
};

struct TagsGuiState {
    enum class Tab : u8 {
        Suggested, // Only shown when there are suggested tags.
        Source,
        Type,
        Mood,
        Timbre,
        Genre,
        Count,
    };
    Tab tab = Tab::Suggested;
    // Categories that are shown in full even though a selected tag makes them an unusual choice.
    Bitset<ToInt(TagCategory::Count)> shown_despite_unusual {};
};

struct TagsGuiOptions {
    TagsBitset suggested_tags {}; // Listed in their own tab.
    TagsBitset most_used_genres {}; // Listed before the other genres.
};

enum class SaveDestination : u8 {
    User, // The folder for the user's own presets.
    Source, // The folder that the pinned preset was loaded from.
    Other, // A folder of the user's choosing.
};

struct SavePresetPanelState {
    static constexpr u64 k_panel_id = HashFnv1a("save-preset-panel");
    static constexpr u64 k_no_presets_version = (u64)-1;

    StateMetadata metadata;
    StateMetadata last_synced_engine_metadata;
    // metadata.description split for editing. It's only joined back when one of these is edited, so an
    // untouched description is saved exactly as it was loaded.
    BoundedString<k_max_preset_description_size> headline {};
    BoundedString<k_max_preset_description_size> details {};
    TagsGuiState tags_gui {};
    TagsBitset most_used_genres {};
    u64 most_used_genres_presets_version = k_no_presets_version;
    bool author_prefill_pending = true;

    // Where the preset will be saved. These follow the pinned preset until they're edited.
    BoundedString<k_max_preset_name_size> name {};
    SaveDestination destination {};
    BoundedString<k_max_preset_name_size> synced_pinned_name {};
    OwnedString synced_pinned_path {};
    Optional<PresetNameError> name_error {};
    bool destination_is_provisional {};

    bool was_open {};
    bool pinned_path_needs_check {};
    bool focus_name_input {}; // Pending request.
    bool save_requested {}; // Pending request.
    bool scroll_to_start {};
    bool modeless {};
};

// The choice is remembered: it's what a preset from a factory bank is saved to by default.
void SetSaveDestination(SavePresetPanelState& state,
                        persistent_store::Store& store,
                        SaveDestination destination);

void OnEngineStateChange(SavePresetPanelState& state, Engine const& engine);

void DoSavePresetPanel(GuiBuilder& builder, SavePresetPanelContext& context, SavePresetPanelState& state);

bool DoTagsGui(GuiBuilder& builder,
               TagsBitset& tags,
               Box const& root,
               TagsGuiState& state,
               TagsGuiOptions const& options = {});
