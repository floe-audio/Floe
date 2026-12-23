// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "gui/panels/gui_legacy_params_panel.hpp"

#include <IconsFontAwesome6.h>

#include "base/foundation/utils/algorithm.hpp"

#include "shared/descriptors/param_descriptors.hpp"
#include "shared/state/legacy_param_logic.hpp"

#include "engine/engine.hpp"
#include "gui/core/gui_state.hpp"
#include "gui/elements/gui_constants.hpp"
#include "gui/elements/gui_modal.hpp"
#include "gui/elements/gui_param_elements.hpp"
#include "processor/processor.hpp"

static void DrawDarkModePanelBackground(imgui::Context const& imgui) {
    auto const rounding = WwToPixels(k_panel_rounding);
    auto const r = imgui.curr_viewport->unpadded_bounds;
    DrawDropShadow(*imgui.draw_list, r, {.rounding = rounding});
    imgui.draw_list->AddRectFilled(r, ToU32(k_dark_panel_back_col), rounding);
}

static bool IsVelocityLegacyParam(ParamIndex p) {
    if (auto const lp = LayerParamIndexAndLayerFor(p))
        return lp->param == LayerParamIndex::LegacyVelocityMapping;
    return p == ParamIndex::LegacyMasterVelocity;
}

static void ModerniseLegacyInSnapshot(StateSnapshot& snapshot, ParamIndex legacy) {
    if (IsVelocityLegacyParam(legacy)) {
        auto const strength = snapshot.LinearParam(ParamIndex::LegacyMasterVelocity);
        for (auto const layer_index : Range<u8>(k_num_layers)) {
            auto const legacy_pi =
                ParamIndexFromLayerParamIndex(layer_index, LayerParamIndex::LegacyVelocityMapping);
            auto const mode = (param_values::VelocityMappingMode)Round(snapshot.LinearParam(legacy_pi));
            snapshot.velocity_curve_points[layer_index] = ModerniseVelocityToCurve(mode, strength);
            snapshot.LinearParam(legacy_pi) = (f32)param_values::VelocityMappingMode::None;
        }
        snapshot.LinearParam(ParamIndex::LegacyMasterVelocity) = 0;
        return;
    }

    if (auto const mapping = WetDryMappingContaining(legacy);
        mapping && (legacy == mapping->legacy_wet || legacy == mapping->legacy_dry)) {
        ModerniseWetDryEffect(snapshot, *mapping, StateSource::PresetFile);
        return;
    }

    ModerniseLegacyParam(snapshot, legacy, StateSource::PresetFile);
}

static void LegacyParamRow(GuiBuilder& builder, GuiState& g, ParamDescriptor const& desc, Box parent) {
    builder.imgui.PushId(ToInt(desc.index));
    DEFER { builder.imgui.PopId(); };

    auto const row = DoBox(builder,
                           parent,
                           {
                               .size = {k_fill, k_hug},
                               .padding = {.lr = 8, .tb = 6},
                               .gap = 8,
                               .direction = Direction::Row,
                               .cross_align = CrossAlign::Middle,
                           });

    auto const text_column = DoBox(builder,
                                   row,
                                   {
                                       .gap = 1,
                                       .direction = Direction::Column,
                                       .cross_align = CrossAlign::Start,
                                   });

    DoBox(builder,
          text_column,
          {
              .text = desc.ModuleString(" › "),
              .font = FontType::Body,
              .text_colour = k_dark_text_dimmed_col,
          });

    DoBox(builder,
          text_column,
          {
              .text = desc.name,
              .font = FontType::Body,
              .text_colour = k_dark_text_col,
          });

    DoBox(builder,
          row,
          {
              .size = {k_fill, 0},
          });

    auto const right_group = DoBox(builder,
                                   row,
                                   {
                                       .gap = 12,
                                       .direction = Direction::Row,
                                       .cross_align = CrossAlign::Middle,
                                   });

    auto const dpv = g.engine.processor.main_params.DescribedValue(desc.index);
    switch (desc.value_type) {
        case ParamValueType::Float: {
            DoKnobParameter(g,
                            right_group,
                            dpv,
                            {
                                .width = 29,
                                .knob_highlight_col = {.c = Col::Highlight},
                                .knob_line_col = {.c = Col::Background0, .dark_mode = true},
                                .label = false,
                            });
            break;
        }
        case ParamValueType::Menu: {
            DoMenuParameter(g, right_group, dpv, {.width = 140, .label = false});
            break;
        }
        case ParamValueType::Bool: {
            DoButtonParameter(g, right_group, dpv, {.override_label = " "_s});
            break;
        }
        case ParamValueType::Int: {
            // TODO: add int parameter component
            break;
        }
    }

    auto const reset_btn = DoBox(
        builder,
        right_group,
        {
            .padding = {.lr = 6, .tb = 3},
            .gap = 4,
            .direction = Direction::Row,
            .cross_align = CrossAlign::Middle,
            .radius = k_corner_rounding,
            .button = true,
            .hit_margin = 4,
            .highlight = true,
            .tooltip =
                "Update just this parameter: hand control over to the current parameter, copying across the audibly-equivalent value so the sound doesn't change."_s,
        });

    DoBox(builder,
          reset_btn,
          {
              .text = ICON_FA_WAND_MAGIC_SPARKLES,
              .font = FontType::Icons,
              .text_colour = k_dark_text_dimmed_col,
          });

    DoBox(builder,
          reset_btn,
          {
              .text = "Update"_s,
              .font = FontType::Body,
              .text_colour = k_dark_text_dimmed_col,
          });

    if (reset_btn.button_fired) {
        BeginUndoableStep(g.engine, "Modernise legacy parameter"_s);
        DEFER { EndUndoableStep(g.engine); };
        auto snapshot = CurrentStateSnapshot(g.engine);
        ModerniseLegacyInSnapshot(snapshot, desc.index);
        ApplyState(g.engine.processor, snapshot, StateSource::InMemorySource);
    }
}

static void LegacyParamsPanelContent(GuiBuilder& builder, GuiState& g) {
    auto const panel = DoBox(builder,
                             {
                                 .size = k_fill,
                                 .padding = {.lrtb = k_default_spacing},
                                 .gap = k_default_spacing,
                                 .direction = Direction::Column,
                                 .cross_align = CrossAlign::Start,
                             });

    u32 const overriding_count = ({
        u32 count = 0;
        for (auto const& desc : k_param_descriptors) {
            if (!desc.flags.legacy) continue;
            if (IsLegacyParamOverridingModern(desc, g.engine.processor.main_params.LinearValue(desc.index)))
                ++count;
        }
        count;
    });
    bool const any_overriding = overriding_count > 0;

    // TL;DR / at-a-glance summary.
    {
        auto const tldr_box = DoBox(builder,
                                    panel,
                                    {
                                        .size = {k_fill, k_hug},
                                        .gap = 4,
                                        .direction = Direction::Column,
                                        .cross_align = CrossAlign::Start,
                                    });

        DoBox(
            builder,
            tldr_box,
            {
                .text =
                    any_overriding
                        ? "Your sound is intact. This project was saved with an older version of Floe that used slightly different parameter shapes. Floe is preserving the original sound by keeping those older shapes active — which is why a few controls on the main UI are temporarily locked.\n\nYou can safely update to the current parameters (the sound won't change), but please check for DAW automation first — see the note below the button. You don't have to update: Floe is stable either way, it's just easier to tweak the sound further once you've updated."_s
                        : "Nothing needs your attention right now.\n\nThis panel appears when a project is loaded from an older version of Floe that used slightly different parameter shapes. To preserve the original sound, Floe keeps the older shapes active and temporarily locks the matching modern controls. None are active in this project."_s,
                .font = FontType::Body,
                .text_colour = k_dark_text_dimmed_col,
                .text_overflow = TextOverflow::Wrap,
                .size = {k_fill, k_hug},
            });
    }

    // Modernise all button (only when there's something to modernise).
    if (any_overriding) {
        auto const action_group = DoBox(builder,
                                        panel,
                                        {
                                            .size = {k_fill, k_hug},
                                            .gap = 6,
                                            .direction = Direction::Column,
                                            .cross_align = CrossAlign::Start,
                                        });

        auto const modernise_btn = DoBox(
            builder,
            action_group,
            {
                .padding = {.lr = 10, .tb = 6},
                .gap = 6,
                .direction = Direction::Row,
                .cross_align = CrossAlign::Middle,
                .fill = Col {.c = Col::Surface1, .dark_mode = true},
                .radius = k_corner_rounding,
                .button = true,
                .highlight = true,
                .tooltip =
                    "Update every locked control to the current parameter, copying across an audibly-equivalent value so the sound doesn't change."_s,
            });

        DoBox(builder,
              modernise_btn,
              {
                  .text = ICON_FA_WAND_MAGIC_SPARKLES,
                  .font = FontType::Icons,
                  .text_colour = k_dark_text_col,
              });

        DoBox(builder,
              modernise_btn,
              {
                  .text = "Update all to current parameters"_s,
                  .font = FontType::Body,
                  .text_colour = k_dark_text_col,
              });

        // DAW-automation check: only the user can answer this — phrase it as a question.
        auto const warning_row = DoBox(builder,
                                       action_group,
                                       {
                                           .size = {k_fill, k_hug},
                                           .gap = 6,
                                           .direction = Direction::Row,
                                           .cross_align = CrossAlign::Start,
                                       });

        DoBox(builder,
              warning_row,
              {
                  .text = ICON_FA_TRIANGLE_EXCLAMATION,
                  .font = FontType::Icons,
                  .text_colour = Col {.c = Col::Yellow},
              });

        DoBox(
            builder,
            warning_row,
            {
                .text =
                    "Before updating: does your DAW have automation on any of these parameters? If yes, remove or re-create it on the new parameter first — otherwise the lock will return as soon as the automation moves the value off its default. Expand the list below to see which parameters to look for."_s,
                .font = FontType::Body,
                .text_colour = k_dark_text_dimmed_col,
                .text_overflow = TextOverflow::Wrap,
                .size = {k_fill, k_hug},
            });

        if (modernise_btn.button_fired) {
            BeginUndoableStep(g.engine, "Modernise all legacy parameters"_s);
            DEFER { EndUndoableStep(g.engine); };
            auto snapshot = CurrentStateSnapshot(g.engine);
            for (auto const& desc : k_param_descriptors) {
                if (!desc.flags.legacy) continue;
                if (!IsLegacyParamOverridingModern(desc, snapshot.LinearParam(desc.index))) continue;
                ModerniseLegacyInSnapshot(snapshot, desc.index);
            }
            ApplyState(g.engine.processor, snapshot, StateSource::InMemorySource);
        }
    }

    auto const collapsible_btn = [&](String text, bool& state, u64 loc_hash = SourceLocationHash()) {
        auto const btn = DoBox(builder,
                               panel,
                               {
                                   .id_extra = loc_hash,
                                   .gap = 4,
                                   .direction = Direction::Row,
                                   .cross_align = CrossAlign::Middle,
                                   .button = true,
                               });
        DoBox(builder,
              btn,
              {
                  .text = state ? ICON_FA_CARET_DOWN : ICON_FA_CARET_RIGHT,
                  .font = FontType::Icons,
                  .text_colour =
                      ColSet {
                          .base = k_dark_text_col,
                          .hot = k_dark_text_dimmed_col,
                          .active = k_dark_text_col,
                      },
              });
        DoBox(builder,
              btn,
              {
                  .text = text,
                  .font = FontType::Body,
                  .text_colour = k_dark_text_col,
              });

        if (btn.button_fired) state = !state;

        return state;
    };

    // Full explanation (collapsible).
    {
        static bool more_info_open = false;

        if (collapsible_btn("Why is this happening?", more_info_open)) {
            DoBox(
                builder,
                panel,
                {
                    .text =
                        "Floe never deletes parameters. When one needs to change in a way that would affect the sound, the older version stays around as a 'legacy' parameter so existing DAW automation keeps working exactly as before, and a new parameter is added to the main UI.\n\nWhen you load a preset, Floe updates automatically. When you load a DAW project, Floe can't — it has no way to tell which parameters your DAW is automating, and silently changing the target would break that automation. So the older parameter stays active, the matching modern control is locked, and a yellow warning badge appears that opens this panel.\n\nWhile locked, the modern control's knob position and any visualisers (filter response, EQ curve, envelope shape, etc.) reflect the modern parameter's underlying value — not the older value driving the audio. The sound is correct, but the on-screen display doesn't match.\n\nUpdating hands control back to the modern parameter and copies across an audibly-equivalent value so the sound doesn't change. Floe decides whether an older parameter is active purely by checking whether its value is at the default — so if you update while DAW automation is still writing, the lock will re-engage the moment automation moves the value off default. That's why removing or re-creating the automation in your DAW comes first.",
                    .font = FontType::Body,
                    .text_colour = k_dark_text_dimmed_col,
                    .text_overflow = TextOverflow::Wrap,
                    .size = {k_fill, k_hug},
                });
        }
    }

    // Param list.
    if (any_overriding) {
        static bool show_params = false;
        auto const list_label =
            Format(builder.arena, "Which parameters are affected? ({})", overriding_count);
        if (collapsible_btn(list_label, show_params)) {
            DoBox(
                builder,
                panel,
                {
                    .text =
                        "Look for these in your DAW's automation lanes before updating. You can also update a single parameter from its row."_s,
                    .font = FontType::Body,
                    .text_colour = k_dark_text_dimmed_col,
                    .text_overflow = TextOverflow::Wrap,
                    .size = {k_fill, k_hug},
                });

            auto const list = DoBox(builder,
                                    panel,
                                    {
                                        .size = {k_fill, k_hug},
                                        .gap = 2,
                                        .direction = Direction::Column,
                                        .cross_align = CrossAlign::Start,
                                    });

            for (auto const& desc : k_param_descriptors) {
                if (!desc.flags.legacy) continue;
                auto const linear_value = g.engine.processor.main_params.LinearValue(desc.index);
                if (!IsLegacyParamOverridingModern(desc, linear_value)) continue;
                LegacyParamRow(builder, g, desc, list);
            }
        }
    }
}

static void LegacyParamsPanel(GuiBuilder& builder, GuiState& g) {
    auto const root = DoModalRootBox(builder);

    {
        auto const title_container = DoBox(builder,
                                           root,
                                           {
                                               .size = {k_fill, k_hug},
                                               .padding = {.lrtb = k_default_spacing},
                                               .gap = k_default_spacing * 1.2f,
                                               .direction = Direction::Row,
                                               .align = Align::Justify,
                                           });

        DoBox(builder,
              title_container,
              {
                  .text = "Legacy Parameters",
                  .font = FontType::Heading1,
                  .text_colour = k_dark_text_col,
                  .size = {k_fill, k_font_heading1_size},
              });

        DoBox(builder,
              title_container,
              {
                  .text = ICON_FA_XMARK,
                  .font = FontType::Icons,
                  .text_colour = k_dark_text_dimmed_col,
                  .radius = k_corner_rounding,
                  .button =
                      imgui::ButtonConfig {
                          .closes_popup_or_modal = true,
                      },
                  .hit_margin = 8,
                  .highlight = true,
              });
    }

    DoModalDivider(builder, root, {.horizontal = true, .surface = GuiSurface::Dark});

    DoBoxViewport(builder,
                  {
                      .run = [&g](GuiBuilder& b) { LegacyParamsPanelContent(b, g); },
                      .bounds = DoBox(builder,
                                      root,
                                      {
                                          .size = {k_fill, k_fill},
                                          .align = Align::Middle,
                                      }),
                      .imgui_id = builder.imgui.MakeId("LegacyParamsContent"),
                      .viewport_config = k_dark_modal_subviewport,
                  });
}

constexpr bool k_debug_randomise_legacy_params_on_open = false;
static_assert(!k_debug_randomise_legacy_params_on_open || !PRODUCTION_BUILD,
              "k_debug_randomise_legacy_params_on_open must be off in production builds");

[[maybe_unused]] static void DebugRandomiseAllLegacyParams(AudioProcessor& processor) {
    auto seed = RandomSeed();
    for (auto const& desc : k_param_descriptors) {
        if (!desc.flags.legacy) continue;
        auto const v = RandomFloatInRange<f32>(seed, desc.linear_range.min, desc.linear_range.max);
        SetParameterValue(processor, desc.index, v, {});
    }
}

void DoLegacyParamsPanel(GuiBuilder& builder, GuiState& g) {
    if (!builder.imgui.IsModalOpen(k_legacy_params_panel_id)) return;

    if constexpr (k_debug_randomise_legacy_params_on_open) {
        static bool s_randomised_once = false;
        if (!s_randomised_once) {
            s_randomised_once = true;
            DebugRandomiseAllLegacyParams(g.engine.processor);
        }
    }

    auto viewport_config = k_default_modal_viewport;
    viewport_config.draw_background = DrawDarkModePanelBackground;
    viewport_config.exclusive_focus = false;
    viewport_config.close_on_click_outside = false;
    viewport_config.close_on_escape = false;

    auto const window_size = GuiIo().in.window_size.ToFloat2();
    auto const panel_size = WwToPixels(f32x2 {520, 480});
    auto const bounds = Rect {.pos = 0, .size = window_size}.CentredRect(panel_size);

    DoBoxViewport(builder,
                  {
                      .run = [&g](GuiBuilder& b) { LegacyParamsPanel(b, g); },
                      .bounds = bounds,
                      .imgui_id = k_legacy_params_panel_id,
                      .viewport_config = viewport_config,
                  });
}
