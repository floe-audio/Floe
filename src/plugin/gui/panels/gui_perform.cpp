// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "gui_perform.hpp"

#include <IconsFontAwesome6.h>

#include "shared/app/persistent_store.hpp"
#include "shared/descriptors/constants.hpp"
#include "shared/state/macros.hpp"
#include "shared/state/preset_description.hpp"

#include "engine/engine.hpp"
#include "engine/random_variation.hpp"
#include "gui/controls/gui_pinned_view_toggle.hpp"
#include "gui/controls/gui_waveform.hpp"
#include "gui/core/gui_state.hpp"
#include "gui/elements/gui_common_elements.hpp"
#include "gui/elements/gui_constants.hpp"
#include "gui/elements/gui_element_drawing.hpp"
#include "gui/elements/gui_param_elements.hpp"
#include "gui/framework/gui_builder.hpp"
#include "gui/framework/gui_frame.hpp"
#include "gui/framework/layout.hpp"
#include "gui/panels/gui_inst_browser.hpp"
#include "gui/panels/gui_layer_common.hpp"
#include "gui/panels/gui_macros.hpp"
#include "gui/panels/gui_mid_panel.hpp"
#include "gui/panels/gui_preset_browser.hpp"
#include "gui/panels/gui_section_menu.hpp"
#include "processor/layer_processor.hpp"
#include "processor/param_activity.hpp"
#include "processor/processor.hpp"
#include "servers/preset_server.hpp"

static void
DoSectionLabel(GuiBuilder& builder, Box parent, String text, u64 loc_hash = SourceLocationHash()) {
    DoBox(builder,
          parent,
          {
              .id_extra = loc_hash,
              .text = text,
              .font = FontType::Heading3,
              .text_colour = Col {.c = Col::White, .alpha = 120},
              .text_overflow = TextOverflow::Wrap,
              .size = {k_fill, k_hug},
          });
}

struct SectionMenuHeadingOptions {
    String text;
    u8 alpha = 120;
    Margins margins {};
    TooltipString tooltip;
};

// A section label that opens the section's menu when it's clicked.
static Box DoSectionMenuHeading(GuiBuilder& builder,
                                Box parent,
                                SectionMenuHeadingOptions const& options,
                                u64 loc_hash = SourceLocationHash()) {
    auto const heading = DoBox(builder,
                               parent,
                               {
                                   .id_extra = loc_hash,
                                   .margins = options.margins,
                                   .gap = 4,
                                   .direction = Direction::Row,
                                   .cross_align = CrossAlign::Middle,
                                   .button = true,
                                   .tooltip = options.tooltip,
                                   .tooltip_footer = k_section_menu_tooltip_footer,
                               });
    auto const heading_colours = Colours {ColSet {
        .base = Col {.c = Col::White, .alpha = options.alpha},
        .hot = Col {.c = Col::White, .alpha = 200},
        .active = Col {.c = Col::White, .alpha = 200},
    }};
    DoBox(builder,
          heading,
          {
              .text = options.text,
              .font = FontType::Heading3,
              .text_colour = heading_colours,
          });
    DoBox(builder,
          heading,
          {
              .text = ICON_FA_CARET_DOWN,
              .font = FontType::Icons,
              .font_size = k_font_icons_size * 0.6f,
              .text_colour = heading_colours,
          });
    return heading;
}

static void DoPresetInfo(GuiBuilder& builder, GuiState& g, GuiFrameContext const& frame_context, Box parent) {
    auto const& snapshot = g.engine.pinned_snapshot;

    auto const container = DoBox(builder,
                                 parent,
                                 {
                                     .size = {500, k_hug},
                                     .gap = 5,
                                     .direction = Direction::Column,
                                     .cross_align = CrossAlign::Middle,
                                     .name = "perform.preset-info"_s,
                                 });

    // Library name
    String library_name {};
    constexpr String k_mixed_libraries = "Mixed Libraries";
    {
        Optional<sample_lib::LibraryId> first_lib_id {};
        bool mixed = false;
        for (auto const& layer : g.engine.processor.layer_processors) {
            auto const lib_id = layer.LibId();
            if (!lib_id) continue;
            if (!first_lib_id) {
                first_lib_id = *lib_id;
            } else if (*lib_id != *first_lib_id) {
                mixed = true;
                break;
            }
        }

        if (mixed) {
            library_name = k_mixed_libraries;
        } else if (first_lib_id) {
            if (auto const maybe_lib = frame_context.lib_table.Find(*first_lib_id))
                if (*maybe_lib) library_name = (*maybe_lib)->name;
        }

        if (library_name.size) {
            auto const lib_name_row = DoBox(
                builder,
                container,
                {
                    .gap = 6,
                    .direction = Direction::Row,
                    .align = Align::Middle,
                    .cross_align = CrossAlign::Middle,
                    .tooltip = mixed ? "This preset uses Instruments from more than one sample library."_s
                                     : "The sample library that this preset's Instruments come from."_s,
                });

            if (!mixed && first_lib_id) {
                auto const imgs = GetLibraryImages(g.library_images,
                                                   g.imgui,
                                                   *first_lib_id,
                                                   g.shared_engine_systems.sample_library_server,
                                                   LibraryImagesTypes::Icon);
                if (imgs.icon) {
                    DoBox(builder,
                          lib_name_row,
                          {
                              .size = 26,
                              .margins = {.t = WwToPixels(1.0f)},
                              .image = {.id = imgs.icon.NullableValue()},
                          });
                }
            }

            DoBox(builder,
                  lib_name_row,
                  {
                      .text = library_name,
                      .font = library_name.data != k_mixed_libraries.data ? FontType::LargeTitle
                                                                          : FontType::Heading1,
                      .text_colour = Col {.c = Col::White},
                      .text_justify = TextJustification::Centred,
                  });
        }
    }

    // Preset name
    {
        if (snapshot.state.extras.display_name.size) {
            auto const modified = StateModifiedFromPinned(g);
            auto const name = FormatInline<k_max_preset_name_size + " (modified)"_s.size>(
                "{}{}",
                snapshot.state.extras.display_name,
                modified ? " (modified)"_s : ""_s);
            DoBox(
                builder,
                container,
                {
                    .text = name,
                    .font = library_name.size && library_name.data != k_mixed_libraries.data
                                ? FontType::Heading1
                                : FontType::LargeTitle,
                    .text_colour = Col {.c = Col::White},
                    .text_justify = TextJustification::Centred,
                    .text_overflow = TextOverflow::Wrap,
                    .size = {k_fill, k_hug},
                    .tooltip =
                        modified
                            ? "The name of the current preset. You've changed something since loading it, so it's marked as '(modified)'. Tip: the COMPARE toggle below lets you flick between the original preset and your modified version."_s
                            : "The name of the current preset. If you change anything, it'll be marked as '(modified)'."_s,
                });
        }
    }
}

constexpr f32 k_inst_name_top_margin = 2;

// Run via DoBrowserOpenerViewport: while the layer's Instrument browser is open, the button floats above
// the modal's dim and stays interactable, with the browser flush against it so the two read as one element.
static void DoInstButtonContents(GuiState& g, GuiBuilder& builder, u8 layer_index, bool active) {
    auto& layer = g.engine.Layer(layer_index);
    auto const browser_id = g.inst_browser_state[layer_index].id;

    auto const inst_btn = DoBox(
        builder,
        {
            .size = PixelsToWw(g.imgui.curr_viewport->unpadded_bounds.size),
            .direction = Direction::Column,
            .cross_align = CrossAlign::Start,
            .fill =
                ColSet {
                    .base = Col {.c = Col::None},
                    .hot = Col {.c = Col::White, .alpha = 10},
                    .active = Col {.c = Col::White, .alpha = 18},
                },
            .radius = k_corner_rounding,
            .rounded_corners = BrowserOpenerCornersToRound(g.imgui, browser_id),
            .button = true,
            .tooltip =
                active
                    ? "Open the Instrument Browser to choose a different Instrument for this layer. The Instrument is the sound source that this layer plays.\n\nAlso shown, in italics, is the library or folder it comes from."_s
                    : "Open the Instrument Browser to choose an Instrument for this layer. The Instrument is the sound source that this layer plays.\n\nThis layer is silent until it has an Instrument."_s,
        });

    if (inst_btn.button_fired) g.imgui.ToggleModalViewport(browser_id);

    auto const pending_drop = LayerPendingDropText(g.engine, layer_index, builder.arena);
    if (active) {
        auto const inst_name = pending_drop ? *pending_drop : layer.InstName();

        if (inst_name.size) {
            DoBox(builder,
                  inst_btn,
                  {
                      .text = inst_name,
                      .font = FontType::Body,
                      .text_colour =
                          ColSet {
                              .base = Col {.c = Col::White, .alpha = 200},
                              .hot = Col {.c = Col::White, .alpha = 240},
                              .active = Col {.c = Col::White, .alpha = 255},
                          },
                      .text_overflow = TextOverflow::DotsOnRight,
                      .size = {k_fill, k_font_body_size},
                      .margins = {.l = 2, .t = k_inst_name_top_margin},
                  });

            if (auto sampled_inst = layer.instrument.TryGetFromTag<InstrumentType::Sampler>()) {
                auto const& inst = (*sampled_inst)->instrument;
                if (inst.folder) {
                    auto const raw_folder_name =
                        inst.folder->display_name.size ? inst.folder->display_name : inst.folder->name;
                    auto const folder_name = StripNumberedPrefix(raw_folder_name);
                    DoBox(builder,
                          inst_btn,
                          {
                              .text = folder_name,
                              .font = FontType::BodyItalic,
                              .text_colour = Col {.c = Col::White, .alpha = 120},
                              .text_overflow = TextOverflow::DotsOnRight,
                              .size = {k_fill, k_font_body_size},
                              .margins = {.l = 2},
                          });
                }
            }
        }
    } else {
        DoBox(builder,
              inst_btn,
              {
                  .text = pending_drop ? *pending_drop : "None"_s,
                  .font = FontType::Body,
                  .text_colour =
                      ColSet {
                          .base = Col {.c = Col::White, .alpha = 60},
                          .hot = Col {.c = Col::White, .alpha = 120},
                          .active = Col {.c = Col::White, .alpha = 160},
                      },
                  .size = {k_fill, k_font_body_size},
                  .margins = {.l = 2, .t = k_inst_name_top_margin},
              });
    }

    DoInstSelectorRightClickMenu(g, inst_btn, layer_index);
}

static void DoLayersColumn(GuiBuilder& builder, GuiState& g, Box parent) {
    auto& params = g.engine.processor.main_params;

    auto const column = DoBox(builder,
                              parent,
                              {
                                  .size = {k_fill, k_fill},
                                  .direction = Direction::Column,
                                  .cross_align = CrossAlign::Start,
                              });

    auto const layers_row = DoBox(builder,
                                  column,
                                  {
                                      .size = k_fill,
                                      .padding = {.lr = 0},
                                      .gap = 0,
                                      .direction = Direction::Row,
                                      .cross_align = CrossAlign::Start,
                                      .name = "perform.layers"_s,
                                  });

    for (auto const layer_index : Range<u8>(k_num_layers)) {
        auto& layer = g.engine.processor.layer_processors[layer_index];
        bool const active = layer.instrument.tag != InstrumentType::None;

        auto const cell =
            DoBox(builder,
                  layers_row,
                  {
                      .id_extra = layer_index,
                      .size = {k_fill, k_fill},
                      .padding = {.lr = 6, .b = 9},
                      .gap = 0,
                      .direction = Direction::Column,
                      .cross_align = CrossAlign::Start,
                      .border = Col {.c = Col::White, .alpha = 14},
                      .border_edges = (Edges)((layer_index < k_num_layers - 1) ? 0b0100 : 0b0000),
                  });
        if (auto const r = BoxRect(builder, cell))
            g.layer_drop_rects[layer_index] = g.imgui.ViewportRectToWindowRect(*r);

        {
            auto const heading_row = DoBox(builder,
                                           cell,
                                           {
                                               .size = {k_fill, k_hug},
                                               .gap = 6,
                                               .direction = Direction::Row,
                                               .cross_align = CrossAlign::Start,
                                           });

            auto const layer_label =
                DoSectionMenuHeading(builder,
                                     heading_row,
                                     {
                                         .text = Format(g.scratch_arena, "LAYER {}", layer_index + 1),
                                         .alpha = (u8)(active ? 100 : 60),
                                         .margins = {.l = 2, .t = 10},
                                         .tooltip = LayerMenuTooltip(g, (u8)layer_index),
                                     });
            DoLayerMenu(g, layer_label, (u8)layer_index, layer_label.button_fired);

            DoBox(builder,
                  heading_row,
                  {
                      .size = {k_fill, 0},
                  });

            if (active) {
                auto const mute_solo_wrapper = DoBox(builder,
                                                     heading_row,
                                                     {
                                                         .margins = {.t = 6},
                                                     });
                DoMuteSoloButtons(
                    g,
                    mute_solo_wrapper,
                    g.engine.processor.main_params.DescribedValue(layer_index, LayerParamIndex::Mute),
                    g.engine.processor.main_params.DescribedValue(layer_index, LayerParamIndex::Solo),
                    {.vertical = false,
                     .button_extent = k_mid_button_height * 0.89f,
                     .name = layer_index == 0 ? "perform.mute-solo"_s : String {}});
            }
        }

        auto const body_row = DoBox(builder,
                                    cell,
                                    {
                                        .size = {k_fill, k_fill},
                                        .margins = {.t = 0},
                                        .gap = 4,
                                        .direction = Direction::Row,
                                        .cross_align = CrossAlign::Middle,
                                    });

        auto const left_col = DoBox(builder,
                                    body_row,
                                    {
                                        .size = {k_fill, k_fill},
                                        .gap = 2,
                                        .direction = Direction::Column,
                                        .cross_align = CrossAlign::Start,
                                    });

        {
            auto const inst_btn_bounds =
                DoBox(builder,
                      left_col,
                      {
                          .id_extra = layer_index,
                          .size = {k_fill, (k_font_body_size * 2) + k_inst_name_top_margin},
                      });

            g.imgui.PushId(layer_index);
            DEFER { g.imgui.PopId(); };
            DoBrowserOpenerViewport(builder,
                                    {
                                        .browser_id = g.inst_browser_state[layer_index].id,
                                        .browser_state = g.inst_browser_state[layer_index].common_state,
                                        .viewport_id = g.imgui.MakeId("inst-button"),
                                        .bounds = inst_btn_bounds,
                                        .run =
                                            [&g, layer_index, active](GuiBuilder& builder) {
                                                DoInstButtonContents(g, builder, layer_index, active);
                                            },
                                        .debug_name = "inst-button",
                                    });
        }

        {
            auto const waveform_box = DoBox(builder,
                                            left_col,
                                            {
                                                .size = {k_fill, k_fill},
                                                .margins = {.t = 2, .r = 3},
                                            });
            if (active) {
                if (auto const r = BoxRect(builder, waveform_box))
                    DoWaveformElement(g, layer, *r, {.play_mode = k_nullopt});
            }
        }

        auto const meter_and_level_box = DoBox(g.builder,
                                               body_row,
                                               {
                                                   .size = {k_hug, k_fill},
                                                   .margins = {.t = 5},
                                                   .gap = 4,
                                                   .direction = Direction::Row,
                                               });

        {
            auto const options = DrawPeakMeterOptions {
                .flash_when_clipping = false,
                .show_db_markers = false,
                .gap_px = 1,
                .show_warning_zones = false,
            };
            auto const meter_box = DoBox(
                builder,
                meter_and_level_box,
                {
                    .size = {6, k_fill},
                    .tooltip = active ? TooltipString {FunctionRef<String()> {[&]() -> String {
                        return Format(builder.arena,
                                      "Level of this layer's output.\n\n{}",
                                      PeakMeterTooltipText(builder.arena, layer.peak_meter, options).tooltip);
                    }}}
                                      : TooltipString {k_nullopt},
                    .value_popup = active ? TooltipString {FunctionRef<String()> {[&]() -> String {
                        return PeakMeterTooltipText(builder.arena, layer.peak_meter, options).value_popup;
                    }}}
                                          : TooltipString {k_nullopt},
                });
            if (active) {
                if (auto const r = BoxRect(builder, meter_box))
                    DrawPeakMeter(g.imgui, g.imgui.ViewportRectToWindowRect(*r), &layer.peak_meter, options);
            }
        }

        if (active) {
            auto const volume_param = params.DescribedValue(layer_index, LayerParamIndex::Volume);
            DoVerticalSliderParameter(
                g,
                meter_and_level_box,
                volume_param,
                {
                    .width = 12,
                    .height = k_fill,
                    .voice_blips_01 =
                        VoiceBlips01(g, layer_index, param_values::MpeDestination::Volume, volume_param),
                });
        } else {
            DoBox(builder,
                  meter_and_level_box,
                  {
                      .size = {12, k_fill},
                  });
        }
    }

    bool any_active = false;
    for (auto const& inst_id : g.engine.pinned_snapshot.state.inst_ids)
        if (inst_id.tag != InstrumentType::None) {
            any_active = true;
            break;
        }

    auto const utility_row = DoBox(builder,
                                   column,
                                   {
                                       .size = {k_fill, k_hug},
                                       .padding = {.lr = 10},
                                       .gap = 10,
                                       .direction = Direction::Row,
                                       .cross_align = CrossAlign::Middle,
                                       .border = Col {.c = Col::White, .alpha = 14},
                                       .border_edges = 0b1000, // top
                                   });

    {
        auto const vary_section = DoBox(builder,
                                        utility_row,
                                        {
                                            .size = {k_fill, k_hug},
                                            .padding = {.tb = 10},
                                            .gap = 4,
                                            .direction = Direction::Column,
                                            .cross_align = CrossAlign::Start,
                                        });

        auto const header_row = DoBox(builder,
                                      vary_section,
                                      {
                                          .size = {k_fill, k_hug},
                                          .gap = 8,
                                          .direction = Direction::Row,
                                          .cross_align = CrossAlign::Middle,
                                      });

        DoSectionLabel(builder, header_row, "RANDOM VARIATION"_s);

        auto const hover_text_box = DoBox(builder,
                                          header_row,
                                          {
                                              .size = {k_fill, k_font_body_size},
                                          });

        auto const pill = DoBox(builder,
                                vary_section,
                                {
                                    .size = {k_fill, k_mid_button_height},
                                    .gap = 6,
                                    .direction = Direction::Row,
                                    .cross_align = CrossAlign::Middle,
                                    .name = "perform.variation-strip"_s,
                                });

        auto const vary_btn = DoMidPanelIconButton(
            builder,
            pill,
            {
                .icon = MidPanelIcon::Shuffle,
                .tooltip =
                    any_active
                        ? "Load another Random Variation of the loaded preset, using the same amount of variation as last time. Handy for rolling through a few takes at an intensity you like, without having to click the strip in exactly the same spot again.\n\nHover to see the amount it'll use."_s
                        : "Load a random sound. Nothing is loaded at the moment, so Floe will pick an Instrument at random and build a sound around it."_s,
                .greyed_out = !any_active,
            });

        auto const strip = DoBox(
            builder,
            pill,
            {
                .id_extra = 1,
                .size = {k_fill, k_fill},
                .button = true,
                .tooltip =
                    any_active
                        ? "Click anywhere on this strip to load a Random Variation: a fresh take on the loaded preset, built from its Instruments, effects and macros.\n\nWhere you click sets how far it strays from that preset. Towards the left keeps things close with small, related tweaks. Towards the right gets wilder: Instruments swapped, layers added, effects toggled and bigger parameter moves.\n\nEvery variation starts from the preset as it was loaded, not from the previous variation, so you can roll as many as you like without drifting ever further away. Each one is a single undo step, and the undo button in the top bar steps back through them. If you want to create a new basis on which to explore variations, you'll need to save the current state as a preset."_s
                        : "Click anywhere on this strip to load a random sound. Nothing is loaded at the moment, so Floe will pick an Instrument at random and build a sound around it."_s,
            });

        String hover_label = {};

        if (auto const r = BoxRect(builder, strip)) {
            auto const wr = g.imgui.ViewportRectToWindowRect(*r);

            DrawControlSurface(g.imgui,
                               wr,
                               ToU32(Col {.c = Col::White, .alpha = 12}),
                               {.rounding = WwToPixels(k_corner_rounding)});

            f32 const flash = g.imgui.GetAnimatedValue(strip.imgui_id, 0.0f);
            if (flash > 0.001f) {
                constexpr f32 k_flash_w = 20;
                f32 const half_inset = (wr.h - 2.0f) * 0.5f;
                f32 const fx =
                    Clamp(g.mid_panel_state.last_strip_fire_x, wr.x + half_inset, wr.x + wr.w - half_inset);
                auto const alpha = (u8)(flash * 70.0f);
                u32 const col = ToU32(Col {.c = Col::White, .alpha = alpha});
                g.imgui.draw_list->AddRectFilled(f32x2 {fx - (k_flash_w * 0.5f), wr.y},
                                                 f32x2 {fx + (k_flash_w * 0.5f), wr.y + wr.h},
                                                 col,
                                                 k_corner_rounding * 0.7f);
            }

            {
                f32 const spacing = WwToPixels(5.0f);
                f32 const inset_x = wr.w * (14.0f / 660.0f);
                f32 const x_start = Round(wr.x + inset_x);
                f32 const x_end = wr.x + wr.w - inset_x;
                int const n_cols = Max(1, (int)((x_end - x_start) / spacing));
                int const n_rows = Max(1, (int)((wr.h - spacing) / spacing));
                f32 const cy = wr.y + (wr.h * 0.5f);
                f32 const grid_h = (f32)(n_rows - 1) * spacing;
                f32 const y0 = Round(cy - (grid_h * 0.5f));
                f32 const x_step = (x_end - x_start) / (f32)Max(1, n_cols - 1);
                for (auto const col_idx : Range(n_cols)) {
                    f32 const x = Round(x_start + ((f32)col_idx * x_step));
                    f32 const frac = n_cols == 1 ? 1.0f : (f32)col_idx / (f32)(n_cols - 1);
                    auto const alpha = (u8)Clamp(8.0f + (frac * 36.0f), 0.0f, 255.0f);
                    u32 const dot_col = ToU32(Col {.c = Col::White, .alpha = alpha});
                    for (auto const row_idx : Range(n_rows)) {
                        f32 const y = y0 + ((f32)row_idx * spacing);
                        g.imgui.draw_list->AddRectFilled(f32x2 {x, y}, f32x2 {x + 1.0f, y + 1.0f}, dot_col);
                    }
                }
            }

            bool const using_last_amount = vary_btn.is_hot || vary_btn.is_active;
            if (strip.is_hot || strip.is_active || using_last_amount) {
                GuiIo().out.wants.mouse_motion_redraw = true;
                f32 const half_inset = (wr.h - 2.0f) * 0.5f;
                f32 const min_x = wr.x + half_inset;
                f32 const max_x = wr.x + wr.w - half_inset;
                f32 const ref_x =
                    using_last_amount
                        ? min_x + (g.mid_panel_state.last_random_variation_amount * (max_x - min_x))
                    : strip.is_active ? GuiIo().in.Mouse(MouseButton::Left).last_press.point.x
                                      : GuiIo().in.cursor_pos.x;
                f32 const tick_x = Clamp(ref_x, min_x, max_x);
                f32 const t_hover = Clamp((ref_x - min_x) / (max_x - min_x), 0.0f, 1.0f);
                bool const armed = strip.is_active || vary_btn.is_active;

                u32 const cursor_col = ToU32(Col {.c = Col::White, .alpha = (u8)(armed ? 90 : 60)});
                constexpr f32 k_cursor_w = 20;
                g.imgui.draw_list->AddRectFilled(f32x2 {tick_x - (k_cursor_w * 0.5f), wr.y},
                                                 f32x2 {tick_x + (k_cursor_w * 0.5f), wr.y + wr.h},
                                                 cursor_col,
                                                 k_corner_rounding * 0.7f);

                auto const pct = (int)(t_hover * 100.0f);
                String word;
                if (pct <= 20)
                    word = "small variation"_s;
                else if (pct <= 40)
                    word = "medium variation"_s;
                else if (pct <= 60)
                    word = "large variation"_s;
                else if (pct <= 80)
                    word = "huge variation"_s;
                else
                    word = "extreme variation"_s;
                hover_label = Format(g.scratch_arena, "{}% — {}", pct, word);
            }
        }

        if (hover_label.size) {
            if (auto const r = BoxRect(builder, hover_text_box)) {
                auto const wr = g.imgui.ViewportRectToWindowRect(*r);
                builder.fonts.Push(ToInt(FontType::BodyItalic));
                DEFER { builder.fonts.Pop(); };
                u32 const text_col = ToU32(Col {.c = Col::White, .alpha = 120});
                g.imgui.draw_list->AddTextInRect(wr,
                                                 text_col,
                                                 hover_label,
                                                 {
                                                     .justification = TextJustification::CentredRight,
                                                     .overflow_type = TextOverflowType::AllowOverflow,
                                                 });
            }
        }

        if (strip.button_fired || vary_btn.button_fired) {
            if (auto const r = BoxRect(builder, strip)) {
                auto const wr = g.imgui.ViewportRectToWindowRect(*r);
                f32 const half_icon = (wr.h - 2.0f) * 0.5f;
                f32 const min_x = wr.x + half_icon;
                f32 const max_x = wr.x + wr.w - half_icon;
                f32 const fire_x =
                    strip.button_fired
                        ? GuiIo().in.Mouse(MouseButton::Left).last_press.point.x
                        : min_x + (g.mid_panel_state.last_random_variation_amount * (max_x - min_x));
                f32 const t = Clamp((fire_x - min_x) / (max_x - min_x), 0.0f, 1.0f);
                LoadRandomVariation(g.engine, t);
                g.mid_panel_state.last_random_variation_amount = t;
                g.mid_panel_state.last_strip_fire_x = fire_x;
                g.imgui.StartAnimation(strip.imgui_id, 1.0f, 0.45f, true);
            }
        }
    }

    DoBox(builder,
          utility_row,
          {
              .size = {1, k_fill},
              .fill = Col {.c = Col::White, .alpha = 20},
          });

    auto const compare_section = DoBox(builder,
                                       utility_row,
                                       {
                                           .padding = {.tb = 10},
                                           .gap = 4,
                                           .direction = Direction::Column,
                                           .cross_align = CrossAlign::Start,
                                           .name = "perform.compare"_s,
                                       });

    DoSectionLabel(builder, compare_section, "COMPARE"_s);

    DoPinnedViewToggle(g, compare_section);
}

static void DoMacrosHeading(GuiBuilder& builder, GuiState& g, Box parent) {
    auto const heading =
        DoSectionMenuHeading(builder,
                             parent,
                             {
                                 .text = "MACROS"_s,
                                 .tooltip = "All the macros: their names, values and what they control."_s,
                             });
    DoSectionMenuFor(g,
                     heading,
                     {
                         .section = AllMacrosSection {},
                         .name = "Macros"_s,
                     },
                     heading.button_fired);
}

static void DoMacroKnob(GuiState& g, Box parent, u8 macro_index) {
    auto const inactive_reason = MacroInactiveReason(CreateParamActivityContext(g.engine.processor),
                                                     g.engine.processor.main_macro_destinations,
                                                     macro_index);
    DoKnobParameter(g,
                    parent,
                    g.engine.processor.main_params.DescribedValue(k_macro_params[macro_index]),
                    {
                        .width = 32,
                        .greyed_out = inactive_reason.size != 0,
                        .inactive_reason = inactive_reason,
                        .override_label = g.engine.macro_names[macro_index],
                    });
}

constexpr usize k_max_macros_in_column = 6;

static void DoMacrosColumn(GuiBuilder& builder, GuiState& g, Box parent, ShownMacros const& shown_macros) {
    ASSERT(shown_macros.size <= k_max_macros_in_column);
    auto const num_columns = Max(2uz, (shown_macros.size + 1) / 2);

    auto const column = DoBox(builder,
                              parent,
                              {
                                  .size = {((f32)num_columns * 70) + 20, k_fill},
                                  .padding = {.lr = 10, .tb = 10},
                                  .gap = 4,
                                  .direction = Direction::Column,
                                  .cross_align = CrossAlign::Start,
                                  .border = Col {.c = Col::White, .alpha = 20},
                                  .border_edges = 0b0100, // right
                                  .name = "perform.macros"_s,
                              });

    DoMacrosHeading(builder, g, column);

    auto const grid = DoBox(builder,
                            column,
                            {
                                .size = {k_fill, k_hug},
                                .margins = {.t = 14},
                                .gap = 8,
                                .direction = Direction::Column,
                                .cross_align = CrossAlign::Start,
                            });

    for (auto const row : Range(2uz)) {
        auto const grid_row = DoBox(builder,
                                    grid,
                                    {
                                        .id_extra = row,
                                        .size = {k_fill, k_hug},
                                        .gap = 4,
                                        .direction = Direction::Row,
                                        .cross_align = CrossAlign::Start,
                                    });

        for (auto const col : Range(num_columns)) {
            // Wrapper to give each knob equal space in the row
            auto const cell = DoBox(builder,
                                    grid_row,
                                    {
                                        .id_extra = col,
                                        .size = {k_fill, k_hug},
                                        .align = Align::Middle,
                                        .cross_align = CrossAlign::Middle,
                                    });

            auto const shown_index = (row * num_columns) + col;
            if (shown_index >= shown_macros.size) continue;
            DoMacroKnob(g, cell, shown_macros[shown_index]);
        }
    }
}

static void DoMacrosStrip(GuiBuilder& builder, GuiState& g, Box parent, ShownMacros const& shown_macros) {
    auto const strip = DoBox(builder,
                             parent,
                             {
                                 .size = {k_fill, k_hug},
                                 .padding = {.lr = 10, .t = 10, .b = 8},
                                 .gap = 7,
                                 .direction = Direction::Column,
                                 .cross_align = CrossAlign::Start,
                                 .border = Col {.c = Col::White, .alpha = 20},
                                 .border_edges = 0b0010, // bottom
                                 .name = "perform.macros"_s,
                             });

    DoMacrosHeading(builder, g, strip);

    auto const knobs_row = DoBox(builder,
                                 strip,
                                 {
                                     .size = {k_fill, k_hug},
                                     .direction = Direction::Row,
                                     .cross_align = CrossAlign::Start,
                                 });

    // There's a slot for every macro, so a knob's position doesn't depend on how many are shown.
    for (auto const slot_index : Range<usize>(k_num_macros)) {
        auto const slot = DoBox(builder,
                                knobs_row,
                                {
                                    .id_extra = slot_index,
                                    .size = {k_fill, k_hug},
                                    .align = Align::Middle,
                                    .cross_align = CrossAlign::Middle,
                                });

        if (slot_index >= shown_macros.size) continue;
        DoMacroKnob(g, slot, shown_macros[slot_index]);
    }
}

static String DescriptionColumnTooltip(GuiState const& g) {
    auto const& display = g.preset_description_display;
    bool const has_user_description = g.engine.pinned_snapshot.state.metadata.description.size != 0;

#define WRITE_DESCRIPTION_TOOLTIP_NOTE                                                                       \
    "When saving a preset, you can write a description of your own: a headline that goes next to the "       \
    "preset name at the top of Floe, and details that appear here."

    switch (display.kind) {
        case LongDescriptionKind::User:
        case LongDescriptionKind::UserContinued:
            return "The rest of this preset's description, written by whoever made it. The first part is shown next to the preset name at the top of Floe.\n\n" WRITE_DESCRIPTION_TOOLTIP_NOTE
                   ""_s;
        case LongDescriptionKind::Auto:
            if (has_user_description)
                return "An automatic summary of what's in this preset: its Instruments, how they loop, the character of the sound and so on. The preset's own description is short enough to fit next to the preset name at the top of Floe, so Floe fills this space with a summary instead.\n\n" WRITE_DESCRIPTION_TOOLTIP_NOTE
                       ""_s;
            if (display.bottom_text.size)
                return "This preset has no description of its own, so Floe has written one automatically from what's in it: its Instruments, how they loop, the character of the sound and so on. The opening line is next to the preset name at the top of Floe, and the rest is here.\n\n" WRITE_DESCRIPTION_TOOLTIP_NOTE
                       ""_s;
            return "This preset has no description of its own, so Floe has written a short one automatically next to the preset name at the top of Floe. It's a simple enough preset that there's nothing more to add here.\n\n" WRITE_DESCRIPTION_TOOLTIP_NOTE
                   ""_s;
    }

#undef WRITE_DESCRIPTION_TOOLTIP_NOTE

    return ""_s;
}

// The contents of the description column's scrolling viewport.
static void DoDescriptionText(GuiBuilder& builder, GuiState& g) {
    auto const& display = g.preset_description_display;
    bool const empty = !display.bottom_text.size;

    auto const text = empty ? "–"_s
                      : display.kind == LongDescriptionKind::UserContinued
                          ? (String)Format(g.scratch_arena, "…{}", display.bottom_text)
                          : display.bottom_text;

    if (auto const text_hash = Hash(text); text_hash != g.perform_description_scroll_text_hash) {
        g.perform_description_scroll_text_hash = text_hash;
        imgui::Context::SetYScroll(builder.imgui.curr_viewport, 0);
    }

    auto const root = DoBox(builder,
                            {
                                .size = {k_fill, k_hug},
                                .direction = Direction::Column,
                            });

    DoBox(builder,
          root,
          {
              .text = text,
              .font = FontType::BodyItalic,
              .text_colour = Col {.c = Col::White, .alpha = (u8)(empty ? 90 : 170)},
              .text_overflow = TextOverflow::Wrap,
              .size = {k_fill, k_hug},
          });

    // The viewport covers the column beneath it, so the column's tooltip is repeated for the whole viewport
    // rather than only where there's text.
    if (builder.IsInputAndRenderPass())
        Tooltip(builder,
                builder.imgui.MakeId("description-text"),
                builder.imgui.curr_viewport->visible_bounds,
                {.tooltip = DescriptionColumnTooltip(g)});
}

static void DoDescriptionColumn(GuiBuilder& builder, GuiState& g, Box parent) {
    constexpr f32 k_desc_column_width = 160;

    auto const& display = g.preset_description_display;

    // The right-hand padding is inside the text's viewport, where it holds the scrollbar.
    auto const column = DoBox(builder,
                              parent,
                              {
                                  .size = {k_desc_column_width, k_fill},
                                  .padding = {.l = 10, .tb = 10},
                                  .gap = 6,
                                  .direction = Direction::Column,
                                  .cross_align = CrossAlign::Start,
                                  .border = Col {.c = Col::White, .alpha = 20},
                                  .border_edges = 0b0001, // left
                                  .tooltip = DescriptionColumnTooltip(g),
                                  .name = "perform.description"_s,
                              });

    DoSectionLabel(builder, column, [&]() {
        switch (display.kind) {
            case LongDescriptionKind::UserContinued: return "DESCRIPTION (CONTINUED)"_s;
            case LongDescriptionKind::User: return "DESCRIPTION"_s;
            case LongDescriptionKind::Auto:
                return display.bottom_text.size ? "DESCRIPTION (AUTO)"_s : "DESCRIPTION"_s;
        }
        return ""_s;
    }());

    // The column's height is fixed, so text with too many lines to fit scrolls.
    DoBoxViewport(builder,
                  {
                      .run = [&g](GuiBuilder& builder) { DoDescriptionText(builder, g); },
                      .bounds = DoBox(builder,
                                      column,
                                      {
                                          .size = k_fill,
                                      }),
                      .imgui_id = SourceLocationHash(),
                      .viewport_config =
                          {
                              .draw_scrollbars = DrawGlassScrollbars,
                              .padding = {.r = k_scrollbar_width},
                              .scrollbar_padding = k_scrollbar_rhs_space,
                              .scrollbar_visibility = {imgui::ViewportScrollbarVisibility::Never,
                                                       imgui::ViewportScrollbarVisibility::Auto},
                              .scrollbar_inside_padding = true,
                          },
                      .debug_name = "PerformDescription",
                  });
}

constexpr u64 k_perform_collapsed_id = HashFnv1a("perform-panel-collapsed");

void SetPerformPanelCollapseState(GuiState& g, bool state) {
    persistent_store::SetFlag(g.shared_engine_systems.persistent_store, k_perform_collapsed_id, state);
}

void MidPanelPerformContent(GuiBuilder& builder,
                            GuiState& g,
                            GuiFrameContext const& frame_context,
                            Box parent,
                            Box) {
    // Root fills the entire mid panel area
    auto const root = DoBox(builder,
                            parent,
                            {
                                .size = k_fill,
                                .padding = {.lr = 0, .t = 15},
                                .direction = Direction::Column,
                                .cross_align = CrossAlign::Middle,
                            });

    // Preset info row: [prev] [info] [next]
    {
        constexpr f32 k_nav_btn_size = 32;

        auto const info_row = DoBox(builder,
                                    root,
                                    {
                                        .size = {k_fill, k_hug},
                                        .direction = Direction::Row,
                                        .align = Align::Middle,
                                        .cross_align = CrossAlign::Start,
                                    });

        auto const do_nav_button = [&](Box parent, String icon, String tooltip, u64 id_extra) {
            auto const btn = DoBox(builder,
                                   parent,
                                   {
                                       .id_extra = id_extra,
                                       .size = {k_nav_btn_size, k_nav_btn_size},
                                       .margins = {.t = 16},
                                       .align = Align::Middle,
                                       .cross_align = CrossAlign::Middle,
                                       .fill =
                                           ColSet {
                                               .base = Col {.c = Col::White, .alpha = 12},
                                               .hot = Col {.c = Col::White, .alpha = 25},
                                               .active = Col {.c = Col::White, .alpha = 35},
                                           },
                                       .radius = k_corner_rounding,
                                       .control_surface = ControlSurface::Normal,
                                       .button = true,
                                       .tooltip = tooltip,
                                   });
            DoBox(builder,
                  btn,
                  {
                      .text = icon,
                      .font = FontType::Icons,
                      .text_colour = Col {.c = Col::White, .alpha = 180},
                  });
            return btn;
        };

        auto const load_adjacent = [&](SearchDirection direction) {
            PresetBrowserContext context {
                .sample_library_server = g.shared_engine_systems.sample_library_server,
                .preset_server = g.shared_engine_systems.preset_server,
                .library_images = g.library_images,
                .item_previews = g.item_previews,
                .prefs = g.prefs,
                .engine = g.engine,
                .notifications = g.notifications,
                .persistent_store = g.shared_engine_systems.persistent_store,
                .file_trasher = g.file_trasher,
                .confirmation_dialog_state = g.confirmation_dialog_state,
                .rename_preset_dialog_state = g.rename_preset_dialog_state,
                .frame_context = frame_context,
            };
            context.Init(g.scratch_arena);
            DEFER { context.Deinit(); };
            LoadAdjacentPreset(context, g.preset_browser_state, direction);
        };

        auto const prev_btn = do_nav_button(
            info_row,
            ICON_FA_CARET_LEFT ""_s,
            "Step to the previous preset. This is a quick way to audition sounds without opening the browser, and works identically to the arrows next to the preset name at the top of Floe.\n\n" PRESET_BROWSER_FILTERS_TOOLTIP_NOTE
            ""_s,
            0);
        if (prev_btn.button_fired) load_adjacent(SearchDirection::Backward);

        DoPresetInfo(builder, g, frame_context, info_row);

        auto const next_btn = do_nav_button(
            info_row,
            ICON_FA_CARET_RIGHT ""_s,
            "Step to the next preset. This is a quick way to audition sounds without opening the browser, and works identically to the arrows next to the preset name at the top of Floe.\n\n" PRESET_BROWSER_FILTERS_TOOLTIP_NOTE
            ""_s,
            1);
        if (next_btn.button_fired) load_adjacent(SearchDirection::Forward);

        if (auto const r = BoxRect(builder, prev_btn))
            g.imgui.RegisterNamedRect("perform.prev-preset"_s, g.imgui.ViewportRectToWindowRect(*r));
        if (auto const r = BoxRect(builder, next_btn))
            g.imgui.RegisterNamedRect("perform.next-preset"_s, g.imgui.ViewportRectToWindowRect(*r));

        if (prev_btn.is_hot || next_btn.is_hot)
            StartScanningIfNeeded(g.engine.shared_engine_systems.preset_server);
    }

    // Folder name badge at the bottom of the top section
    if (auto const folder_name = PinnedPresetFolderName(g.engine); folder_name.size) {
        auto const badge = DoBox(builder,
                                 root,
                                 {
                                     .margins = {.t = 8},
                                     .padding = {.lr = 8, .tb = 4},
                                     .radius = k_corner_rounding,
                                     .tooltip = "The folder that this preset lives in."_s,
                                     .name = "perform.folder-badge"_s,
                                 });
        if (auto const r = BoxRect(builder, badge))
            DrawMidBlurredPanelSurface(g,
                                       frame_context,
                                       builder.imgui.ViewportRectToWindowRect(*r),
                                       LibraryForOverallBackground(g.engine));
        DoBox(builder,
              badge,
              {
                  .text = folder_name,
                  .font = FontType::Body,
                  .text_colour = Col {.c = Col::White, .alpha = 160},
              });
    }

    // Spacer pushes the central panel to the bottom
    DoBox(builder,
          root,
          {
              .size = {0, k_fill},
          });

    bool const collapsed =
        persistent_store::GetFlag(g.shared_engine_systems.persistent_store, k_perform_collapsed_id);

    // Collapse/expand toggle - generous click target with chevron icon at the bottom-centre.
    // The icon is hover-only when expanded, always visible when collapsed.
    {
        auto const toggle_bar = DoBox(
            builder,
            root,
            {
                .size = {300, 100},
                .align = Align::Middle,
                .cross_align = CrossAlign::End,
                .button = true,
                .tooltip =
                    collapsed
                        ? "Show the bottom panel again, with the macros, layers and preset description."_s
                        : "Hide the bottom panel so you can see the library's artwork in full. Click again to bring it back."_s,
            });

        // The screenshot shows the hover-only icon so the docs can point at it.
        auto const show_icon = collapsed || IsScreenshotRequest("perform"_s);
        DoBox(builder,
              toggle_bar,
              {
                  .text = (collapsed ? ICON_FA_CHEVRON_UP ""_s : ICON_FA_CHEVRON_DOWN ""_s),
                  .font = FontType::Icons,
                  .font_size = k_font_icons_size * 0.9f,
                  .text_colour =
                      ColSet {
                          .base = Col {.c = Col::White, .alpha = (u8)(show_icon ? 160 : 0)},
                          .hot = Col {.c = Col::White, .alpha = (u8)(collapsed ? 220 : 180)},
                          .active = Col {.c = Col::White, .alpha = 220},
                      },
                  .margins = {.b = 4},
                  .name = "perform.collapse-icon"_s,
              });

        if (toggle_bar.button_fired)
            persistent_store::SetFlag(g.shared_engine_systems.persistent_store,
                                      k_perform_collapsed_id,
                                      !collapsed);
    }

    if (!collapsed) {
        // Background image attribution (subtle, right-aligned)
        if (auto const bg_lib_id = LibraryForOverallBackground(g.engine)) {
            if (auto const maybe_lib = frame_context.lib_table.Find(*bg_lib_id)) {
                if (auto const lib = *maybe_lib; lib && lib->background_image_path) {
                    if (auto const attr =
                            lib->files_requiring_attribution.Find(*lib->background_image_path)) {
                        auto const attribution_text =
                            attr->license_name.size
                                ? Format(g.scratch_arena,
                                         "Image by {} / {}",
                                         attr->attributed_to,
                                         attr->license_name)
                                : Format(g.scratch_arena, "Image by {}", attr->attributed_to);
                        DoBox(builder,
                              root,
                              {
                                  .text = attribution_text,
                                  .font = FontType::BodyItalic,
                                  .text_colour = Col {.c = Col::White, .alpha = 90},
                                  .text_justify = TextJustification::CentredRight,
                                  .size = {k_fill, k_font_body_size},
                                  .margins = {.r = 10, .b = 4},
                              });
                    }
                }
            }
        }

        auto const central_panel = DoBox(builder,
                                         root,
                                         {
                                             .size = {k_fill, k_hug},
                                             .direction = Direction::Column,
                                             .cross_align = CrossAlign::Start,
                                         });

        if (auto const r = BoxRect(builder, central_panel))
            DrawMidBlurredPanelSurface(g,
                                       frame_context,
                                       builder.imgui.ViewportRectToWindowRect(*r),
                                       LibraryForOverallBackground(g.engine));

        auto const shown_macros = ShownMacroIndices(g.engine.processor.main_macro_destinations);
        bool const macros_in_strip = shown_macros.size > k_max_macros_in_column;

        if (macros_in_strip) DoMacrosStrip(builder, g, central_panel, shown_macros);

        auto const columns_row = DoBox(builder,
                                       central_panel,
                                       {
                                           .size = {k_fill, 170},
                                           .direction = Direction::Row,
                                           .cross_align = CrossAlign::Start,
                                       });

        if (!macros_in_strip) DoMacrosColumn(builder, g, columns_row, shown_macros);

        DoLayersColumn(builder, g, columns_row);

        DoDescriptionColumn(builder, g, columns_row);
    }
}
