// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "base/foundation/foundation.hpp"
#include "base/threading/async_operation.hpp"

#include "shared/state/section_preset.hpp"
#include "shared/state/state_coding.hpp"
#include "shared/state/state_snapshot.hpp"

#include "gui/core/gui_fwd.hpp"
#include "gui/framework/gui_builder.hpp"

// The menu of actions that every section of the GUI has in common: presets, copy, paste and reset. It's
// opened by clicking or right-clicking a section's heading, or by a menu button if it has no heading.

// Section preset file access happens on the thread pool so that a slow drive doesn't stall the GUI.
struct SectionPresetJob {
    enum class Type : u8 { List, Load, Save, Rename };

    Type type {};
    StateSnapshotSection section {FxRackSection {}};
    String type_id {};
    String path {}; // For List it's the folder.

    StateSnapshot const* state_to_save {};
    bool overwrite {};
    bool write_experimental_params {};

    String new_path {}; // Rename only.

    Arena* arena {}; // Owned by the request. The worker allocates the result from it.
};

struct SectionPresetJobResult {
    Span<String> names {}; // List only.
    StateSnapshot const* loaded_state {}; // Load only.
};

struct SectionMenuState {
    enum class NamingMode : u8 { None, SaveAsNew, Rename };

    AsyncOperation<SectionPresetJob, ErrorCodeOr<SectionPresetJobResult>> jobs;

    // The menu that's open, if there is one.
    Optional<StateSnapshotSection> section {};
    u64 last_shown_update {};

    Arena names_arena {Malloc::Instance(), 0, 512};
    Optional<Span<String>> preset_names {}; // Nullopt until they've been read.

    NamingMode naming_mode {};
    bool focus_name_input {}; // Pending request.
    BoundedString<k_max_section_preset_name_size> name_input {};
    BoundedString<k_max_section_preset_name_size> rename_target {};
    Optional<PresetNameError> name_error {};
};

ErrorCodeOr<SectionPresetJobResult> DoSectionPresetJob(SectionPresetJob const& job);
void CollectSectionPresetJobs(GuiState& g);

constexpr String k_section_menu_tooltip_footer = "Click for presets, copy, paste and reset."_s;
constexpr String k_section_menu_right_click_tooltip_footer =
    "Right-click for presets, copy, paste and reset."_s;

struct SectionMenuOptions {
    StateSnapshotSection section;
    String name;

    // Resetting can apply to less than the whole section.
    Optional<StateSnapshotSection> reset_section {};
    ApplySectionOptions reset_options {};

    // Shown beneath the common items.
    TrivialFunctionRef<void(Box root)> do_extra_items {};
};

void DoSectionMenuItems(GuiState& g, Box root, SectionMenuOptions const& options);

// Shows the menu when the box is right-clicked, or straight away if open is true.
void DoSectionMenuFor(GuiState& g, Box const& box, SectionMenuOptions const& options, bool open);

Box DoSectionMenuButton(GuiState& g, Box parent, SectionMenuOptions const& options);
