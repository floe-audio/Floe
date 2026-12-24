// Copyright 2025-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "gui/panels/gui_save_preset_panel.hpp"

#include <IconsFontAwesome6.h>

#include "base/os/filesystem.hpp"
#include "base/testing/test_framework.hpp"

#include "shared/sample_library/tags.hpp"

#include "engine/engine.hpp"
#include "gui/core/gui_file_picker.hpp"
#include "gui/core/gui_preset_description.hpp"
#include "gui/core/gui_screenshot.hpp"
#include "gui/elements/gui_common_elements.hpp"
#include "gui/elements/gui_constants.hpp"
#include "gui/elements/gui_modal.hpp"
#include "gui/overlays/gui_confirmation_dialog.hpp"
#include "servers/preset_server.hpp"

static void SyncDescriptionParts(SavePresetPanelState& state) {
    auto const parts = SplitDescriptionIntoParts(state.metadata.description);
    AssignTruncating(state.headline, parts.headline);
    AssignTruncating(state.details, parts.details);
}

void OnEngineStateChange(SavePresetPanelState& state, Engine const& engine) {
    if (state.last_synced_engine_metadata != engine.state_metadata) {
        state.last_synced_engine_metadata = engine.state_metadata;
        state.metadata = engine.state_metadata;
        SyncDescriptionParts(state);
        state.tags_gui.shown_despite_unusual.ClearAll();
        state.author_prefill_pending = true;
        state.scroll_to_start = true;
    }
    state.pinned_path_needs_check = true;
}

static prefs::Descriptor RememberedAuthorPrefsDescriptor() {
    prefs::Descriptor const desc {
        .key = "preset-author"_s,
        .value_requirements =
            prefs::Descriptor::StringRequirements {
                .validator =
                    [](String& value) {
                        if (value.size > k_max_preset_author_size) return false;
                        if (!IsValidUtf8(value)) return false;
                        return true;
                    },
            },
        .default_value = "Unknown"_s,
    };
    return desc;
}

static bool DoLinkButton(GuiBuilder& builder, Box parent, String text, u64 loc_hash = SourceLocationHash()) {
    return DoBox(builder,
                 parent,
                 {
                     .text = text,
                     .text_colour =
                         ColSet {
                             .base = {.c = Col::Highlight700},
                             .hot = {.c = Col::Highlight600},
                         },
                     .button = true,
                 },
                 loc_hash)
        .button_fired;
}

//
// Tags
//

using TagsTab = TagsGuiState::Tab;

struct TagRow {
    TagCategory category;
    String label;
};

static Span<TagRow const> RowsForTagsTab(TagsTab tab) {
    switch (tab) {
        case TagsTab::Source: {
            static constexpr auto k_rows = Array {
                TagRow {TagCategory::SoundSource, "Origin"_s},
                TagRow {TagCategory::RealInstrument, "Instrument"_s},
                TagRow {TagCategory::NumberOfPlayers, "Players"_s},
                TagRow {TagCategory::Material, "Material"_s},
            };
            return k_rows;
        }
        case TagsTab::Type: {
            static constexpr auto k_rows = Array {
                TagRow {TagCategory::SoundTypeLong, "Sustained"_s},
                TagRow {TagCategory::SoundTypeShort, "Short"_s},
                TagRow {TagCategory::SoundTypeSequence, "Pattern"_s},
                TagRow {TagCategory::SoundTypeRole, "Role"_s},
                TagRow {TagCategory::Pitch, "Pitch"_s},
            };
            return k_rows;
        }
        case TagsTab::Mood: {
            static constexpr auto k_rows = Array {
                TagRow {TagCategory::MoodPositive, "Light"_s},
                TagRow {TagCategory::MoodNegative, "Dark"_s},
                TagRow {TagCategory::MoodMixed, "In between"_s},
                TagRow {TagCategory::MoodThematic, "Themes"_s},
            };
            return k_rows;
        }
        case TagsTab::Timbre: {
            static constexpr auto k_rows = Array {
                TagRow {TagCategory::TimbreModulation, "Movement"_s},
                TagRow {TagCategory::TimbreRealTone, "Sounds like"_s},
                TagRow {TagCategory::TimbreSynthTechnique, "Synthesis"_s},
                TagRow {TagCategory::TimbreFrequency, "Tone"_s},
            };
            return k_rows;
        }
        case TagsTab::Genre: {
            static constexpr auto k_rows = Array {
                TagRow {TagCategory::Genre, "Genre"_s},
            };
            return k_rows;
        }
        case TagsTab::Count: break;
    }
    return {};
}

static String TagsTabName(TagsTab tab) {
    switch (tab) {
        case TagsTab::Source: return "Source"_s;
        case TagsTab::Type: return "Type"_s;
        case TagsTab::Mood: return "Mood"_s;
        case TagsTab::Timbre: return "Timbre"_s;
        case TagsTab::Genre: return "Genre"_s;
        case TagsTab::Count: break;
    }
    return {};
}

static String TagsTabQuestion(TagsTab tab) {
    switch (tab) {
        case TagsTab::Source: return "Where did the sound come from?"_s;
        case TagsTab::Type: return "What kind of sound is it?"_s;
        case TagsTab::Mood: return "What mood does it evoke?"_s;
        case TagsTab::Timbre: return "What is its timbre like?"_s;
        case TagsTab::Genre: return "Which genres would it suit?"_s;
        case TagsTab::Count: break;
    }
    return {};
}

static TagCategory CategoryOfTag(TagType tag) {
    for (auto const category : EnumIterator<TagCategory>())
        if (Contains(Tags(category).tags, tag)) return category;
    PanicIfReached();
    return {};
}

static usize NumSelectedTagsInTab(TagsTab tab, TagsBitset const& tags) {
    usize count = 0;
    for (auto const& row : RowsForTagsTab(tab))
        for (auto const tag : Tags(row.category).tags)
            if (tags.Get(ToInt(tag))) ++count;
    return count;
}

enum class TagChipKind : u8 {
    Toggle,
    Token, // A selected tag that's removed when clicked.
    Suggestion,
};

struct TagChipOptions {
    TagType tag;
    TagChipKind kind = TagChipKind::Toggle;
    bool selected = false;
    bool unusual = false; // Selected despite another tag making it an unusual choice.
};

static Box DoTagChip(GuiBuilder& builder, Box parent, TagChipOptions const& options) {
    auto const chip = DoBox(builder,
                            parent,
                            {
                                .id_extra = (u64)options.tag,
                                .padding = {.lr = 7, .tb = 2},
                                .gap = 5,
                                .direction = Direction::Row,
                                .fill = Col {.c = options.selected ? Col::Highlight200 : Col::None},
                                .border = Col {.c = options.selected ? Col::Highlight500 : Col::Surface1},
                                .radius = k_corner_rounding,
                                .button = true,
                                .highlight = true,
                            });

    switch (options.kind) {
        case TagChipKind::Suggestion:
            DoBox(builder,
                  chip,
                  {
                      .text = ICON_FA_PLUS,
                      .font = FontType::Icons,
                      .font_size = k_font_icons_size * 0.6f,
                      .text_colour = Col {.c = Col::Subtext0},
                  });
            break;
        case TagChipKind::Toggle:
        case TagChipKind::Token: break;
    }

    DoBox(builder,
          chip,
          {
              .text = GetTagInfo(options.tag).name,
              .font = options.unusual ? FontType::BodyItalic : FontType::Body,
          });

    switch (options.kind) {
        case TagChipKind::Token:
            DoBox(builder,
                  chip,
                  {
                      .text = ICON_FA_XMARK,
                      .font = FontType::Icons,
                      .font_size = k_font_icons_size * 0.6f,
                      .text_colour = Col {.c = Col::Subtext1},
                  });
            break;
        case TagChipKind::Toggle:
        case TagChipKind::Suggestion: break;
    }

    return chip;
}

static String TagHint(Arena& arena, TagType tag, TagsBitset const& selected_tags) {
    auto const info = GetTagInfo(tag);
    if (selected_tags.Get(ToInt(tag))) {
        if (auto const unusual_with = TagThatMakesCategoryUnusual(CategoryOfTag(tag), selected_tags))
            return (String)Format(arena,
                                  "{}: unusual with {}, kept because you chose it.",
                                  info.name,
                                  GetTagInfo(*unusual_with).name);
    }
    if (info.description.size) return (String)Format(arena, "{}: {}", info.name, info.description);
    return info.name;
}

bool DoTagsGui(GuiBuilder& builder,
               TagsBitset& tags,
               Box const& root,
               TagsGuiState& state,
               TagsGuiOptions const& options) {
    // Anything that changes which boxes exist is applied at the end, so that the layout and render passes
    // build the same boxes.
    Optional<TagType> tag_to_toggle {};
    Optional<TagsTab> tab_to_select {};
    Optional<TagCategory> category_to_show {};
    bool clear_all = false;

    Optional<TagType> hot_tag {};

    auto const do_chip = [&](Box parent, TagChipOptions const& chip_options) {
        auto const chip = DoTagChip(builder, parent, chip_options);
        if (chip.is_hot) hot_tag = chip_options.tag;
        if (chip.button_fired) tag_to_toggle = chip_options.tag;
    };

    auto const container = DoBox(builder,
                                 root,
                                 {
                                     .size = {k_fill, k_hug},
                                     .gap = 8,
                                     .direction = Direction::Column,
                                     .cross_align = CrossAlign::Start,
                                 });

    // Heading, suggestions and count.
    {
        auto const header = DoBox(builder,
                                  container,
                                  {
                                      .size = {k_fill, k_hug},
                                      .gap = 6,
                                      .direction = Direction::Row,
                                  });
        DoBox(builder,
              header,
              {
                  .text = "TAGS"_s,
                  .font = FontType::Heading3,
                  .text_colour = Col {.c = Col::Subtext0},
              });

        auto const suggested_tags = options.suggested_tags & ~tags;
        if (suggested_tags.AnyValuesSet()) {
            DoBox(builder,
                  header,
                  {
                      .text = "Suggested"_s,
                      .text_colour = Col {.c = Col::Subtext0},
                      .margins = {.l = 8},
                  });
            suggested_tags.ForEachSetBit(
                [&](usize bit) { do_chip(header, {.tag = (TagType)bit, .kind = TagChipKind::Suggestion}); });
        }

        DoBox(builder, header, {.size = {k_fill, 1}});

        if (auto const num_selected = tags.NumSet()) {
            DoBox(builder,
                  header,
                  {
                      .text = Format(builder.arena, "{} chosen", num_selected),
                      .text_colour = Col {.c = Col::Subtext0},
                  });
            if (DoLinkButton(builder, header, "Clear"_s)) clear_all = true;
        }
    }

    // The selected tags. Clicking one removes it.
    if (tags.AnyValuesSet()) {
        auto const field = DoBox(builder,
                                 container,
                                 {
                                     .size = {k_fill, k_hug},
                                     .padding = {.lrtb = 4},
                                     .gap = 4,
                                     .direction = Direction::Row,
                                     .wrap_children = true,
                                     .fill = Col {.c = Col::Background1},
                                     .radius = k_corner_rounding,
                                     .control_surface = ControlSurface::Inset,
                                 });

        tags.ForEachSetBit([&](usize bit) {
            auto const tag = (TagType)bit;
            do_chip(field,
                    {
                        .tag = tag,
                        .kind = TagChipKind::Token,
                        .selected = true,
                        .unusual = TagThatMakesCategoryUnusual(CategoryOfTag(tag), tags).HasValue(),
                    });
        });
    }

    {
        auto const tab_row = DoBox(builder,
                                   container,
                                   {
                                       .size = {k_fill, k_hug},
                                       .gap = 2,
                                       .direction = Direction::Row,
                                       .border = Col {.c = Col::Background2},
                                       .border_edges = 0b0010,
                                   });
        for (auto const tab : EnumIterator<TagsTab>()) {
            bool const is_current = tab == state.tab;
            auto const tab_button = DoBox(builder,
                                          tab_row,
                                          {
                                              .id_extra = (u64)tab,
                                              .padding = {.lr = 10, .tb = 5},
                                              .gap = 6,
                                              .direction = Direction::Row,
                                              .border = Col {.c = is_current ? Col::Highlight500 : Col::None},
                                              .border_edges = 0b0010,
                                              .button = true,
                                              .highlight = true,
                                          });
            if (tab_button.button_fired) tab_to_select = tab;

            DoBox(builder,
                  tab_button,
                  {
                      .text = TagsTabName(tab),
                      .text_colour = Col {.c = is_current ? Col::Text : Col::Subtext0},
                  });

            if (auto const num_selected = NumSelectedTagsInTab(tab, tags)) {
                auto const badge = DoBox(builder,
                                         tab_button,
                                         {
                                             .padding = {.lr = 5, .tb = 1},
                                             .fill = Col {.c = Col::Highlight200},
                                             .radius = k_corner_rounding,
                                         });
                DoBox(builder,
                      badge,
                      {
                          .text = Format(builder.arena, "{}", num_selected),
                          .font = FontType::Heading3,
                          .text_colour = Col {.c = Col::Highlight950},
                      });
            }
        }

        auto const do_row = [&](TagCategory category,
                                String label,
                                TagsBitset const& tags_in_row,
                                u64 row_id) {
            auto const row = DoBox(builder,
                                   container,
                                   {
                                       .id_extra = row_id,
                                       .size = {k_fill, k_hug},
                                       .gap = 10,
                                       .direction = Direction::Row,
                                       .cross_align = CrossAlign::Start,
                                   });
            DoBox(builder,
                  row,
                  {
                      .text = label,
                      .text_colour = Col {.c = Col::Subtext0},
                      .size = {84, k_hug},
                      .margins = {.t = 3},
                  });

            auto const info = Tags(category);
            auto const unusual_with = TagThatMakesCategoryUnusual(category, tags);
            bool const any_selected = ({
                bool any = false;
                for (auto const tag : info.tags)
                    if (tags.Get(ToInt(tag))) any = true;
                any;
            });

            if (unusual_with && !any_selected && !state.shown_despite_unusual.Get(ToInt(category))) {
                auto const folded = DoBox(builder,
                                          row,
                                          {
                                              .size = {k_fill, k_hug},
                                              .margins = {.t = 3},
                                              .gap = 8,
                                              .direction = Direction::Row,
                                          });
                DoBox(
                    builder,
                    folded,
                    {
                        .text = Format(builder.arena, "Rarely used with {}.", GetTagInfo(*unusual_with).name),
                        .text_colour = Col {.c = Col::Subtext0},
                    });
                if (DoLinkButton(builder, folded, "Show anyway"_s)) category_to_show = category;
                return;
            }

            auto const chips = DoBox(builder,
                                     row,
                                     {
                                         .size = {k_fill, k_hug},
                                         .gap = 5,
                                         .direction = Direction::Row,
                                         .wrap_children = true,
                                         .cross_align = CrossAlign::Start,
                                     });
            for (auto const tag : info.tags) {
                if (!tags_in_row.Get(ToInt(tag))) continue;
                bool const selected = tags.Get(ToInt(tag));
                do_chip(chips,
                        {
                            .tag = tag,
                            .selected = selected,
                            .unusual = selected && unusual_with.HasValue(),
                        });
            }
        };

        auto const every_tag = ~TagsBitset {};
        if (state.tab == TagsTab::Genre && options.most_used_genres.AnyValuesSet()) {
            do_row(TagCategory::Genre, "Most used"_s, options.most_used_genres, 0);
            do_row(TagCategory::Genre, "Others"_s, ~options.most_used_genres, 1);
        } else {
            for (auto const& tag_row : RowsForTagsTab(state.tab))
                do_row(tag_row.category, tag_row.label, every_tag, 2 + (u64)tag_row.category);
        }
    }

    // A description of whatever is under the cursor.
    DoBox(builder,
          container,
          {
              .text = hot_tag ? TagHint(builder.arena, *hot_tag, tags) : TagsTabQuestion(state.tab),
              .font = FontType::BodyItalic,
              .text_colour = Col {.c = Col::Subtext0},
              .text_overflow = TextOverflow::DotsOnRight,
              .size = {k_fill, k_font_body_italic_size},
          });

    bool tags_changed = false;

    if (tag_to_toggle) {
        auto const category = CategoryOfTag(*tag_to_toggle);
        bool const was_selected = tags.Get(ToInt(*tag_to_toggle));
        if (!was_selected && IsSingleChoiceTagCategory(category))
            for (auto const other_tag : Tags(category).tags)
                tags.Clear(ToInt(other_tag));
        tags.SetToValue(ToInt(*tag_to_toggle), !was_selected);
        tags_changed = true;
    }
    if (clear_all) {
        tags.ClearAll();
        state.shown_despite_unusual.ClearAll();
        tags_changed = true;
    }
    if (tab_to_select) state.tab = *tab_to_select;
    if (category_to_show) state.shown_despite_unusual.Set(ToInt(*category_to_show));

    if (tags_changed || tab_to_select || category_to_show)
        GuiIo().out.IncreaseUpdateInterval(GuiFrameOutput::UpdateInterval::ImmediatelyUpdate);

    return tags_changed;
}

//
// Save preset panel
//

// The tags of the Instruments in use that aren't already selected. Limited to a handful so that they fit
// beside the heading.
static TagsBitset SuggestedTags(Engine& engine, TagsBitset const& selected_tags) {
    TagsBitset instrument_tags {};
    for (auto const layer_index : Range(k_num_layers)) {
        auto const& instrument = engine.Layer((u32)layer_index).instrument;
        if (instrument.tag != InstrumentType::Sampler) continue;
        instrument_tags |= (*instrument.GetFromTag<InstrumentType::Sampler>()).instrument.tags;
    }
    for (auto const reverb_tag : Tags(TagCategory::ReverbType).tags)
        instrument_tags.Clear(ToInt(reverb_tag));

    TagsBitset result {};
    usize num_suggested = 0;
    for (auto const tag : EnumIterator<TagType>()) {
        if (num_suggested == 3) break;
        if (!instrument_tags.Get(ToInt(tag)) || selected_tags.Get(ToInt(tag))) continue;
        result.Set(ToInt(tag));
        ++num_suggested;
    }
    return result;
}

// The genres that the scanned presets use most.
static TagsBitset MostUsedGenres(PresetServer& server, Arena& scratch_arena) {
    auto const read = BeginReadFolders(server, scratch_arena);
    DEFER { EndReadFolders(server, read.handle); };

    auto const genres = Tags(TagCategory::Genre).tags;
    Array<u32, 64> counts {};
    ASSERT(genres.size <= counts.size);

    for (auto const listing : read.snapshot.folders)
        for (auto const& preset : listing->folder->presets)
            for (auto const [genre_index, genre] : Enumerate(genres))
                if (preset.metadata.tags.Get(ToInt(genre))) ++counts[genre_index];

    TagsBitset result {};
    for (auto const _ : Range(8)) {
        Optional<usize> most_used_index {};
        for (auto const genre_index : Range(genres.size)) {
            auto const count = counts[genre_index];
            if (!count || result.Get(ToInt(genres[genre_index]))) continue;
            if (!most_used_index || count > counts[*most_used_index]) most_used_index = genre_index;
        }
        if (!most_used_index) break;
        result.Set(ToInt(genres[*most_used_index]));
    }
    return result;
}

static Box DoFieldLabel(GuiBuilder& builder,
                        Box parent,
                        String title,
                        String note,
                        u64 loc_hash = SourceLocationHash()) {
    auto const row = DoBox(builder,
                           parent,
                           {
                               .size = {k_fill, k_font_body_size},
                               .gap = 8,
                               .direction = Direction::Row,
                           },
                           loc_hash);
    DoBox(builder,
          row,
          {
              .text = title,
              .font = FontType::Heading3,
              .text_colour = Col {.c = Col::Subtext0},
          });
    if (note.size)
        DoBox(builder,
              row,
              {
                  .text = note,
                  .font = FontType::BodyItalic,
                  .text_colour = Col {.c = Col::Subtext0},
              });
    return row;
}

//
// Where the preset is saved
//

// The pinned preset's file can be renamed or moved while it's loaded, by this instance or another one.
static void ResolvePinnedPresetPath(Engine& engine, SavePresetPanelState& state, Arena& arena) {
    auto& pinned = engine.pinned_snapshot;
    if (!state.pinned_path_needs_check && !pinned.preset_path_needs_lookup) return;

    auto& preset_server = engine.shared_engine_systems.preset_server;
    auto const preset_uuid = pinned.state.extras.preset_uuid;
    auto const found = preset_uuid
                           ? FindPresetMatchingUuid(preset_server, preset_uuid, arena, pinned.preset_path)
                           : Optional<String> {};
    if (!found && AreFoldersScanning(preset_server)) return;

    state.pinned_path_needs_check = false;
    pinned.preset_path_needs_lookup = false;

    if (!found || path::Equal(*found, pinned.preset_path)) return;
    // A file that's still where it was hasn't moved: the one that was found is a copy of it.
    if (pinned.preset_path.size && GetFileType(pinned.preset_path).HasValue()) return;
    SetPinnedPresetPath(engine, *found);
}

constexpr u64 k_save_destination_store_id = HashFnv1a("save_preset.destination");

void SetSaveDestination(SavePresetPanelState& state,
                        persistent_store::Store& store,
                        SaveDestination destination) {
    state.destination = destination;
    state.destination_is_provisional = false;
    persistent_store::RemoveValue(store, k_save_destination_store_id, k_nullopt);
    persistent_store::AddValue(store, k_save_destination_store_id, ToInt(destination));
}

static SaveDestination RememberedSaveDestination(persistent_store::Store& store) {
    switch (persistent_store::GetValueAs<u8>(store, k_save_destination_store_id).ValueOr(0)) {
        case ToInt(SaveDestination::Source): return SaveDestination::Source;
        case ToInt(SaveDestination::Other): return SaveDestination::Other;
        default: return SaveDestination::User;
    }
}

struct SaveFolders {
    String user;
    Optional<String> source; // Not set if it's the same as the user folder.
    Optional<String> other; // Not set if it's the same as either of the others.
};

static SaveFolders GetSaveFolders(SavePresetPanelContext& context, Arena& arena) {
    SaveFolders folders {
        .user =
            path::Join(arena,
                       Array {context.paths.always_scanned_folder[ToInt(ScanFolderType::Presets)], "User"_s}),
    };

    if (auto const dir = path::Directory(context.engine.pinned_snapshot.preset_path);
        dir && !path::Equal(*dir, folders.user))
        folders.source = arena.Clone(*dir);

    if (auto const chosen =
            ChosenSavePresetFolder(context.engine.shared_engine_systems.persistent_store, arena);
        chosen && !path::Equal(*chosen, folders.user) &&
        !(folders.source && path::Equal(*chosen, *folders.source)))
        folders.other = chosen;

    return folders;
}

static String FolderFor(SaveFolders const& folders, SaveDestination destination) {
    switch (destination) {
        case SaveDestination::User: return folders.user;
        case SaveDestination::Source: return folders.source.ValueOr(folders.user);
        case SaveDestination::Other: return folders.other.ValueOr(folders.user);
    }
    PanicIfReached();
}

static SaveDestination
DefaultSaveDestination(SavePresetPanelContext& context, SaveFolders const& folders, Arena& arena) {
    auto& systems = context.engine.shared_engine_systems;
    auto const remembered = RememberedSaveDestination(systems.persistent_store);

    if (String const pinned_path = context.engine.pinned_snapshot.preset_path; pinned_path.size) {
        auto const read = BeginReadFolders(systems.preset_server, arena);
        DEFER { EndReadFolders(systems.preset_server, read.handle); };
        auto const preset = FindPresetByPath(read.snapshot, pinned_path);
        // A preset in a factory bank is only replaced if that's what was last asked for.
        auto const is_factory = preset && IsInsideFactoryPresetBank(read.snapshot, preset->listing.node);
        if (!is_factory) return folders.source ? SaveDestination::Source : SaveDestination::User;
        if (remembered == SaveDestination::Source) return SaveDestination::Source;
    }

    if (remembered == SaveDestination::Other && folders.other) return SaveDestination::Other;
    return SaveDestination::User;
}

static void SyncWithPinnedPreset(SavePresetPanelContext& context,
                                 SavePresetPanelState& state,
                                 SaveFolders const& folders,
                                 bool force,
                                 Arena& arena) {
    auto const& engine = context.engine;

    auto const pinned_name =
        PinnedPresetState(engine) ? (String)engine.pinned_snapshot.state.extras.display_name : String {};
    if (force || pinned_name != (String)state.synced_pinned_name) {
        AssignTruncating(state.synced_pinned_name, pinned_name);
        AssignTruncating(state.name, pinned_name);
        state.name_error = k_nullopt;
    }

    // Whether a preset is part of a factory bank isn't known until its folder has been scanned.
    auto const scanning = AreFoldersScanning(engine.shared_engine_systems.preset_server);
    String const pinned_path = engine.pinned_snapshot.preset_path;
    if (force || pinned_path != (String)state.synced_pinned_path ||
        (state.destination_is_provisional && !scanning)) {
        state.synced_pinned_path = OwnedString::Clone(pinned_path);
        state.destination = DefaultSaveDestination(context, folders, arena);
        state.destination_is_provisional = scanning;
    }

    if (state.destination == SaveDestination::Source && !folders.source)
        state.destination = SaveDestination::User;
    if (state.destination == SaveDestination::Other && !folders.other)
        state.destination = SaveDestination::User;
}

// A folder that Floe scans is named by where it is inside the scanned folder, as the browser does. Any other
// folder just has its own name.
static String FriendlyFolderName(SavePresetPanelContext& context, String folder, Arena& arena) {
    auto const name_inside = [&](String scan_folder, bool include_scan_folder_name) -> Optional<String> {
        if (path::Equal(folder, scan_folder)) return path::Filename(scan_folder);
        if (!path::IsWithinDirectory(folder, scan_folder)) return k_nullopt;

        BoundedArray<String, 20> parts;
        if (include_scan_folder_name) Append(parts, path::Filename(scan_folder));
        auto remaining = folder.SubSpan(scan_folder.size + 1);
        while (remaining.size && parts.size != parts.Capacity()) {
            usize part_size = 0;
            while (part_size != remaining.size && !path::IsDirectorySeparator(remaining[part_size]))
                ++part_size;
            if (part_size) Append(parts, remaining.SubSpan(0, part_size));
            remaining = remaining.SubSpan(Min(part_size + 1, remaining.size));
        }
        return (String)FormatJoin(arena, parts, " › "_s);
    };

    if (auto const name =
            name_inside(context.paths.always_scanned_folder[ToInt(ScanFolderType::Presets)], false))
        return *name;
    for (auto const extra_folder : ExtraScanFolders(context.paths, context.prefs, ScanFolderType::Presets))
        if (auto const name = name_inside(extra_folder, true)) return *name;
    return path::Filename(folder);
}

static String SaveName(SavePresetPanelState const& state) { return WhitespaceStripped((String)state.name); }

// Uses the same split as the top panel, so the two can't disagree. Returns the number of bytes of the
// headline that the top panel has room for, or nullopt if all of it fits.
static Optional<usize>
HeadlineBytesThatFitTopPanel(GuiBuilder& builder, String headline, f32 top_panel_width) {
    if (!headline.size || top_panel_width <= 0) return k_nullopt;
    auto const display = SplitPresetDescriptionForDisplay(headline,
                                                          {},
                                                          *builder.fonts.atlas[ToInt(FontType::BodyItalic)],
                                                          top_panel_width);
    if (!display.bottom_text.size) return k_nullopt;
    return (usize)(End(display.top_text) - headline.data);
}

static void
SavePresetPanel(GuiBuilder& builder, SavePresetPanelContext& context, SavePresetPanelState& state) {
    if (Exchange(state.author_prefill_pending, false) && !state.metadata.author.size) {
        if (auto const remembered_name = prefs::GetValue(context.prefs, RememberedAuthorPrefsDescriptor());
            !remembered_name.is_default)
            AssignTruncating(state.metadata.author, remembered_name.value.Get<String>());
    }

    // Everything that decides which boxes exist is worked out before any input is handled, so that the
    // layout and render passes build the same boxes.
    auto const headline_bytes_that_fit =
        HeadlineBytesThatFitTopPanel(builder, state.headline, context.top_panel_description_width);
    bool const details_locked = !state.headline.size && !state.details.size;
    bool const details_lack_headline = !state.headline.size && state.details.size;
    auto const bytes_left = k_max_preset_description_size -
                            JoinedDescriptionSize({.headline = state.headline, .details = state.details});

    Optional<DescriptionParts> new_parts {};

    auto const root = DoBox(builder,
                            {
                                .size = k_fill,
                                .padding = {.lrtb = k_default_spacing},
                                .gap = 12,
                                .direction = Direction::Column,
                                .cross_align = CrossAlign::Start,
                            });

    {
        auto const column = DoBox(builder,
                                  root,
                                  {
                                      .size = {k_fill, k_hug},
                                      .gap = 4,
                                      .direction = Direction::Column,
                                      .cross_align = CrossAlign::Start,
                                  });
        auto const label_row = DoFieldLabel(builder, column, "NAME"_s, {});
        if (state.name_error) {
            DoBox(builder, label_row, {.size = {k_fill, 1}});
            DoBox(builder,
                  label_row,
                  {
                      .text = PresetNameErrorString(*state.name_error),
                      .text_colour = Col {.c = Col::Red},
                  });
        }

        auto const input = TextInput(builder,
                                     column,
                                     {
                                         .text = state.name,
                                         .size = f32x2 {k_fill, k_font_body_size * 1.5f},
                                     });
        if (state.focus_name_input && builder.IsInputAndRenderPass()) {
            builder.imgui.SetTextInputFocus(input.box.imgui_id, state.name, false);
            builder.imgui.TextInputSelectAll();
            state.focus_name_input = false;
        }
        if (input.result) {
            if (input.result->buffer_changed) {
                AssignTruncating(state.name, input.result->text);
                state.name_error = k_nullopt;
            }
            if (input.result->enter_pressed) state.save_requested = true;
        }
    }

    {
        auto& store = context.engine.shared_engine_systems.persistent_store;
        auto const folders = GetSaveFolders(context, builder.arena);

        auto const options = DoBox(builder,
                                   root,
                                   {
                                       .size = {k_fill, k_hug},
                                       .gap = 12,
                                       .direction = Direction::Row,
                                       .wrap_children = true,
                                       .cross_align = CrossAlign::Middle,
                                   });
        DoBox(builder,
              options,
              {
                  .text = "SAVE TO"_s,
                  .font = FontType::Heading3,
                  .text_colour = Col {.c = Col::Subtext0},
              });

        struct RadioOptions {
            Box parent;
            SaveDestination destination;
            String text;
            String hint {};
            TooltipString tooltip = k_nullopt;
        };
        auto const radio = [&](RadioOptions const& radio_options) {
            auto const selected = state.destination == radio_options.destination;
            auto const button = DoBox(builder,
                                      radio_options.parent,
                                      {
                                          .id_extra = (u64)radio_options.destination,
                                          .gap = 6,
                                          .direction = Direction::Row,
                                          .button = true,
                                          .tooltip = radio_options.tooltip,
                                      });
            DoBox(builder,
                  button,
                  {
                      .text = selected ? ICON_FA_CIRCLE : ""_s,
                      .font = FontType::Icons,
                      .font_size = k_font_icons_size * 0.45f,
                      .text_colour = Col {.c = Col::Highlight950},
                      .text_justify = TextJustification::Centred,
                      .size = k_icon_button_size,
                      .fill = Col {.c = selected ? Col::Highlight400 : Col::Background1},
                      .radius = k_icon_button_size / 2,
                      .control_surface = selected ? ControlSurface::Normal : ControlSurface::Inset,
                      .highlight = true,
                  });
            DoBox(builder,
                  button,
                  {
                      .text = radio_options.text,
                      .text_colour = Col {.c = Col::Text},
                  });
            if (radio_options.hint.size)
                DoBox(builder,
                      button,
                      {
                          .text = radio_options.hint,
                          .font = FontType::BodyItalic,
                          .text_colour = Col {.c = Col::Subtext0},
                      });
            return (bool)button.button_fired;
        };

        if (radio({
                .parent = options,
                .destination = SaveDestination::User,
                .text = "User presets"_s,
            }))
            SetSaveDestination(state, store, SaveDestination::User);

        if (folders.source && radio({
                                  .parent = options,
                                  .destination = SaveDestination::Source,
                                  .text = FriendlyFolderName(context, *folders.source, builder.arena),
                                  .hint = "where this preset came from"_s,
                              }))
            SetSaveDestination(state, store, SaveDestination::Source);

        {
            auto const other_row = DoBox(builder,
                                         options,
                                         {
                                             .gap = 6,
                                             .direction = Direction::Row,
                                             .cross_align = CrossAlign::Middle,
                                         });
            auto const choose_folder = [&]() {
                OpenFilePickerSavePresetFolder(context.file_picker_state,
                                               folders.other.ValueOr(folders.user));
            };
            if (radio({
                    .parent = other_row,
                    .destination = SaveDestination::Other,
                    .text = folders.other
                                ? (String)Format(builder.arena,
                                                 "Other: {}",
                                                 FriendlyFolderName(context, *folders.other, builder.arena))
                                : "Other…"_s,
                    .tooltip = folders.other ? TooltipString {*folders.other} : k_nullopt,
                })) {
                if (folders.other)
                    SetSaveDestination(state, store, SaveDestination::Other);
                else
                    choose_folder();
            }
            if (folders.other && DoLinkButton(builder, other_row, "Change…"_s)) choose_folder();
        }
    }

    auto const top_row = DoBox(builder,
                               root,
                               {
                                   .size = {k_fill, k_hug},
                                   .gap = k_default_spacing,
                                   .direction = Direction::Row,
                                   .cross_align = CrossAlign::Start,
                               });

    {
        auto const column = DoBox(builder,
                                  top_row,
                                  {
                                      .size = {k_fill, k_hug},
                                      .gap = 4,
                                      .direction = Direction::Column,
                                      .cross_align = CrossAlign::Start,
                                  });
        auto const label_row = DoFieldLabel(builder,
                                            column,
                                            "HEADLINE"_s,
                                            headline_bytes_that_fit ? ""_s : "beside the preset name"_s);

        if (headline_bytes_that_fit) {
            DoBox(builder, label_row, {.size = {k_fill, 1}});
            DoBox(builder,
                  label_row,
                  {
                      .text = "Too long for the top bar."_s,
                      .text_colour = Col {.c = Col::Highlight700},
                  });
            if (DoLinkButton(builder, label_row, "Move the rest to details"_s)) {
                // Prefer to end the headline on a whole sentence.
                auto const fitting = ((String)state.headline).SubSpan(0, *headline_bytes_that_fit);
                auto const sentence_end = FindLast(fitting, '.');
                auto const split_at =
                    (sentence_end && *sentence_end + 1 < fitting.size) ? *sentence_end + 1 : fitting.size;
                auto const moved = WhitespaceStripped(((String)state.headline).SubSpan(split_at));
                new_parts = DescriptionParts {
                    .headline = builder.arena.Clone(WhitespaceStripped(fitting.SubSpan(0, split_at))),
                    .details = state.details.size
                                   ? (String)Format(builder.arena, "{} {}", moved, (String)state.details)
                                   : (String)builder.arena.Clone(moved),
                };
                builder.imgui.SetTextInputFocus(0, {}, false);
            }
        }

        auto const input = TextInput(
            builder,
            column,
            {
                .text = state.headline,
                .placeholder = "Empty: Floe writes one from the sound"_s,
                .tooltip =
                    "One line that sums up the sound. Leave it empty and Floe describes the preset automatically."_s,
                .size = f32x2 {k_fill, k_font_body_size * 1.5f},
            });
        if (input.result) {
            if (input.result->buffer_changed) {
                auto const max_bytes =
                    k_max_preset_description_size -
                    (state.details.size ? state.details.size + k_description_parts_separator_size : 0);
                auto const fitted = PrefixFittingInBytes(input.result->text, max_bytes);
                if (fitted.size != input.result->text.size)
                    builder.imgui.SetImguiTextEditState(builder.arena.Clone(fitted), false);
                new_parts = DescriptionParts {
                    .headline = builder.arena.Clone(fitted),
                    .details = builder.arena.Clone((String)state.details),
                };
            }

            // Mark the part that the top bar has no room for.
            if (headline_bytes_that_fit && !input.result->is_placeholder) {
                if (auto const input_rect = BoxRect(builder, input.box)) {
                    auto const window_r = builder.imgui.ViewportRectToWindowRect(*input_rect);
                    auto const text = input.result->text;
                    auto const fitting_width =
                        builder.fonts
                            .CalcTextSize(text.SubSpan(0, Min(*headline_bytes_that_fit, text.size)), {})
                            .x;
                    auto const text_width = builder.fonts.CalcTextSize(text, {}).x;
                    auto const left =
                        Clamp(input.result->text_pos.x + fitting_width, window_r.x, window_r.Right());
                    auto const right =
                        Clamp(input.result->text_pos.x + text_width, window_r.x, window_r.Right());
                    if (right > left) {
                        auto const inset = WwToPixels(3.0f);
                        builder.imgui.draw_list->AddRectFilled(
                            f32x2 {left, window_r.y + inset},
                            f32x2 {right, window_r.Bottom() - inset},
                            ToU32(Col {.c = Col::Highlight400, .alpha = 70}));
                        builder.imgui.draw_list->AddRectFilled(
                            f32x2 {left, window_r.Bottom() - inset - WwToPixels(1.5f)},
                            f32x2 {right, window_r.Bottom() - inset},
                            ToU32(Col {.c = Col::Highlight600}));
                    }
                }
            }
        }
    }

    {
        auto const column = DoBox(builder,
                                  top_row,
                                  {
                                      .size = {170, k_hug},
                                      .gap = 4,
                                      .direction = Direction::Column,
                                      .cross_align = CrossAlign::Start,
                                  });
        DoFieldLabel(builder, column, "AUTHOR"_s, {});

        if (auto const input = TextInput(
                builder,
                column,
                {
                    .text = state.metadata.author,
                    .tooltip =
                        "Creator of this preset. Floe remembers the name you last saved with and fills it in for you."_s,
                    .size = f32x2 {k_fill, k_font_body_size * 1.5f},
                });
            input.result && input.result->buffer_changed) {
            ASSERT(input.result->text.size < 10000);
            AssignTruncating(state.metadata.author, input.result->text);
        }
    }

    {
        auto const column = DoBox(builder,
                                  root,
                                  {
                                      .size = {k_fill, k_hug},
                                      .gap = 4,
                                      .direction = Direction::Column,
                                      .cross_align = CrossAlign::Start,
                                  });
        auto const label_row = DoFieldLabel(builder,
                                            column,
                                            "DETAILS"_s,
                                            details_lack_headline ? ""_s : "on the Perform page"_s);
        DoBox(builder, label_row, {.size = {k_fill, 1}});
        if (details_lack_headline)
            DoBox(builder,
                  label_row,
                  {
                      .text = "Without a headline, this starts beside the preset name"_s,
                      .text_colour = Col {.c = Col::Highlight700},
                  });
        DoBox(builder,
              label_row,
              {
                  .text = Format(builder.arena, "{} left", bytes_left),
                  .text_colour = Col {.c = bytes_left < 30 ? Col::Highlight700 : Col::Subtext0},
              });

        constexpr f32 k_details_height = 46;

        if (details_locked) {
            auto const locked = DoBox(builder,
                                      column,
                                      {
                                          .size = {k_fill, k_details_height},
                                          .padding = {.lr = 4, .tb = 3},
                                          .cross_align = CrossAlign::Start,
                                          .border = Col {.c = Col::Background2},
                                          .radius = k_corner_rounding,
                                      });
            DoBox(builder,
                  locked,
                  {
                      .text = "Write a headline first."_s,
                      .text_colour = Col {.c = Col::Overlay2},
                  });
        } else if (auto const input = TextInput(
                       builder,
                       column,
                       {
                           .text = state.details,
                           .placeholder =
                               "Optional. Left empty, the Perform page shows Floe's automatic summary."_s,
                           .tooltip =
                               "Anything worth knowing when playing the sound, such as what its macros do."_s,
                           .size = f32x2 {k_fill, k_details_height},
                           .multiline = true,
                       });
                   input.result && input.result->buffer_changed) {
            auto const max_bytes =
                k_max_preset_description_size -
                (state.headline.size ? state.headline.size + k_description_parts_separator_size : 0);
            auto const fitted = PrefixFittingInBytes(input.result->text, max_bytes);
            if (fitted.size != input.result->text.size)
                builder.imgui.SetImguiTextEditState(builder.arena.Clone(fitted), true);
            new_parts = DescriptionParts {
                .headline = builder.arena.Clone((String)state.headline),
                .details = builder.arena.Clone(fitted),
            };
        }
    }

    auto const tags_container = DoBox(builder,
                                      root,
                                      {
                                          .size = {k_fill, k_hug},
                                          .direction = Direction::Column,
                                          .cross_align = CrossAlign::Start,
                                          .name = "save-preset.tags"_s,
                                      });
    DoTagsGui(builder,
              state.metadata.tags,
              tags_container,
              state.tags_gui,
              {
                  .suggested_tags = SuggestedTags(context.engine, state.metadata.tags),
                  .most_used_genres = state.most_used_genres,
              });

    if (new_parts) {
        AssignTruncating(state.headline, new_parts->headline);
        AssignTruncating(state.details, new_parts->details);
        JoinDescriptionParts(state.metadata.description,
                             {.headline = state.headline, .details = state.details});
        GuiIo().out.IncreaseUpdateInterval(GuiFrameOutput::UpdateInterval::ImmediatelyUpdate);
    }
}

constexpr u32 k_save_panel_contents_imgui_id = (u32)SourceLocationHash();

static void CommitMetadataToEngine(Engine& engine, SavePresetPanelState const& state) {
    if (engine.state_metadata == state.metadata) return;
    engine.state_metadata = state.metadata;
    RecordUndoableStep(engine, "Edit preset metadata"_s);
}

static void PrepareToSave(SavePresetPanelContext& context, SavePresetPanelState const& state) {
    if (state.metadata.author.size)
        prefs::SetValue(context.prefs, RememberedAuthorPrefsDescriptor(), (String)state.metadata.author);
    CommitMetadataToEngine(context.engine, state);
}

void DoSavePresetPanel(GuiBuilder& builder, SavePresetPanelContext& context, SavePresetPanelState& state) {
    if (IsScreenshotRequest("save-preset"_s)) {
        if (!builder.imgui.IsModalOpen(state.k_panel_id)) builder.imgui.OpenModalViewport(state.k_panel_id);
    }

    if (!builder.imgui.IsModalOpen(state.k_panel_id)) {
        state.was_open = false;
        return;
    }

    auto const just_opened = !Exchange(state.was_open, true);
    if (just_opened) {
        StartScanningIfNeeded(context.engine.shared_engine_systems.preset_server);
        state.pinned_path_needs_check = true;
        state.focus_name_input = !IsScreenshotRequest("save-preset"_s);
        state.save_requested = false;
    }
    ResolvePinnedPresetPath(context.engine, state, builder.arena);
    SyncWithPinnedPreset(context, state, GetSaveFolders(context, builder.arena), just_opened, builder.arena);

    if (Exchange(state.scroll_to_start, false)) {
        if (auto w = builder.imgui.FindViewport(k_save_panel_contents_imgui_id))
            builder.imgui.SetYScroll(w, 0.0f);
    }

    {
        auto& preset_server = context.engine.shared_engine_systems.preset_server;
        auto const presets_version = preset_server.published_version.Load(LoadMemoryOrder::Acquire);
        if (state.most_used_genres_presets_version != presets_version) {
            state.most_used_genres_presets_version = presets_version;
            state.most_used_genres = MostUsedGenres(preset_server, builder.arena);
        }
    }

    DoBoxViewport(
        builder,
        {
            .run =
                [&context, &state](GuiBuilder& builder) {
                    auto const root = DoModalRootBox(builder, "save-preset-panel.modal"_s);

                    DoModalHeader(builder,
                                  {
                                      .parent = root,
                                      .title = "Save Preset",
                                      .modeless = &state.modeless,
                                  });

                    DoModalDivider(builder, root, {.horizontal = true});

                    DoBoxViewport(
                        builder,
                        {
                            .run = [&](GuiBuilder& builder) { SavePresetPanel(builder, context, state); },
                            .bounds = DoBox(builder,
                                            root,
                                            {
                                                .size = {k_fill, k_fill},
                                                .align = Align::Middle,
                                                .name = "save-preset.contents"_s,
                                            }),
                            .imgui_id = k_save_panel_contents_imgui_id,
                            .viewport_config = k_default_modal_subviewport,
                        });

                    DoModalDivider(builder, root, {.horizontal = true});

                    // bottom buttons
                    auto const button_container = DoBox(builder,
                                                        root,
                                                        {
                                                            .size = {k_fill, k_hug},
                                                            .padding = {.lrtb = k_default_spacing},
                                                            .gap = k_default_spacing,
                                                            .direction = Direction::Row,
                                                            .align = Align::End,
                                                        });

                    auto const name = SaveName(state);
                    auto const folder = FolderFor(GetSaveFolders(context, builder.arena), state.destination);
                    auto const target_path = ({
                        auto const filename =
                            FormatJoin(builder.arena, Array {name, String {FLOE_PRESET_FILE_EXTENSION}});
                        (String) path::Join(builder.arena, Array {folder, (String)filename});
                    });
                    String const loaded_path = context.engine.pinned_snapshot.preset_path;
                    auto const overwrites_loaded_preset =
                        loaded_path.size && path::Equal(target_path, loaded_path);

                    // Names what Overwrite would replace.
                    DoBox(builder,
                          button_container,
                          {
                              .text = overwrites_loaded_preset
                                          ? (String)Format(
                                                builder.arena,
                                                "{} in {}",
                                                path::FilenameWithoutExtension(loaded_path),
                                                path::Filename(path::Directory(loaded_path).ValueOr({})))
                                          : ""_s,
                              .text_colour = Col {.c = Col::Subtext0},
                              .text_overflow = TextOverflow::DotsOnRight,
                              .size = {k_fill, k_font_body_size},
                          });

                    DoExperimentalModeIndicatorIfNeeded(builder, button_container, context.prefs);

                    if (TextButton(builder,
                                   button_container,
                                   {.text = "Cancel"_s, .tooltip = "Cancel and close"_s}))
                        builder.imgui.CloseTopModal();

                    if (TextButton(builder,
                                   button_container,
                                   {
                                       .text = overwrites_loaded_preset ? "Overwrite"_s : "Save"_s,
                                       .tooltip = overwrites_loaded_preset ? "Overwrite the existing preset"_s
                                                                           : "Save as a new preset"_s,
                                       .is_default = true,
                                   }))
                        state.save_requested = true;

                    if (builder.IsInputAndRenderPass() && Exchange(state.save_requested, false)) {
                        state.name_error = ValidatePresetName(name, k_max_preset_name_size, {});
                        if (!state.name_error) {
                            PrepareToSave(context, state);
                            if (!overwrites_loaded_preset && GetFileType(target_path).HasValue()) {
                                auto& dialog = context.confirmation_dialog_state;
                                auto& arena = BeginConfirmationDialog(dialog);
                                dialog.title = "Replace Preset"_s;
                                dialog.body_text = Format(
                                    arena,
                                    "A preset named '{}' already exists in this folder. Do you want to replace it?",
                                    name);
                                dialog.callback = [&engine = context.engine,
                                                   &imgui = builder.imgui,
                                                   path = (String)arena.Clone(target_path),
                                                   close_panel =
                                                       !state.modeless](ConfirmationDialogResult result) {
                                    if (result != ConfirmationDialogResult::Ok) return;
                                    SaveCurrentStateToFile(engine, path);
                                    if (close_panel) imgui.CloseModal(SavePresetPanelState::k_panel_id);
                                };
                                builder.imgui.OpenModalViewport(dialog.k_id);
                            } else {
                                // The user folder doesn't exist until something is saved in it.
                                auto _ = CreateDirectory(folder, {.create_intermediate_directories = true});
                                SaveCurrentStateToFile(context.engine, target_path);
                                if (!state.modeless) builder.imgui.CloseTopModal();
                            }
                        }
                    }
                },
            .bounds = CentredModalRect(f32x2 {640, 580}),
            .imgui_id = state.k_panel_id,
            .viewport_config = ({
                auto cfg = k_default_modal_viewport;
                if (state.modeless) cfg.draw_background = DrawOverlayViewportBackground;
                cfg.exclusive_focus = !state.modeless;
                cfg.close_on_click_outside = !state.modeless;
                cfg.close_on_escape = !state.modeless;
                cfg;
            }),
        });
}

//
// Tests
//

TEST_CASE(TestDescriptionParts) {
    SUBCASE("split") {
        auto const parts = SplitDescriptionIntoParts("Wailing world.\n\nEvolves whilst holding.\nMacro 1."_s);
        CHECK_EQ(parts.headline, "Wailing world."_s);
        CHECK_EQ(parts.details, "Evolves whilst holding.\nMacro 1."_s);

        auto const headline_only = SplitDescriptionIntoParts("Ambient drone with sub."_s);
        CHECK_EQ(headline_only.headline, "Ambient drone with sub."_s);
        CHECK_EQ(headline_only.details.size, 0uz);

        auto const details_only = SplitDescriptionIntoParts("\nNo first line."_s);
        CHECK_EQ(details_only.headline.size, 0uz);
        CHECK_EQ(details_only.details, "No first line."_s);
    }

    SUBCASE("join") {
        BoundedString<k_max_preset_description_size> description;
        JoinDescriptionParts(description, {.headline = "Headline."_s, .details = "Details."_s});
        CHECK_EQ((String)description, "Headline.\nDetails."_s);
        CHECK_EQ(description.size,
                 JoinedDescriptionSize({.headline = "Headline."_s, .details = "Details."_s}));

        JoinDescriptionParts(description, {.headline = "Headline."_s});
        CHECK_EQ((String)description, "Headline."_s);

        // Details on their own must not start with a line break.
        JoinDescriptionParts(description, {.details = "Details."_s});
        CHECK_EQ((String)description, "Details."_s);
    }

    SUBCASE("prefix fitting in bytes") {
        CHECK_EQ(PrefixFittingInBytes("abc"_s, 5), "abc"_s);
        CHECK_EQ(PrefixFittingInBytes("abc"_s, 2), "ab"_s);
        CHECK_EQ(PrefixFittingInBytes("abc"_s, 0), ""_s);
        // é is 2 bytes: it's kept whole or dropped whole.
        CHECK_EQ(PrefixFittingInBytes("aé"_s, 2), "a"_s);
        CHECK_EQ(PrefixFittingInBytes("aé"_s, 3), "aé"_s);
    }

    return k_success;
}

TEST_CASE(TestTagsGuiLayout) {
    SUBCASE("every preset tag category is in exactly one row") {
        for (auto const category : EnumIterator<TagCategory>()) {
            usize num_rows = 0;
            for (auto const tab : EnumIterator<TagsTab>())
                for (auto const& row : RowsForTagsTab(tab))
                    if (row.category == category) ++num_rows;
            CAPTURE(Tags(category).name);
            CHECK_EQ(num_rows, category == TagCategory::ReverbType ? 0uz : 1uz);
        }
    }

    SUBCASE("unusual combinations") {
        TagsBitset tags {};
        tags.Set(ToInt(TagType::Pad));
        CHECK(!TagThatMakesCategoryUnusual(TagCategory::SoundTypeLong, tags));
        CHECK(!TagThatMakesCategoryUnusual(TagCategory::SoundTypeRole, tags));
        REQUIRE(TagThatMakesCategoryUnusual(TagCategory::SoundTypeShort, tags));
        CHECK(*TagThatMakesCategoryUnusual(TagCategory::SoundTypeShort, tags) == TagType::Pad);
        CHECK(TagThatMakesCategoryUnusual(TagCategory::SoundTypeSequence, tags).HasValue());

        tags.ClearAll();
        tags.Set(ToInt(TagType::Synthesized));
        CHECK(TagThatMakesCategoryUnusual(TagCategory::RealInstrument, tags).HasValue());
        CHECK(TagThatMakesCategoryUnusual(TagCategory::NumberOfPlayers, tags).HasValue());
        CHECK(TagThatMakesCategoryUnusual(TagCategory::Material, tags).HasValue());

        tags.ClearAll();
        tags.Set(ToInt(TagType::Acoustic));
        CHECK(!TagThatMakesCategoryUnusual(TagCategory::TimbreFrequency, tags));
        CHECK(!TagThatMakesCategoryUnusual(TagCategory::TimbreRealTone, tags));
        CHECK(TagThatMakesCategoryUnusual(TagCategory::TimbreSynthTechnique, tags).HasValue());

        CHECK(IsSingleChoiceTagCategory(TagCategory::NumberOfPlayers));
        CHECK(!IsSingleChoiceTagCategory(TagCategory::RealInstrument));
        CHECK(!IsSingleChoiceTagCategory(TagCategory::SoundTypeLong));
    }

    return k_success;
}

TEST_REGISTRATION(RegisterSavePresetPanelTests) {
    REGISTER_TEST(TestDescriptionParts);
    REGISTER_TEST(TestTagsGuiLayout);
}
