// Copyright 2024-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "gui/panels/gui_layer_subtabbed.hpp"

#include <IconsFontAwesome6.h>

#include "shared/descriptors/preference_descriptors.hpp"

#include "dsp/arpeggiator.hpp"
#include "engine/engine.hpp"
#include "engine/loop_modes.hpp"
#include "gui/controls/gui_arp_step_sequencer.hpp"
#include "gui/controls/gui_curve_map.hpp"
#include "gui/controls/gui_envelope.hpp"
#include "gui/controls/gui_filter_graphs.hpp"
#include "gui/controls/gui_lfo_display.hpp"
#include "gui/controls/gui_waveform.hpp"
#include "gui/core/gui_state.hpp"
#include "gui/elements/gui_common_elements.hpp"
#include "gui/elements/gui_constants.hpp"
#include "gui/elements/gui_element_drawing.hpp"
#include "gui/elements/gui_param_elements.hpp"
#include "gui/elements/gui_popup_menu.hpp"
#include "gui/panels/gui_common_browser.hpp"
#include "gui/panels/gui_layer_common.hpp"
#include "gui/panels/gui_macros.hpp"
#include "gui/panels/gui_section_menu.hpp"
#include "processor/granular.hpp"
#include "processor/layer_processor.hpp"
#include "processor/processor.hpp"

constexpr f32 k_page_row_gap_y = 7;
constexpr f32 k_page_row_gap_x = 7;
constexpr f32 k_knob_width = 36;
constexpr f32 k_section_toggle_extra_clickable_width = 20;

// Screenshots capture layer 0 only.
static void RegisterLayerNamedRect(GuiState& g, u8 layer_index, String name, Box box) {
    if (layer_index != 0) return;
    if (auto const r = BoxRect(g.builder, box))
        g.imgui.RegisterNamedRect(name, g.imgui.ViewportRectToWindowRect(*r));
}

// Screenshots of layer 0's PLAY tab in Granular Fixed mode.
static bool IsGranularScreenshotRequest() {
    for (auto const region : Array {"layer-playback-granular-fixed"_s,
                                    "granular-controls"_s,
                                    "granular-random"_s,
                                    "granular-harmony"_s,
                                    "granular-variation"_s})
        if (IsScreenshotRequest(region)) return true;
    return false;
}

static bool IsArpSectionScreenshotRequest() {
    for (auto const region :
         Array {"arp-step-settings"_s, "arp-sequence"_s, "arp-config"_s, "arp-fixed-notes"_s, "arp-sliced"_s})
        if (IsScreenshotRequest(region)) return true;
    return false;
}

static ParameterModule ModuleForPage(LayerPageType page) {
    switch (page) {
        case LayerPageType::Main: return ParameterModule::Main;
        case LayerPageType::Playback: return ParameterModule::Playback;
        case LayerPageType::Lfo: return ParameterModule::Lfo;
        case LayerPageType::Eq: return ParameterModule::Eq;
        case LayerPageType::Config: return ParameterModule::Config;
        case LayerPageType::Arp: return ParameterModule::Arp;
        case LayerPageType::Resonator: return ParameterModule::Resonator;
        case LayerPageType::Count: break;
    }
    PanicIfReached();
}

static String PageName(LayerPageType page) {
    switch (page) {
        case LayerPageType::Main: return "MAIN"_s;
        case LayerPageType::Playback: return "PLAY"_s;
        case LayerPageType::Eq: return "EQ"_s;
        case LayerPageType::Config: return "CFG"_s;
        case LayerPageType::Lfo: return "LFO"_s;
        case LayerPageType::Arp: return "ARP"_s;
        case LayerPageType::Resonator: return "RES"_s;
        case LayerPageType::Count: break;
    }
    PanicIfReached();
}

static String PageMenuName(LayerPageType page) {
    switch (page) {
        case LayerPageType::Main: return "Main"_s;
        case LayerPageType::Playback: return "Playback"_s;
        case LayerPageType::Eq: return "EQ"_s;
        case LayerPageType::Config: return "Config"_s;
        case LayerPageType::Lfo: return "LFO"_s;
        case LayerPageType::Arp: return "Arp"_s;
        case LayerPageType::Resonator: return "Resonator"_s;
        case LayerPageType::Count: break;
    }
    PanicIfReached();
}

// Shows the tab's menu when it's right-clicked, or straight away if open is true.
static void DoTabMenu(GuiState& g,
                      Box tab_button,
                      u8 layer_index,
                      ParameterModule tab_module,
                      String tab_name,
                      u64 id_extra,
                      bool open) {
    auto const right_click_id = SourceLocationHash() + id_extra;

    if (open) g.imgui.OpenPopupMenu(right_click_id, tab_button.imgui_id);

    if (layer_index == 0 && tab_module == ParameterModule::Main && IsScreenshotRequest("layer-tab-menu"_s) &&
        !g.imgui.IsPopupMenuOpen(right_click_id))
        g.imgui.OpenPopupMenu(right_click_id, tab_button.imgui_id);

    DoRightClickMenu(g, tab_button, right_click_id, [&](Box popup_root) {
        // A named wrapper so screenshots can find the menu.
        auto const root =
            DoBox(g.builder,
                  popup_root,
                  {
                      .direction = Direction::Column,
                      .name = layer_index == 0 && tab_module == ParameterModule::Main ? "layer-tab-menu"_s
                                                                                      : String {},
                  });
        DoSectionMenuItems(g,
                           root,
                           {
                               .section = ModuleTabSection {LayerModuleFromIndex(layer_index), tab_module},
                               .name = tab_name,
                           });
    });
}

static void DoLoopModeSelector(GuiState& g, Box parent, LayerProcessor& layer) {
    auto& params = g.engine.processor.main_params;
    auto const param = params.DescribedValue(layer.index, LayerParamIndex::LoopMode);
    auto const desired_loop_mode = param.IntValue<param_values::LoopMode>();
    auto const vol_env_on = layer.VolumeEnvelopeIsOn(params);
    auto const actual_loop_behaviour = ActualLoopBehaviour(layer.instrument, desired_loop_mode, vol_env_on);
    auto const default_loop_behaviour =
        ActualLoopBehaviour(layer.instrument, param_values::LoopMode::InstrumentDefault, vol_env_on);

    auto const default_mode_str =
        (String)Format(g.scratch_arena, "Default: {}", default_loop_behaviour.value.name);

    auto const row = DoMidPanelPrevNextRow(g.builder, parent, k_fill);
    if (layer.index == 0)
        if (auto const r = BoxRect(g.builder, row))
            g.imgui.RegisterNamedRect("playback.loop-selector"_s, g.imgui.ViewportRectToWindowRect(*r));

    Optional<f32> new_val {};

    // Text button showing current mode
    auto const menu_btn = DoBox(
        g.builder,
        row,
        {
            .text = actual_loop_behaviour.value.name,
            .text_colour =
                ColSet {
                    .base = k_glass_text_col,
                    .hot = k_glass_text_hot_col,
                },
            .text_justify = TextJustification::CentredLeft,
            .text_overflow = TextOverflow::DotsOnRight,
            .size = {k_fill, k_mid_button_height},
            .button = true,
            .tooltip = FunctionRef<String()> {[&]() -> String {
                AllocatingWriter buf {g.scratch_arena};
                FormatAppend(
                    buf,
                    "Select the Loop Mode for this layer. Floe can loop a portion of the sound for as long as you hold a note, so even a short sample can sustain indefinitely. Some Instruments come with loop points built in, while others let you set your own on the waveform.\n\nCurrently, {}.",
                    actual_loop_behaviour.value.description);
                if (desired_loop_mode == param_values::LoopMode::InstrumentDefault)
                    buf.Append(" That's this Instrument's default."_s);
                if (!actual_loop_behaviour.is_desired &&
                    desired_loop_mode != param_values::LoopMode::InstrumentDefault)
                    FormatAppend(buf,
                                 "\n\nYou've chosen {}, but that isn't available. {}",
                                 param_values::k_loop_mode_strings[ToInt(desired_loop_mode)],
                                 actual_loop_behaviour.reason);
                else if (actual_loop_behaviour.reason.size)
                    FormatAppend(buf, " {}", actual_loop_behaviour.reason);
                return buf.ToOwnedString();
            }},
        });

    // Popup menu
    auto const popup_id = (imgui::Id)(SourceLocationHash() ^ param.info.id);
    if (menu_btn.button_fired) g.imgui.OpenPopupMenu(popup_id, menu_btn.imgui_id);

    if (layer.index == 0 && IsScreenshotRequest("loop-mode-menu"_s) && !g.imgui.IsPopupMenuOpen(popup_id))
        g.imgui.OpenPopupMenu(popup_id, menu_btn.imgui_id);

    // NOTE: bounds is a Box so the run lambda is deferred - capture by value, not by reference.
    if (g.imgui.IsPopupMenuOpen(popup_id))
        DoBoxViewport(
            g.builder,
            {
                // This is a bit weird: it seems using a [=] capture-by-value here for the lambda results in
                // the lambda not being a trivially copyable type for some reason. To work around this, we add
                // this verbose lambda capture list.
                .run =
                    [desired_loop_mode = desired_loop_mode,
                     vol_env_on = vol_env_on,
                     default_mode_str = default_mode_str,
                     &g,
                     &layer](GuiBuilder&) {
                        auto const popup_root =
                            DoBox(g.builder,
                                  {
                                      .direction = Direction::Column,
                                      .name = layer.index == 0 ? "loop-mode-menu"_s : String {},
                                  });

                        auto const default_loop_behaviour =
                            ActualLoopBehaviour(layer.instrument,
                                                param_values::LoopMode::InstrumentDefault,
                                                vol_env_on);

                        auto const param_index =
                            ParamIndexFromLayerParamIndex(layer.index, LayerParamIndex::LoopMode);

                        for (auto const i : Range(ToInt(param_values::LoopMode::Count))) {
                            auto const mode = (param_values::LoopMode)i;
                            bool const is_selected = mode == desired_loop_mode;
                            auto const behaviour = ActualLoopBehaviour(layer.instrument, mode, vol_env_on);
                            auto const valid = behaviour.is_desired;

                            auto const item_text = (mode == param_values::LoopMode::InstrumentDefault)
                                                       ? default_mode_str
                                                       : param_values::k_loop_mode_strings[i];

                            AllocatingWriter tooltip_text {g.scratch_arena};
                            if (!valid) FormatAppend(tooltip_text, "Not available. {}\n\n", behaviour.reason);
                            tooltip_text.Append(LoopModeDescription(mode));
                            if (mode == param_values::LoopMode::InstrumentDefault) {
                                FormatAppend(tooltip_text,
                                             "\n\nFor {}, this means {}.",
                                             layer.InstName(),
                                             default_loop_behaviour.value.description);
                                if (auto const reason = default_loop_behaviour.reason; reason.size)
                                    FormatAppend(tooltip_text, " {}", reason);
                            }

                            auto const item = MenuItem(g.builder,
                                                       popup_root,
                                                       {
                                                           .text = item_text,
                                                           .tooltip = tooltip_text.WrittenString(),
                                                           .is_selected = is_selected,
                                                           .mode = valid ? MenuItemOptions::Mode::Active
                                                                         : MenuItemOptions::Mode::Dimmed,
                                                       },
                                                       (u64)i);
                            if (item.button_fired && mode != desired_loop_mode)
                                SetParameterValue(g.engine.processor, param_index, (f32)i, {});
                        }
                    },
                .bounds = menu_btn,
                .imgui_id = popup_id,
                .viewport_config = k_default_popup_menu_viewport,
            });

    // Prev/next arrows (skip invalid modes)
    auto const arrows = DoMidPanelPrevNextButtons(g.builder,
                                                  row,
                                                  {
                                                      .prev_tooltip = "Previous loop mode"_s,
                                                      .next_tooltip = "Next loop mode"_s,
                                                  });

    if (arrows.prev_fired || arrows.next_fired) {
        f32 const step = arrows.prev_fired ? -1.0f : 1.0f;
        auto check_val = (f32)param.IntValue<int>() + step;
        for (auto _ : Range(ToInt(param_values::LoopMode::Count))) {
            if (check_val < param.info.linear_range.min) check_val = param.info.linear_range.max;
            if (check_val > param.info.linear_range.max) check_val = param.info.linear_range.min;

            auto const mode = (param_values::LoopMode)(int)check_val;
            if (mode != param_values::LoopMode::InstrumentDefault) {
                if (auto const other = ActualLoopBehaviour(layer.instrument, mode, vol_env_on);
                    other.is_desired && other.value.id != actual_loop_behaviour.value.id) {
                    new_val = check_val;
                    break;
                }
            }
            check_val += step;
        }
    }

    if (auto const viewport_r = BoxRect(g.builder, menu_btn)) {
        auto const window_r = g.imgui.RegisterAndConvertRect(*viewport_r);

        if (new_val) SetParameterValue(g.engine.processor, param.info.index, *new_val, {});

        AddParamContextMenuBehaviour(g, window_r, menu_btn.imgui_id, param);
    }
}

// Run via DoBrowserOpenerViewport: while the layer's Instrument browser is open, the selector floats above
// the modal's dim and stays interactable, with the browser flush against it so the two read as one element.
static void DoInstSelectorContents(GuiState& g, GuiFrameContext const& frame_context, u8 layer_index) {
    auto& layer_obj = g.engine.Layer(layer_index);
    // Files that were dropped on the layer are with a drop handler, which will tell us what to load.
    auto const pending_drop = LayerPendingDropText(g.engine, layer_index, g.builder.arena);
    auto const inst_name = pending_drop ? *pending_drop : layer_obj.InstName();
    auto const browser_id = g.inst_browser_state[layer_index].id;

    // Selector row container
    auto const selector_box = DoBox(g.builder,
                                    {
                                        .size = PixelsToWw(g.imgui.CurrentVpSize()),
                                        .padding {.r = 3.44f},
                                        .direction = Direction::Row,
                                        .cross_align = CrossAlign::Middle,
                                    });

    // Background drawing
    if (auto const r = BoxRect(g.builder, selector_box)) {
        auto const window_r = g.imgui.ViewportRectToWindowRect(*r);
        auto const rounding = WwToPixels(k_corner_rounding);
        auto const corners = BrowserOpenerCornersToRound(g.imgui, browser_id);

        DrawControlSurface(g.imgui,
                           window_r,
                           ToU32(k_glass_control_back_col),
                           {.rounding = rounding, .rounded_corners = corners});

        // Timbre layer highlight
        if ((layer_obj.UsesTimbreLayering() &&
             (g.timbre_slider_is_held ||
              CcControllerMovedParamRecently(g.engine.processor, ParamIndex::MasterTimbre))) ||
            (layer_obj.UsesTimbreLayering2() &&
             (g.timbre_2_slider_is_held ||
              CcControllerMovedParamRecently(g.engine.processor, ParamIndex::MasterTimbre2)))) {
            g.imgui.draw_list->AddRectFilled(window_r,
                                             ToU32({.c = Col::White, .alpha = 41}),
                                             rounding,
                                             corners);
        }

        if (pending_drop) {
            g.imgui.draw_list->AddRectFilled(window_r,
                                             ToU32({.c = Col::White, .alpha = 36}),
                                             rounding,
                                             corners);
        }

        // Loading progress bar
        if (auto percent =
                g.engine.sample_lib_server_async_channel.instrument_loading_percents[(usize)layer_index].Load(
                    LoadMemoryOrder::Relaxed);
            percent != -1) {
            f32 const load_percent = (f32)percent / 100.0f;
            auto const min = window_r.Min();
            auto const max = f32x2 {window_r.x + Max(4.0f, window_r.w * load_percent), window_r.Bottom()};
            g.imgui.draw_list->AddRectFilled(min,
                                             max,
                                             ToU32({.c = Col::White, .alpha = 36}),
                                             rounding,
                                             corners);
            GuiIo().WakeupAtTimedInterval(g.redraw_counter, 0.1, SourceLocationHash());
        }
    }

    // Instrument name button (icon + text)
    Optional<TextureHandle> icon_tex {};
    if (layer_obj.instrument_id.tag == InstrumentType::Sampler) {
        auto const sample_inst_id = layer_obj.instrument_id.Get<sample_lib::InstrumentId>();
        auto const imgs = GetLibraryImages(g.library_images,
                                           g.imgui,
                                           sample_inst_id.library,
                                           g.shared_engine_systems.sample_library_server,
                                           LibraryImagesTypes::Icon);
        if (imgs.icon) icon_tex = GuiIo().in.renderer->GetTextureFromImage(*imgs.icon);
    }

    auto const inst_button = DoBox(
        g.builder,
        selector_box,
        {
            .size = {k_fill, k_hug},
            .direction = Direction::Row,
            .cross_align = CrossAlign::Middle,
            .button = true,
            .tooltip =
                layer_obj.instrument.tag != InstrumentType::None
                    ? "Open the Instrument Browser to choose a different Instrument for this layer. The Instrument is the sound source that this layer plays.\n\nRight-click for more options, including copying and pasting Instruments and whole layers."_s
                    : "Open the Instrument Browser to choose an Instrument for this layer. The Instrument is the sound source that this layer plays.\n\nThis layer is silent until it has an Instrument."_s,
            .name = layer_index == 0 ? "layer-top.inst-selector"_s : String {},
        });

    // Icon box
    if (icon_tex) {
        auto const icon_box = DoBox(g.builder,
                                    inst_button,
                                    {
                                        .size = {22.54f, k_fill},
                                    });
        if (auto const r = BoxRect(g.builder, icon_box)) {
            auto const icon_r = r->Reduced(r->h / 10);
            g.imgui.draw_list->AddImageRect(*icon_tex, g.imgui.ViewportRectToWindowRect(icon_r));
        }
    }

    // Text box
    DoBox(g.builder,
          inst_button,
          {
              .text = inst_name,
              .text_colour =
                  ColSet {
                      .base = k_glass_text_col,
                      .hot = k_glass_text_hot_col,
                      .active = k_glass_text_on_col,
                  },
              .text_justify = TextJustification::CentredLeft,
              .text_overflow = TextOverflow::DotsOnRight,
              .size = {k_fill, k_mid_button_height},
              .margins {.l = icon_tex ? 0.0f : 7.54f},
          });

    if (inst_button.button_fired) g.imgui.ToggleModalViewport(browser_id);

    // Right-click menu
    DoInstSelectorRightClickMenu(g, inst_button, layer_index);

    auto const nav_box = DoBox(g.builder,
                               selector_box,
                               {
                                   .direction = Direction::Row,
                                   .cross_align = CrossAlign::Middle,
                                   .name = layer_index == 0 ? "layer-top.inst-navigation"_s : String {},
                               });

    // Prev/next buttons
    auto const prev_next = DoMidPanelPrevNextButtons(
        g.builder,
        nav_box,
        {
            .prev_tooltip =
                "Step to the previous Instrument. A quick way to audition sounds without opening the browser.\n\n" INSTRUMENT_BROWSER_FILTERS_TOOLTIP_NOTE
                ""_s,
            .next_tooltip =
                "Step to the next Instrument. A quick way to audition sounds without opening the browser.\n\n" INSTRUMENT_BROWSER_FILTERS_TOOLTIP_NOTE
                ""_s,
        });

    auto const make_browser_context = [&]() -> InstBrowserContext {
        return {
            .layer = layer_obj,
            .sample_library_server = g.shared_engine_systems.sample_library_server,
            .library_images = g.library_images,
            .item_previews = g.item_previews,
            .engine = g.engine,
            .prefs = g.prefs,
            .notifications = g.notifications,
            .persistent_store = g.shared_engine_systems.persistent_store,
            .file_trasher = g.file_trasher,
            .confirmation_dialog_state = g.confirmation_dialog_state,
            .frame_context = frame_context,
        };
    };

    if (prev_next.prev_fired) {
        auto context = make_browser_context();
        LoadAdjacentInstrument(context, g.inst_browser_state[layer_index], SearchDirection::Backward);
    }
    if (prev_next.next_fired) {
        auto context = make_browser_context();
        LoadAdjacentInstrument(context, g.inst_browser_state[layer_index], SearchDirection::Forward);
    }

    // Shuffle button
    auto const shuffle_btn = DoMidPanelIconButton(
        g.builder,
        nav_box,
        {.icon = MidPanelIcon::Shuffle,
         .tooltip =
             "Jump to a random Instrument. A quick way to stumble upon sounds you might not have picked yourself.\n\n" INSTRUMENT_BROWSER_FILTERS_TOOLTIP_NOTE
             ""_s});
    if (shuffle_btn.button_fired) {
        auto context = make_browser_context();
        LoadRandomInstrument(context, g.inst_browser_state[layer_index]);
    }

    // Unload button
    auto const has_instrument = layer_obj.instrument_id.tag != InstrumentType::None;
    auto const unload_btn = DoMidPanelIconButton(
        g.builder,
        nav_box,
        {
            .icon = MidPanelIcon::Unload,
            .tooltip =
                has_instrument
                    ? "Clear the Instrument from this layer. The layer becomes empty: with no sound source, it won't make any sound."_s
                    : "Clear the Instrument from this layer. There's nothing to clear right now, as this layer is already empty."_s,
            .greyed_out = !has_instrument,
        });
    if (unload_btn.button_fired && has_instrument)
        LoadInstrument(g.engine, layer_index, InstrumentType::None);
}

static void DoInstSelector(GuiState& g, GuiFrameContext const& frame_context, u8 layer_index, Box root) {
    auto const row = DoBox(g.builder,
                           root,
                           {
                               .size = {k_fill, k_mid_button_height},
                               .gap = 4,
                               .direction = Direction::Row,
                           });

    // The layer's number stands for the layer as a whole. It's here rather than with the mixer controls so
    // that it's also available when the layer is empty.
    auto const layer_number = DoBox(g.builder,
                                    row,
                                    {
                                        .id_extra = layer_index,
                                        .size = {18, k_fill},
                                        .direction = Direction::Row,
                                        .align = Align::Middle,
                                        .cross_align = CrossAlign::Middle,
                                        .fill = k_glass_control_back_col,
                                        .radius = k_corner_rounding,
                                        .button = true,
                                        .tooltip = LayerMenuTooltip(g, layer_index),
                                        .tooltip_footer = k_section_menu_tooltip_footer,
                                        .name = layer_index == 0 ? "layer-top.number"_s : String {},
                                    });
    DoBox(g.builder,
          layer_number,
          {
              .text = Format(g.scratch_arena, "{}", layer_index + 1),
              .font = FontType::Heading3,
              .text_colour =
                  ColSet {
                      .base = Col {.c = Col::White, .alpha = 170},
                      .hot = Col {.c = Col::White, .alpha = 230},
                      .active = Col {.c = Col::White, .alpha = 255},
                  },
              .text_justify = TextJustification::Centred,
          });
    DrawMenuNotch(g.builder,
                  layer_number,
                  Col {.c = Col::White, .alpha = (u8)(layer_number.is_hot ? 230 : 130)});
    DoLayerMenu(g, layer_number, layer_index, layer_number.button_fired);

    auto const bounds = DoBox(g.builder,
                              row,
                              {
                                  .size = k_fill,
                              });

    g.imgui.PushId(layer_index);
    DEFER { g.imgui.PopId(); };
    DoBrowserOpenerViewport(
        g.builder,
        {
            .browser_id = g.inst_browser_state[layer_index].id,
            .browser_state = g.inst_browser_state[layer_index].common_state,
            .viewport_id = g.imgui.MakeId("inst-selector"),
            .bounds = bounds,
            .run = [&g, &frame_context, layer_index](
                       GuiBuilder&) { DoInstSelectorContents(g, frame_context, layer_index); },
            .debug_name = "inst-selector",
        });
}

void DoInstrumentInfoStrip(GuiState& g, u8 layer_index, Box parent) {
    auto& layer_processor = g.engine.processor.layer_processors[layer_index];

    if (layer_processor.instrument.tag == InstrumentType::None) return;

    // Collect info segments to display, separated by dot dividers
    BoundedArray<String, 6> segments {};

    switch (layer_processor.instrument.tag) {
        case InstrumentType::WaveformSynth: {
            Append(segments, "Oscillator waveform"_s);
            Append(segments, "Play mode, reverse and loop don't apply"_s);
            break;
        }
        case InstrumentType::Sampler: {
            auto const& inst = layer_processor.instrument
                                   .Get<sample_lib_server::ResourcePointer<sample_lib::LoadedInstrument>>();
            auto const num_regions = inst->instrument.regions.size;
            if (inst->instrument.category == sample_lib::SamplerCategory::Empty) {
                Append(segments, "Empty instrument"_s);
            } else if (inst->instrument.category == sample_lib::SamplerCategory::Sliced) {
                Append(segments, "Sliced"_s);
                auto const& smpl = *inst->audio_datas[0];
                Append(segments,
                       Format(g.scratch_arena, "{} slices", inst->instrument.regions[0].slices.size));
                if (smpl.channels == 1) Append(segments, "Mono"_s);
                Append(segments,
                       Format(g.scratch_arena, "{.2} s", (f64)smpl.num_frames / (f64)smpl.sample_rate));
            } else if (inst->instrument.category == sample_lib::SamplerCategory::SingleSample) {
                Append(segments, "Single sample"_s);
                auto const& smpl = *inst->audio_datas[0];
                if (smpl.channels == 1) Append(segments, "Mono"_s);
                Append(segments,
                       Format(g.scratch_arena, "{.2} s", (f64)smpl.num_frames / (f64)smpl.sample_rate));
                Append(segments,
                       Format(g.scratch_arena,
                              "Root key {}",
                              NoteName((u7)inst->instrument.regions[0].root_key)));
            } else {
                Append(segments, "Multisample instrument"_s);
                Append(segments, Format(g.scratch_arena, "{} samples", num_regions));
            }
            break;
        }
        case InstrumentType::None: break;
    }

    if (!segments.size) return;

    auto const strip = DoBox(g.builder,
                             parent,
                             {
                                 .size = {k_fill, 20},
                                 .gap = 6,
                                 .direction = Direction::Row,
                                 .cross_align = CrossAlign::Middle,
                             });

    Optional<Rect> text_bounds {};
    for (auto const i : Range(segments.size)) {
        if (i > 0) {
            auto const dot = DoBox(g.builder,
                                   strip,
                                   {
                                       .id_extra = i,
                                       .size = {3, 3},
                                   });
            if (auto const r = BoxRect(g.builder, dot)) {
                auto const window_r = g.imgui.ViewportRectToWindowRect(*r);
                g.imgui.draw_list->AddCircleFilled(window_r.Centre(),
                                                   window_r.w / 2,
                                                   ToU32(k_glass_text_dimmed_col));
            }
        }

        auto const text = DoBox(g.builder,
                                strip,
                                {
                                    .id_extra = i,
                                    .text = segments[i],
                                    .font = FontType::Heading3,
                                    .text_colour = k_glass_text_dimmed_col,
                                    .text_justify = TextJustification::CentredLeft,
                                });
        if (auto const r = BoxRect(g.builder, text)) {
            auto const window_r = g.imgui.ViewportRectToWindowRect(*r);
            text_bounds = text_bounds ? Rect::FromMinMax(::Min(text_bounds->Min(), window_r.Min()),
                                                         ::Max(text_bounds->Max(), window_r.Max()))
                                      : window_r;
        }
    }
    if (layer_index == 0 && text_bounds) g.imgui.RegisterNamedRect("playback.sample-info"_s, *text_bounds);
}

static void DoMixerRow(GuiState& g, u8 layer_index, Box root) {
    auto& params = g.engine.processor.main_params;

    constexpr f32 k_vol_slider_width = 16;
    constexpr f32 k_vol_slider_height = 75;

    auto const container = DoBox(g.builder,
                                 root,
                                 {
                                     .size = {k_fill, k_hug},
                                     .gap = 24,
                                     .direction = Direction::Row,
                                     .align = Align::Middle,
                                 });

    // Mute/Solo column (vertical)
    DoMuteSoloButtons(g,
                      container,
                      params.DescribedValue(layer_index, LayerParamIndex::Mute),
                      params.DescribedValue(layer_index, LayerParamIndex::Solo),
                      {.vertical = true, .name = layer_index == 0 ? "layer-top.mute-solo"_s : String {}});

    // Volume: peak meter + vertical slider
    {
        auto const vol_col = DoBox(g.builder,
                                   container,
                                   {
                                       .gap = 4,
                                       .direction = Direction::Row,
                                       .name = layer_index == 0 ? "layer-top.volume"_s : String {},
                                   });

        // Peak meter
        auto const& layer_processor = g.engine.processor.layer_processors[layer_index];
        auto const peak_meter_options = DrawPeakMeterOptions {
            .flash_when_clipping = false,
            .show_min_max_markers = true,
            .min_db = -60,
            .max_db = 12,
            .show_warning_zones = false,
        };
        auto const meter_box = DoBox(g.builder,
                                     vol_col,
                                     {
                                         .size = {k_peak_meter_standard_width, k_vol_slider_height},
                                         .tooltip = FunctionRef<String()> {[&]() -> String {
                                             return Format(g.builder.arena,
                                                           "Level of this layer's output.\n\n{}",
                                                           PeakMeterTooltipText(g.builder.arena,
                                                                                layer_processor.peak_meter,
                                                                                peak_meter_options)
                                                               .tooltip);
                                         }},
                                         .value_popup = FunctionRef<String()> {[&]() -> String {
                                             return PeakMeterTooltipText(g.builder.arena,
                                                                         layer_processor.peak_meter,
                                                                         peak_meter_options)
                                                 .value_popup;
                                         }},
                                     });
        if (auto const r = BoxRect(g.builder, meter_box))
            DrawPeakMeter(g.imgui,
                          g.imgui.ViewportRectToWindowRect(*r),
                          &layer_processor.peak_meter,
                          peak_meter_options);

        // Volume slider
        {
            auto const volume_param = params.DescribedValue(layer_index, LayerParamIndex::Volume);
            DoVerticalSliderParameter(
                g,
                vol_col,
                volume_param,
                {
                    .width = k_vol_slider_width,
                    .height = k_vol_slider_height,
                    .voice_blips_01 =
                        VoiceBlips01(g, layer_index, param_values::MpeDestination::Volume, volume_param),
                });
        }
    }

    // Middle column: Pan knob + Stereo Width knob
    {
        auto const mid_col = DoBox(g.builder,
                                   container,
                                   {
                                       .gap = 6,
                                       .direction = Direction::Column,
                                       .align = Align::Middle,
                                       .cross_align = CrossAlign::Middle,
                                       .name = layer_index == 0 ? "layer-top.pan-stereo"_s : String {},
                                   });

        DoKnobParameter(g,
                        mid_col,
                        params.DescribedValue(layer_index, LayerParamIndex::Pan),
                        {
                            .width = 30,
                            .bidirectional = true,
                        });

        DoKnobParameter(g,
                        mid_col,
                        params.DescribedValue(layer_index, LayerParamIndex::StereoWidth),
                        {
                            .width = 30,
                            .bidirectional = true,
                        });
    }

    // Right column: Pitch + Detune
    {
        auto const right_col = DoBox(g.builder,
                                     container,
                                     {
                                         .gap = 4,
                                         .direction = Direction::Column,
                                         .align = Align::Middle,
                                         .cross_align = CrossAlign::Middle,
                                         .name = layer_index == 0 ? "layer-top.tuning"_s : String {},
                                     });

        DoKnobParameter(g,
                        right_col,
                        params.DescribedValue(layer_index, LayerParamIndex::TuneCents),
                        {
                            .width = 30,
                            .bidirectional = true,
                        });

        DoIntParameter(g,
                       right_col,
                       params.DescribedValue(layer_index, LayerParamIndex::TuneSemitone),
                       {
                           .width = 58,
                           .always_show_plus = true,
                       });
    }
}

static void DoWhitespace(GuiBuilder& builder, Box parent, f32 height, u64 loc_hash = SourceLocationHash()) {
    DoBox(builder,
          parent,
          {
              .id_extra = loc_hash,
              .size = {1, height},
          });
}

static void DoPageTabs(GuiState& g, u8 layer_index, Box parent) {
    auto& params = g.engine.processor.main_params;
    auto& layer_state = g.layer_panel_states[layer_index];

    auto const tabs_row = DoBox(g.builder,
                                parent,
                                {
                                    .size = {k_fill, k_hug},
                                    .padding = {.lr = 3, .tb = 3},
                                    .gap = 2,
                                    .direction = Direction::Row,
                                    .align = Align::Middle,
                                    .cross_align = CrossAlign::Middle,
                                    .fill = Col {.c = Col::Black, .alpha = 20},
                                    .radius = k_panel_rounding,
                                    .name = layer_index == 0 ? "layer.page-tabs"_s : String {},
                                });

    constexpr Array k_page_display_order {
        LayerPageType::Playback,
        LayerPageType::Main,
        LayerPageType::Lfo,
        LayerPageType::Eq,
        LayerPageType::Resonator,
        LayerPageType::Arp,
        LayerPageType::Config,
    };
    static_assert(k_page_display_order.size == ToInt(LayerPageType::Count));

    auto const experimental_params =
        prefs::GetBool(g.prefs, PreferenceDescriptor(Preference::ExperimentalParams));

    for (auto const page_type : k_page_display_order) {
        if (page_type == LayerPageType::Resonator && !experimental_params) continue;
        auto const i = ToInt(page_type);
        bool const is_selected = page_type == layer_state.selected_page;
        bool const tab_has_active_content = ({
            bool result = false;
            switch (page_type) {
                case LayerPageType::Lfo:
                    result = params.BoolValue(layer_index, LayerParamIndex::LfoOn);
                    break;
                case LayerPageType::Eq: result = params.BoolValue(layer_index, LayerParamIndex::EqOn); break;
                case LayerPageType::Resonator:
                    result = params.BoolValue(layer_index, LayerParamIndex::ResonatorOn);
                    break;
                case LayerPageType::Arp:
                    result = g.engine.processor.layer_processors[layer_index].arp_state.on_for_gui.Load(
                        LoadMemoryOrder::Relaxed);
                    break;
                case LayerPageType::Main:
                case LayerPageType::Playback:
                case LayerPageType::Config:
                case LayerPageType::Count: break;
            }
            result;
        });

        auto const name = PageName(page_type);

        auto const tooltip = [&]() -> String {
            switch (page_type) {
                case LayerPageType::Main: return "Shape this layer's volume envelope and filter."_s;
                case LayerPageType::Playback:
                    return "Choose how the Instrument plays: play mode, looping, reverse and granular settings."_s;
                case LayerPageType::Eq: return "Equalise this layer's tone; the dot shows the EQ is on."_s;
                case LayerPageType::Resonator:
                    return "Bring a musical pitch out of this layer's sound with filters that follow the keys you play; the dot shows the Resonator is on."_s;
                case LayerPageType::Config:
                    return "Set how this layer responds to your keyboard: key range, transpose, velocity curve, pitch bend and MPE."_s;
                case LayerPageType::Lfo:
                    return "Modulate a parameter with a low-frequency oscillator; the dot shows the LFO is on."_s;
                case LayerPageType::Arp:
                    return "Turn held notes into rhythmic patterns; the dot shows the arpeggiator is on."_s;
                case LayerPageType::Count: PanicIfReached();
            }
            return {};
        }();

        auto const tab_btn =
            DoTabButton(g.builder,
                        tabs_row,
                        name,
                        {
                            .is_selected = is_selected,
                            .show_dot_indicator = tab_has_active_content,
                            .show_menu_notch = is_selected,
                            .tooltip = FunctionRef<String()> {[&]() -> String { return tooltip; }},
                            .tooltip_footer = is_selected ? k_section_menu_tooltip_footer
                                                          : k_section_menu_right_click_tooltip_footer,
                        },
                        (u64)i);

        if (tab_btn.button_fired && !is_selected) layer_state.selected_page = page_type;

        DoTabMenu(g,
                  tab_btn,
                  layer_index,
                  ModuleForPage(page_type),
                  PageMenuName(page_type),
                  (u64)(i + (layer_index * 16)),
                  tab_btn.button_fired && is_selected);
    }

    // Auto-switch tab when a macro destination knob is being interacted
    if (g.macros_gui_state.active_destination_knob) {
        auto const param =
            LayerParamIndexAndLayerFor(*g.macros_gui_state.active_destination_knob->dest.param_index);
        if (param && param->layer_num == layer_index) {
            auto const k_desc = ParamDescriptorAt(ParamIndexFromLayerParamIndex(layer_index, param->param));
            Optional<LayerPageType> new_page {};
            if (k_desc.module_parts.size >= 2) {
                switch (k_desc.module_parts[1]) {
                    case ParameterModule::Main: new_page = LayerPageType::Main; break;
                    case ParameterModule::Playback: new_page = LayerPageType::Playback; break;
                    case ParameterModule::Lfo: new_page = LayerPageType::Lfo; break;
                    case ParameterModule::Eq: new_page = LayerPageType::Eq; break;
                    case ParameterModule::Config: new_page = LayerPageType::Config; break;
                    case ParameterModule::Arp: new_page = LayerPageType::Arp; break;
                    case ParameterModule::Resonator:
                        if (experimental_params) new_page = LayerPageType::Resonator;
                        break;
                    default: break;
                }
            }
            if (new_page && *new_page != layer_state.selected_page) {
                layer_state.selected_page = *new_page;
                GuiIo().out.IncreaseUpdateInterval(GuiFrameOutput::UpdateInterval::ImmediatelyUpdate);
            }
        }
    }
}

static void DoFilterPage(GuiState& g, u8 layer_index, Box parent) {
    auto& layer = g.engine.Layer(layer_index);
    auto& params = g.engine.processor.main_params;
    bool const filter_on = params.BoolValue(layer_index, LayerParamIndex::FilterOn);
    bool const greyed_out = !filter_on;

    constexpr f32 k_small_knob_w = 24.0f;

    auto const page = DoBox(g.builder,
                            parent,
                            {
                                .size = k_fill,
                                .margins = {.t = 15},
                                .direction = Direction::Column,
                                .cross_align = CrossAlign::Start,
                            });

    RegisterLayerNamedRect(
        g,
        layer_index,
        "main.filter-on"_s,
        DoButtonParameter(g,
                          page,
                          params.DescribedValue(layer_index, LayerParamIndex::FilterOn),
                          {.extra_clickable_width = k_section_toggle_extra_clickable_width}));

    DoWhitespace(g.builder, page, 8);

    // Visual filter at top.
    {
        auto const vis_box = DoBox(g.builder,
                                   page,
                                   {
                                       .size = {k_fill, 80},
                                       .name = layer_index == 0 ? "main.filter-graph"_s : String {},
                                   });
        if (auto const r = BoxRect(g.builder, vis_box)) DoFilterGraph(g, layer_index, *r, greyed_out);
    }

    DoWhitespace(g.builder, page, 12);

    // Envelope and controls side by side.
    auto const bottom_row = DoBox(g.builder,
                                  page,
                                  {
                                      .size = {k_fill, k_hug},
                                      .gap = 12,
                                      .direction = Direction::Row,
                                  });

    // Type menu + compact knobs.
    {
        auto const controls_col = DoBox(g.builder,
                                        bottom_row,
                                        {
                                            .gap = 8,
                                            .direction = Direction::Column,
                                            .cross_align = CrossAlign::Middle,
                                            .name = layer_index == 0 ? "main.filter-controls"_s : String {},
                                        });

        DoMenuParameter(g,
                        controls_col,
                        params.DescribedValue(layer_index, LayerParamIndex::FilterType),
                        {
                            .width = 120,
                            .greyed_out = greyed_out,
                            .label = false,
                        });

        auto const knobs_row = DoBox(g.builder,
                                     controls_col,
                                     {
                                         .gap = 12,
                                         .direction = Direction::Row,
                                         .align = Align::Middle,
                                         .cross_align = CrossAlign::Middle,
                                     });

        {
            auto const cutoff_param = params.DescribedValue(layer_index, LayerParamIndex::FilterCutoff);
            DoKnobParameter(
                g,
                knobs_row,
                cutoff_param,
                {
                    .width = k_small_knob_w,
                    .greyed_out = greyed_out,
                    .voice_blips_01 =
                        VoiceBlips01(g, layer_index, param_values::MpeDestination::Filter, cutoff_param),
                });
        }
        DoKnobParameter(g,
                        knobs_row,
                        params.DescribedValue(layer_index, LayerParamIndex::FilterResonance),
                        {
                            .width = k_small_knob_w,
                            .greyed_out = greyed_out,
                        });
        DoKnobParameter(g,
                        knobs_row,
                        params.DescribedValue(layer_index, LayerParamIndex::FilterEnvAmount),
                        {
                            .width = k_small_knob_w,
                            .greyed_out = greyed_out,
                            .bidirectional = true,
                        });
    }

    // Narrower envelope.
    {
        auto const envelope_box = DoBox(g.builder,
                                        bottom_row,
                                        {
                                            .size = {k_fill, 60},
                                            .name = layer_index == 0 ? "main.filter-envelope"_s : String {},
                                        });

        bool const env_greyed_out =
            greyed_out || (params.LinearValue(layer_index, LayerParamIndex::FilterEnvAmount) == 0);
        if (auto const r = BoxRect(g.builder, envelope_box))
            DoEnvelopeGui(g,
                          layer,
                          *r,
                          env_greyed_out,
                          {LayerParamIndex::FilterAttack,
                           LayerParamIndex::FilterDecay,
                           LayerParamIndex::FilterSustain,
                           LayerParamIndex::FilterRelease},
                          GuiEnvelopeType::Filter,
                          k_nullopt);
    }
}

static void DoEqPage(GuiState& g, u8 layer_index, Box parent) {
    auto& params = g.engine.processor.main_params;
    bool const greyed_out = !params.BoolValue(layer_index, LayerParamIndex::EqOn);

    constexpr f32 k_small_knob_w = 24.0f;

    auto const page = DoBox(g.builder,
                            parent,
                            {
                                .size = k_fill,
                                .direction = Direction::Column,
                                .cross_align = CrossAlign::Start,
                            });

    // EqOn heading
    RegisterLayerNamedRect(
        g,
        layer_index,
        "eq.on"_s,
        DoButtonParameter(g,
                          page,
                          params.DescribedValue(layer_index, LayerParamIndex::EqOn),
                          {.extra_clickable_width = k_section_toggle_extra_clickable_width}));

    DoWhitespace(g.builder, page, 8);

    // Visual EQ at top.
    {
        auto const vis_box = DoBox(g.builder,
                                   page,
                                   {
                                       .size = {k_fill, 140},
                                       .name = layer_index == 0 ? "eq.graph"_s : String {},
                                   });
        if (auto const r = BoxRect(g.builder, vis_box)) DoEqGraph(g, layer_index, *r, greyed_out);
    }

    DoWhitespace(g.builder, page, 16);

    // Compact band control rows at the bottom.
    auto const bands_container = DoBox(g.builder,
                                       page,
                                       {
                                           .size = {k_fill, k_hug},
                                           .gap = 8,
                                           .direction = Direction::Column,
                                           .name = layer_index == 0 ? "eq.bands"_s : String {},
                                       });

    auto const do_eq_band_row = [&](LayerParamIndex type_param,
                                    LayerParamIndex freq_param,
                                    LayerParamIndex reso_param,
                                    LayerParamIndex gain_param,
                                    u8 band_number) {
        auto const row = DoBox(g.builder,
                               bands_container,
                               {
                                   .id_extra = band_number,
                                   .size = {k_fill, k_hug},
                                   .gap = 20,
                                   .direction = Direction::Row,
                                   .align = Align::Middle,
                                   .cross_align = CrossAlign::Middle,
                               });

        auto const label_and_menu = DoBox(g.builder,
                                          row,
                                          {
                                              .gap = 5,
                                              .direction = Direction::Row,
                                              .cross_align = CrossAlign::Middle,
                                          });

        DoBox(g.builder,
              label_and_menu,
              {
                  .text = Format(g.scratch_arena, "{}", band_number),
                  .text_colour = greyed_out ? k_glass_text_dimmed_col : k_glass_text_col,
                  .text_justify = TextJustification::CentredLeft,
                  .size = {8, k_font_body_size},
              });

        DoMenuParameter(g,
                        label_and_menu,
                        params.DescribedValue(layer_index, type_param),
                        {
                            .width = 135,
                            .greyed_out = greyed_out,
                            .label = false,
                        });

        DoKnobParameter(g,
                        row,
                        params.DescribedValue(layer_index, freq_param),
                        {
                            .width = k_small_knob_w,
                            .greyed_out = greyed_out,
                        });
        DoKnobParameter(g,
                        row,
                        params.DescribedValue(layer_index, reso_param),
                        {
                            .width = k_small_knob_w,
                            .greyed_out = greyed_out,
                        });
        auto const eq_type = params.DescribedValue(layer_index, type_param).IntValue<param_values::EqType>();
        auto const gain_greyed = greyed_out || !param_values::EqTypeUsesGain(eq_type);
        DoKnobParameter(g,
                        row,
                        params.DescribedValue(layer_index, gain_param),
                        {
                            .width = k_small_knob_w,
                            .greyed_out = gain_greyed,
                            .bidirectional = true,
                        });
    };

    do_eq_band_row(LayerParamIndex::EqType1,
                   LayerParamIndex::EqFreq1,
                   LayerParamIndex::EqResonance1,
                   LayerParamIndex::EqGain1,
                   1);

    do_eq_band_row(LayerParamIndex::EqType2,
                   LayerParamIndex::EqFreq2,
                   LayerParamIndex::EqResonance2,
                   LayerParamIndex::EqGain2,
                   2);

    do_eq_band_row(LayerParamIndex::EqType3,
                   LayerParamIndex::EqFreq3,
                   LayerParamIndex::EqResonance3,
                   LayerParamIndex::EqGain3,
                   3);
}

static void DoResonatorPage(GuiState& g, u8 layer_index, Box parent) {
    auto& params = g.engine.processor.main_params;
    bool const greyed_out = !params.BoolValue(layer_index, LayerParamIndex::ResonatorOn);

    auto const page = DoBox(g.builder,
                            parent,
                            {
                                .size = k_fill,
                                .direction = Direction::Column,
                                .cross_align = CrossAlign::Start,
                            });

    RegisterLayerNamedRect(
        g,
        layer_index,
        "resonator.on"_s,
        DoButtonParameter(g,
                          page,
                          params.DescribedValue(layer_index, LayerParamIndex::ResonatorOn),
                          {.extra_clickable_width = k_section_toggle_extra_clickable_width}));

    DoWhitespace(g.builder, page, 8);

    {
        auto const graph_box = DoBox(g.builder,
                                     page,
                                     {
                                         .size = {k_fill, 110},
                                         .name = layer_index == 0 ? "resonator.graph"_s : String {},
                                     });
        if (auto const r = BoxRect(g.builder, graph_box)) DoResonatorGraph(g, layer_index, *r, greyed_out);
    }

    DoWhitespace(g.builder, page, 20);

    auto const knobs_row = DoBox(g.builder,
                                 page,
                                 {
                                     .size = {k_fill, k_hug},
                                     .gap = 30,
                                     .direction = Direction::Row,
                                     .align = Align::Middle,
                                     .name = layer_index == 0 ? "resonator.knobs"_s : String {},
                                 });
    for (auto const param_index : Array {LayerParamIndex::ResonatorMix,
                                         LayerParamIndex::ResonatorFocus,
                                         LayerParamIndex::ResonatorHarmonics,
                                         LayerParamIndex::ResonatorDetune}) {
        DoKnobParameter(g,
                        knobs_row,
                        params.DescribedValue(layer_index, param_index),
                        {
                            .width = k_knob_width,
                            .greyed_out = greyed_out,
                            .inactive_reason = "Resonator is off"_s,
                        });
    }

    DoWhitespace(g.builder, page, 16);

    auto const interval_row = DoBox(g.builder,
                                    page,
                                    {
                                        .size = {k_fill, k_hug},
                                        .direction = Direction::Row,
                                        .align = Align::Middle,
                                        .name = layer_index == 0 ? "resonator.interval"_s : String {},
                                    });
    DoIntParameter(g,
                   interval_row,
                   params.DescribedValue(layer_index, LayerParamIndex::ResonatorInterval),
                   {
                       .width = 76,
                       .greyed_out = greyed_out,
                       .always_show_plus = true,
                       .unit = "st"_s,
                   });
}

struct VariationButtonOptions {
    LayerParamIndex variation_mode_param;
    LayerParamIndex seed_param;
    String description;
    bool greyed_out;
};

static Box DoVariationButton(GuiState& g, u8 layer_index, Box row, VariationButtonOptions const& options) {
    auto& params = g.engine.processor.main_params;
    auto const variation_mode =
        params.IntValue<param_values::VariationMode>(layer_index, options.variation_mode_param);

    auto const btn = DoMidPanelIconButton(
        g.builder,
        row,
        {
            .icon = MidPanelIcon::Seed,
            .tooltip = Format(g.scratch_arena,
                              "{}\n\nCurrently: {}",
                              options.description,
                              param_values::k_variation_mode_strings[ToInt(variation_mode)]),
            .greyed_out = options.greyed_out,
            .is_on = variation_mode != param_values::VariationMode::DifferentOnEveryNote,
        });

    auto const popup_id = (imgui::Id)(SourceLocationHash() ^ ((u64)layer_index << 8) ^
                                      (u64)ToInt(options.variation_mode_param));
    if (btn.button_fired) g.imgui.OpenPopupMenu(popup_id, btn.imgui_id);

    auto const is_screenshot_subject =
        layer_index == 0 && options.variation_mode_param == LayerParamIndex::GranularVariationMode &&
        IsScreenshotRequest("granular-variation"_s);
    if (is_screenshot_subject && !g.imgui.IsPopupMenuOpen(popup_id))
        g.imgui.OpenPopupMenu(popup_id, btn.imgui_id);

    // bounds is a Box so the run lambda is deferred: locals must be captured by value.
    if (g.imgui.IsPopupMenuOpen(popup_id)) {
        DoBoxViewport(
            g.builder,
            {
                .run =
                    [&g,
                     layer_index,
                     is_screenshot_subject,
                     variation_mode_param_index = options.variation_mode_param,
                     seed_param_index = options.seed_param](GuiBuilder&) {
                        auto& params = g.engine.processor.main_params;
                        auto const mode_param =
                            params.DescribedValue(layer_index, variation_mode_param_index);
                        auto const seed_param = params.DescribedValue(layer_index, seed_param_index);

                        auto const root =
                            DoBox(g.builder,
                                  {
                                      .padding = {.lr = 8, .tb = 6},
                                      .gap = 6,
                                      .direction = Direction::Column,
                                      .name = is_screenshot_subject ? "granular.variation-menu"_s : String {},
                                  });

                        auto const seed_greyed_out = mode_param.IntValue<param_values::VariationMode>() ==
                                                     param_values::VariationMode::DifferentOnEveryNote;

                        auto const do_row = [&](DescribedParamValue const& param,
                                                bool greyed_out,
                                                u64 loc_hash = SourceLocationHash()) {
                            auto const param_row = DoBox(g.builder,
                                                         root,
                                                         {
                                                             .id_extra = loc_hash,
                                                             .gap = k_page_row_gap_x,
                                                             .direction = Direction::Row,
                                                             .cross_align = CrossAlign::Middle,
                                                         });
                            DoBox(g.builder,
                                  param_row,
                                  {
                                      .text = param.info.gui_label,
                                      .text_colour = greyed_out ? k_glass_text_dimmed_col : k_glass_text_col,
                                      .text_justify = TextJustification::CentredRight,
                                      .size = {70, k_font_body_size},
                                      .tooltip = FunctionRef<String()> {[&]() -> String {
                                          return ParamTooltipText(param, g.builder.arena, greyed_out);
                                      }},
                                  });
                            return param_row;
                        };

                        constexpr f32 k_width = 190;

                        DoMenuParameter(g,
                                        do_row(mode_param, false),
                                        mode_param,
                                        {.width = k_width, .label = false});

                        DoIntParameter(g,
                                       do_row(seed_param, seed_greyed_out),
                                       seed_param,
                                       {
                                           .width = k_width,
                                           .greyed_out = seed_greyed_out,
                                           .label = false,
                                       });
                    },
                .bounds = btn,
                .imgui_id = popup_id,
                .viewport_config = k_dark_popup_menu_viewport,
            });
    }

    return btn;
}

static void DoLfoPage(GuiState& g, u8 layer_index, Box parent) {
    auto& params = g.engine.processor.main_params;
    bool const greyed_out = !params.BoolValue(layer_index, LayerParamIndex::LfoOn);

    auto const page = DoBox(g.builder,
                            parent,
                            {
                                .size = k_fill,
                                .gap = k_page_row_gap_y,
                                .direction = Direction::Column,
                                .cross_align = CrossAlign::Middle,
                            });

    // LfoOn
    RegisterLayerNamedRect(
        g,
        layer_index,
        "lfo.on"_s,
        DoButtonParameter(g,
                          DoBox(g.builder,
                                page,
                                {
                                    .size = {k_fill, k_hug},
                                    .direction = Direction::Row,
                                }),
                          params.DescribedValue(layer_index, LayerParamIndex::LfoOn),
                          {.extra_clickable_width = k_section_toggle_extra_clickable_width}));

    DoWhitespace(g.builder, page, 6);

    // Visual display of the LFO shape.
    auto const vis_box = DoBox(g.builder,
                               page,
                               {
                                   .size = {k_fill, 70},
                                   .name = layer_index == 0 ? "lfo.display"_s : String {},
                               });
    // We defer it so it's drawn using the latest versions of parameter values that might have been modified
    // by a GUI element in this function.
    DEFER {
        if (auto const r = BoxRect(g.builder, vis_box)) DoLfoDisplay(g, layer_index, *r, greyed_out);
    };

    DoWhitespace(g.builder, page, 10);

    // Menu + label rows
    auto const menu_rows = DoBox(g.builder,
                                 page,
                                 {
                                     .gap = k_page_row_gap_y,
                                     .direction = Direction::Column,
                                     .cross_align = CrossAlign::Middle,
                                     .name = layer_index == 0 ? "lfo.menus"_s : String {},
                                 });
    auto const do_menu_label_row = [&](LayerParamIndex param_index,
                                       String warning_tooltip = {},
                                       FunctionRef<void(Box)> do_extra_row_buttons = {},
                                       u64 loc_hash = SourceLocationHash()) {
        auto const param = params.DescribedValue(layer_index, param_index);

        auto const row = DoBox(g.builder,
                               menu_rows,
                               {
                                   .id_extra = loc_hash,
                                   .direction = Direction::Row,
                                   .cross_align = CrossAlign::Middle,
                               });

        auto const label_cell = DoBox(g.builder,
                                      row,
                                      {
                                          .size = {48, k_font_body_size},
                                          .padding = {.r = k_page_row_gap_x},
                                          .gap = 3,
                                          .direction = Direction::Row,
                                          .align = Align::End,
                                          .cross_align = CrossAlign::Middle,
                                      });

        if (warning_tooltip.size)
            DoBox(g.builder,
                  label_cell,
                  {
                      .text = ICON_FA_TRIANGLE_EXCLAMATION,
                      .font = FontType::Icons,
                      .text_colour = {Col {.c = Col::Yellow}},
                      .value_popup = warning_tooltip,
                  });

        DoBox(g.builder,
              label_cell,
              {
                  .text = param.info.gui_label,
                  .text_colour = greyed_out ? k_glass_text_dimmed_col : k_glass_text_col,
              });

        auto const tooltip = ({
            auto t = ParamTooltipText(param, g.builder.arena, greyed_out);
            if (warning_tooltip.size) t = Format(g.builder.arena, "{}\n\n{}", t, warning_tooltip);
            t;
        });

        DoMenuParameter(g,
                        row,
                        param,
                        {
                            .width = 145,
                            .greyed_out = greyed_out,
                            .label = false,
                            .override_tooltip = tooltip,
                            .tooltip_avoid_box = &row,
                            .do_extra_row_buttons = do_extra_row_buttons,
                        });
    };

    auto const dest_warning = ({
        String s {};
        if (!greyed_out) {
            switch (
                params.IntValue<param_values::LfoDestination>(layer_index, LayerParamIndex::LfoDestination)) {
                case param_values::LfoDestination::Filter:
                    if (!params.BoolValue(layer_index, LayerParamIndex::FilterOn))
                        s = "The filter is off, so the LFO has nothing to move right now. Switch the filter on from the MAIN tab to hear it."_s;
                    break;

                case param_values::LfoDestination::GranularPosition:
                    if (params.IntValue<param_values::PlayMode>(layer_index, LayerParamIndex::PlayMode) !=
                        param_values::PlayMode::GranularFixed)
                        s = "Grain Position only has an effect in Granular Fixed play mode, so the LFO isn't doing anything right now. Choose that mode from the PLAY tab to hear it."_s;
                    break;

                case param_values::LfoDestination::Volume:
                case param_values::LfoDestination::Pan:
                case param_values::LfoDestination::Pitch:
                case param_values::LfoDestination::Count: break;
            }
        }
        s;
    });

    do_menu_label_row(LayerParamIndex::LfoDestination, dest_warning);
    do_menu_label_row(
        LayerParamIndex::LfoShape,
        {},
        param_values::LfoShapeIsRandom(
            params.IntValue<param_values::LfoShape>(layer_index, LayerParamIndex::LfoShape))
            ? FunctionRef<void(Box)> {[&](Box row) {
                  DoVariationButton(
                      g,
                      layer_index,
                      row,
                      {
                          .variation_mode_param = LayerParamIndex::LfoVariationMode,
                          .seed_param = LayerParamIndex::LfoSeed,
                          .description =
                              "Choose whether each note gets a different random pattern or plays back the exact same pattern every time."_s,
                          .greyed_out = greyed_out,
                      });
              }}
            : FunctionRef<void(Box)> {});
    do_menu_label_row(LayerParamIndex::LfoRestart);

    DoWhitespace(g.builder, page, 5);

    // Knobs row: Amount + Rate column
    {
        auto const knobs_row = DoBox(g.builder,
                                     page,
                                     {
                                         .gap = 20,
                                         .direction = Direction::Row,
                                         .align = Align::Middle,
                                         .name = layer_index == 0 ? "lfo.knobs"_s : String {},
                                     });

        {
            auto const amount_param = params.DescribedValue(layer_index, LayerParamIndex::LfoAmount);
            DoKnobParameter(
                g,
                knobs_row,
                amount_param,
                {
                    .width = k_knob_width,
                    .greyed_out = greyed_out,
                    .bidirectional = true,
                    .inactive_reason = "LFO is off"_s,
                    .voice_blips_01 =
                        VoiceBlips01(g, layer_index, param_values::MpeDestination::LfoAmount, amount_param),
                });
        }

        // Rate column
        auto const rate_col = DoBox(g.builder,
                                    knobs_row,
                                    {
                                        .gap = 3,
                                        .direction = Direction::Column,
                                        .align = Align::Middle,
                                        .cross_align = CrossAlign::Middle,
                                    });

        if (params.BoolValue(layer_index, LayerParamIndex::LfoSyncSwitch)) {
            auto const rate_param = params.DescribedValue(layer_index, LayerParamIndex::LfoRateTempoSynced);
            DoMenuParameter(g,
                            rate_col,
                            rate_param,
                            {
                                .greyed_out = greyed_out,
                                .override_tooltip = ParamTooltipText(rate_param, g.builder.arena, greyed_out),
                            });
        } else {
            DoKnobParameter(g,
                            rate_col,
                            params.DescribedValue(layer_index, LayerParamIndex::LfoRateHz),
                            {
                                .width = k_knob_width,
                                .greyed_out = greyed_out,
                                .inactive_reason = "LFO is off"_s,
                            });
        }

        auto const sync_param = params.DescribedValue(layer_index, LayerParamIndex::LfoSyncSwitch);
        DoButtonParameter(g,
                          rate_col,
                          sync_param,
                          {
                              .width = k_hug,
                              .greyed_out = greyed_out,
                              .override_tooltip = ParamTooltipText(sync_param, g.builder.arena, greyed_out),
                          });
    }
}

static void DoConfigPage(GuiState& g, u8 layer_index, Box parent) {
    auto& layer = g.engine.Layer(layer_index);
    auto& params = g.engine.processor.main_params;

    constexpr auto k_play_label_width = 105;
    constexpr auto k_control_width = 76;
    constexpr auto k_narrow_control_width = 76;
    constexpr auto k_narrow_control_gap_x = 3;
    constexpr auto k_wide_control_width = 156;

    auto const page = DoBox(g.builder,
                            parent,
                            {
                                .size = k_fill,
                                .margins = {.t = 15},
                                .gap = 6,
                                .direction = Direction::Column,
                                .cross_align = CrossAlign::Middle,
                            });

    // Helper for int dragger + label rows (Transpose, PitchBend)
    auto const do_int_label_row = [&](LayerParamIndex param_index, u64 loc_hash = SourceLocationHash()) {
        auto const param = params.DescribedValue(layer_index, param_index);

        auto const row = DoBox(g.builder,
                               page,
                               {
                                   .id_extra = loc_hash,
                                   .gap = k_page_row_gap_x,
                                   .direction = Direction::Row,
                                   .cross_align = CrossAlign::Middle,
                               });

        DoBox(g.builder,
              row,
              {
                  .text = param.info.gui_label,
                  .text_colour = k_glass_text_col,
                  .text_justify = TextJustification::CentredRight,
                  .size = {k_play_label_width, k_font_body_size},
                  .tooltip = FunctionRef<String()> {[&]() -> String { return param.info.tooltip; }},
              });

        DoIntParameter(g,
                       row,
                       param,
                       {
                           .width = k_control_width,
                           .label = false,
                       });
        return row;
    };

    RegisterLayerNamedRect(g,
                           layer_index,
                           "config.transpose"_s,
                           do_int_label_row(LayerParamIndex::MidiTranspose));

    RegisterLayerNamedRect(g,
                           layer_index,
                           "config.pitch-bend-range"_s,
                           do_int_label_row(LayerParamIndex::PitchBendRange));

    // Keytrack
    {
        auto const param = params.DescribedValue(layer_index, LayerParamIndex::Keytrack);
        bool const state = param.BoolValue();

        auto const row = DoBox(g.builder,
                               page,
                               {
                                   .id_extra = (u64)param.info.id,
                                   .gap = k_page_row_gap_x,
                                   .direction = Direction::Row,
                                   .cross_align = CrossAlign::Middle,
                                   .button = true,
                                   .tooltip = FunctionRef<String()> {[&]() -> String {
                                       return ParamTooltipText(param, g.builder.arena);
                                   }},
                                   .tooltip_footer = ParamClickableTooltipFooter(param),
                               });

        DoBox(g.builder,
              row,
              {
                  .text = param.info.gui_label,
                  .text_colour =
                      ColSet {
                          .base = k_glass_text_col,
                          .hot = k_glass_text_hot_col,
                      },
                  .text_justify = TextJustification::CentredRight,
                  .size = {k_play_label_width, k_font_body_size},
              });

        DoToggleIcon(g.builder,
                     row,
                     {
                         .state = state,
                         .width = k_control_width,
                         .justify = TextJustification::CentredLeft,
                     });

        if (row.button_fired)
            SetParameterValue(g.engine.processor, param.info.index, state ? 0.0f : 1.0f, {});

        AddParamContextMenuBehaviour(g, row, param);
        RegisterLayerNamedRect(g, layer_index, "config.keytrack"_s, row);
    }

    // Monophonic mode
    {
        auto const param = params.DescribedValue(layer_index, LayerParamIndex::MonophonicMode);
        auto const is_legato =
            param.IntValue<param_values::MonophonicMode>() == param_values::MonophonicMode::Legato;

        auto const row = DoBox(g.builder,
                               page,
                               {
                                   .gap = k_narrow_control_gap_x,
                                   .direction = Direction::Row,
                                   .cross_align = CrossAlign::Middle,
                               });

        DoBox(g.builder,
              row,
              {
                  .text = param.info.gui_label,
                  .text_colour = k_glass_text_col,
                  .text_justify = TextJustification::CentredRight,
                  .size = {k_play_label_width, k_font_body_size},
                  .margins {.r = k_page_row_gap_x - k_narrow_control_gap_x},
                  .tooltip = FunctionRef<String()> {[&]() -> String { return param.info.tooltip; }},
              });

        // In Legato mode the menu makes room for the legato time, keeping the row's overall width.
        DoMenuParameter(g,
                        row,
                        param,
                        {
                            .width = (f32)(is_legato ? k_wide_control_width - k_narrow_control_gap_x -
                                                           k_narrow_control_width
                                                     : k_wide_control_width),
                            .label = false,
                        });

        if (is_legato)
            DoIntParameter(g,
                           row,
                           params.DescribedValue(layer_index, LayerParamIndex::LegatoTime),
                           {
                               .width = k_narrow_control_width,
                               .unit = "ms"_s,
                               .label = false,
                           });

        RegisterLayerNamedRect(g, layer_index, "config.monophonic"_s, row);
    }

    // MPE press/slide routing: summary button that opens a popup editor
    {
        auto const press_dest = params.DescribedValue(layer_index, LayerParamIndex::MpePressDestination);
        auto const slide_dest = params.DescribedValue(layer_index, LayerParamIndex::MpeSlideDestination);
        bool const mpe_enabled =
            g.engine.processor.performance_settings.Load(LoadMemoryOrder::Relaxed).mpe_enabled;
        auto const row = DoBox(g.builder,
                               page,
                               {
                                   .gap = k_page_row_gap_x,
                                   .direction = Direction::Row,
                                   .cross_align = CrossAlign::Middle,
                               });

        DoBox(
            g.builder,
            row,
            {
                .text = "MPE"_s,
                .text_colour = k_glass_text_col,
                .text_justify = TextJustification::CentredRight,
                .size = {k_play_label_width, k_font_body_size},
                .tooltip =
                    "MIDI Polyphonic Expression (MPE) gives every note its own channel, so a compatible keyboard can shape one note of a chord without touching the rest. Floe always applies per-note pitch bend; press and slide are yours to route here.\n\n"
                    "MPE has to be switched on in the Performance Controls panel first."_s,
            });

        // Like MenuOpenButton, but the summary mixes icon-font and body-font segments.
        auto const menu_btn = DoBox(
            g.builder,
            row,
            {
                .size = {k_wide_control_width, k_hug},
                .padding = {.lr = k_button_padding_x, .tb = k_button_padding_y},
                .gap = 4,
                .direction = Direction::Row,
                .align = Align::Justify,
                .cross_align = CrossAlign::Middle,
                .fill = k_glass_control_back_col,
                .radius = k_corner_rounding,
                .control_surface = ControlSurface::Normal,
                .button = true,
                .highlight = true,
                .tooltip =
                    "Open this layer's press and slide routing. The summary shows what each is set to: the target icon is press, the up-down arrow is slide.\n\n"
                    "This needs a MIDI Polyphonic Expression (MPE) keyboard, and MPE switched on in the Performance Controls panel."_s,
            });

        auto const summary_colours = ColSet {
            .base = k_glass_text_col,
            .hot = k_glass_text_hot_col,
        };

        {
            auto const segments = DoBox(g.builder,
                                        menu_btn,
                                        {
                                            .gap = 6,
                                            .direction = Direction::Row,
                                            .cross_align = CrossAlign::Middle,
                                        });

            auto const do_segment =
                [&](String icon, DescribedParamValue const& dest, u64 loc_hash = SourceLocationHash()) {
                    auto const segment = DoBox(g.builder,
                                               segments,
                                               {
                                                   .id_extra = loc_hash,
                                                   .gap = 3,
                                                   .direction = Direction::Row,
                                                   .cross_align = CrossAlign::Middle,
                                               });
                    DoBox(g.builder,
                          segment,
                          {
                              .text = icon,
                              .font = FontType::Icons,
                              .font_size = 10,
                              .text_colour = k_glass_text_dimmed_col,
                          });
                    DoBox(g.builder,
                          segment,
                          {
                              .text = ParamMenuText(dest.info.index, dest.LinearValue()),
                              .text_colour = summary_colours,
                          });
                };

            if (!mpe_enabled) {
                DoBox(g.builder,
                      segments,
                      {
                          .text = "Inactive"_s,
                          .text_colour =
                              ColSet {
                                  .base = k_glass_text_dimmed_col,
                                  .hot = k_glass_text_col,
                              },
                      });
            } else {
                do_segment(ICON_FA_BULLSEYE, press_dest);
                do_segment(ICON_FA_UP_DOWN, slide_dest);
            }
        }

        DoBox(g.builder,
              menu_btn,
              {
                  .text = ICON_FA_CARET_DOWN,
                  .font = FontType::Icons,
                  .text_colour = summary_colours,
              });

        auto const popup_id = (imgui::Id)(SourceLocationHash() ^ (u64)layer_index);
        if (menu_btn.button_fired) g.imgui.OpenPopupMenu(popup_id, menu_btn.imgui_id);

        // bounds is a Box so the run lambda is deferred: locals must be captured by value.
        if (g.imgui.IsPopupMenuOpen(popup_id)) {
            DoBoxViewport(
                g.builder,
                {
                    .run =
                        [&g, layer_index, mpe_enabled](GuiBuilder&) {
                            auto& layer = g.engine.Layer(layer_index);
                            auto& params = g.engine.processor.main_params;

                            auto const root = DoBox(g.builder,
                                                    {
                                                        .padding = {.lr = 8, .tb = 6},
                                                        .gap = 6,
                                                        .direction = Direction::Column,
                                                    });

                            if (!mpe_enabled) {
                                auto const note = DoBox(
                                    g.builder,
                                    root,
                                    {
                                        .gap = 4,
                                        .direction = Direction::Row,
                                        .cross_align = CrossAlign::Middle,
                                        .button = true,
                                        .tooltip =
                                            "Press and slide only have an effect when MPE is enabled for this instance. Click to open the Performance Controls panel"_s,
                                    });

                                DoBox(g.builder,
                                      note,
                                      {
                                          .text = ICON_FA_TRIANGLE_EXCLAMATION,
                                          .font = FontType::Icons,
                                          .text_colour = {Col {.c = Col::Yellow}},
                                      });

                                DoBox(g.builder,
                                      note,
                                      {
                                          .text = "MPE is off — open Performance Controls"_s,
                                          .text_colour =
                                              ColSet {
                                                  .base = k_dark_text_dimmed_col,
                                                  .hot = k_dark_text_col,
                                              },
                                      });

                                if (note.button_fired) {
                                    g.imgui.CloseTopPopupOnly();
                                    g.imgui.OpenModalViewport(g.performance_controls_panel_state.k_panel_id);
                                }
                            }

                            auto const do_mpe_row = [&](LayerParamIndex dest_index,
                                                        LayerParamIndex amount_index,
                                                        u64 loc_hash = SourceLocationHash()) {
                                auto const dest_param = params.DescribedValue(layer_index, dest_index);
                                auto const amount_param = params.DescribedValue(layer_index, amount_index);

                                auto const mpe_row = DoBox(g.builder,
                                                           root,
                                                           {
                                                               .id_extra = loc_hash,
                                                               .gap = k_narrow_control_gap_x,
                                                               .direction = Direction::Row,
                                                               .cross_align = CrossAlign::Middle,
                                                           });

                                auto const mpe_label_cell =
                                    DoBox(g.builder,
                                          mpe_row,
                                          {
                                              .size = {55, k_font_body_size},
                                              .margins {.r = k_page_row_gap_x - k_narrow_control_gap_x},
                                              .gap = 3,
                                              .direction = Direction::Row,
                                              .align = Align::End,
                                              .cross_align = CrossAlign::Middle,
                                          });

                                auto const warning_tooltip = ({
                                    String s {};
                                    switch (dest_param.IntValue<param_values::MpeDestination>()) {
                                        case param_values::MpeDestination::Timbre:
                                            if (!layer.UsesTimbreLayering())
                                                s = "This instrument doesn't have timbre information — timbre changes will have no effect"_s;
                                            break;

                                        case param_values::MpeDestination::Filter:
                                            if (!params.BoolValue(layer_index, LayerParamIndex::FilterOn))
                                                s = "Filter is off — turn the filter on to hear MPE modulation"_s;
                                            break;

                                        case param_values::MpeDestination::LfoAmount:
                                            if (!params.BoolValue(layer_index, LayerParamIndex::LfoOn))
                                                s = "LFO is off — turn the LFO on to hear MPE modulation"_s;
                                            break;

                                        case param_values::MpeDestination::Off:
                                        case param_values::MpeDestination::Volume:
                                        case param_values::MpeDestination::Count: break;
                                    }
                                    s;
                                });

                                if (warning_tooltip.size) {
                                    DoBox(g.builder,
                                          mpe_label_cell,
                                          {
                                              .text = ICON_FA_TRIANGLE_EXCLAMATION,
                                              .font = FontType::Icons,
                                              .text_colour = {Col {.c = Col::Yellow}},
                                              .value_popup = warning_tooltip,
                                          });
                                }

                                DoBox(g.builder,
                                      mpe_label_cell,
                                      {
                                          .text = dest_param.info.gui_label,
                                          .text_colour = k_glass_text_col,
                                          .tooltip = FunctionRef<String()> {[&]() -> String {
                                              return dest_param.info.tooltip;
                                          }},
                                      });

                                DoMenuParameter(g,
                                                mpe_row,
                                                dest_param,
                                                {
                                                    .width = 110,
                                                    .greyed_out = !mpe_enabled,
                                                    .label = false,
                                                });

                                DoPercentDraggerParameter(
                                    g,
                                    mpe_row,
                                    amount_param,
                                    {
                                        .width = k_narrow_control_width,
                                        .greyed_out = !mpe_enabled ||
                                                      dest_param.IntValue<param_values::MpeDestination>() ==
                                                          param_values::MpeDestination::Off,
                                        .label = false,
                                    });
                            };

                            do_mpe_row(LayerParamIndex::MpePressDestination, LayerParamIndex::MpePressAmount);
                            do_mpe_row(LayerParamIndex::MpeSlideDestination, LayerParamIndex::MpeSlideAmount);
                        },
                    .bounds = menu_btn,
                    .imgui_id = popup_id,
                    .viewport_config = k_dark_popup_menu_viewport,
                });
        }

        RegisterLayerNamedRect(g, layer_index, "config.mpe"_s, row);
    }

    auto const key_range_rows = DoBox(g.builder,
                                      page,
                                      {
                                          .gap = k_page_row_gap_y,
                                          .direction = Direction::Column,
                                          .name = layer_index == 0 ? "key-range-rows"_s : String {},
                                      });

    // Key Range row
    {
        auto const row = DoBox(g.builder,
                               key_range_rows,
                               {
                                   .gap = k_narrow_control_gap_x,
                                   .direction = Direction::Row,
                                   .cross_align = CrossAlign::Middle,
                               });

        DoBox(g.builder,
              row,
              {
                  .text = "Key Range"_s,
                  .text_colour = k_glass_text_col,
                  .text_justify = TextJustification::CentredRight,
                  .size = {k_play_label_width, k_font_body_size},
                  .margins {.r = k_page_row_gap_x - k_narrow_control_gap_x},
                  .tooltip = params.DescribedValue(layer_index, LayerParamIndex::KeyRangeLow).info.tooltip,
              });

        DoIntParameter(g,
                       row,
                       params.DescribedValue(layer_index, LayerParamIndex::KeyRangeLow),
                       {
                           .width = k_narrow_control_width,
                           .midi_note_names = true,
                           .label = false,
                       });

        DoIntParameter(g,
                       row,
                       params.DescribedValue(layer_index, LayerParamIndex::KeyRangeHigh),
                       {
                           .width = k_narrow_control_width,
                           .midi_note_names = true,
                           .label = false,
                       });
    }

    // Key Fade row
    {
        auto const row = DoBox(g.builder,
                               key_range_rows,
                               {
                                   .gap = k_narrow_control_gap_x,
                                   .direction = Direction::Row,
                                   .cross_align = CrossAlign::Middle,
                               });

        DoBox(
            g.builder,
            row,
            {
                .text = "Key Fade"_s,
                .text_colour = k_glass_text_col,
                .text_justify = TextJustification::CentredRight,
                .size = {k_play_label_width, k_font_body_size},
                .margins {.r = k_page_row_gap_x - k_narrow_control_gap_x},
                .tooltip = params.DescribedValue(layer_index, LayerParamIndex::KeyRangeLowFade).info.tooltip,
            });

        DoIntParameter(g,
                       row,
                       params.DescribedValue(layer_index, LayerParamIndex::KeyRangeLowFade),
                       {
                           .width = k_narrow_control_width,
                           .label = false,
                       });

        DoIntParameter(g,
                       row,
                       params.DescribedValue(layer_index, LayerParamIndex::KeyRangeHighFade),
                       {
                           .width = k_narrow_control_width,
                           .label = false,
                       });
    }

    // Velocity curve
    {
        constexpr String k_base_velocity_curve_tooltip =
            "This curve turns how hard you play (typically MIDI velocity) into how loud each note sounds: velocity runs left to right, the volume it produces bottom to top. Steepen it for a wider dynamic range, or flatten it to even your playing out.\n\n"
            "Play a note and a red line appears on the curve: how far across it sits is the velocity you played, and how tall it stands is the volume you get.\n\n"
            "The curve doesn't affect which samples a multi-sampled Instrument plays.";

        auto const k_velocity_curve_tooltip = ({
            String t = k_base_velocity_curve_tooltip;
            if (layer.arp_state.on_for_gui.Load(LoadMemoryOrder::Relaxed)) {
                // Slices force Played mode regardless of the parameter.
                auto const mode =
                    layer.IsSliced()
                        ? param_values::ArpMode::Played
                        : params.IntValue<param_values::ArpMode>(layer_index, LayerParamIndex::ArpMode);
                t = Format(
                    g.builder.arena,
                    "{}\n\n{}",
                    k_base_velocity_curve_tooltip,
                    mode == param_values::ArpMode::Fixed
                        ? "The arpeggiator is running on this layer in Fixed Notes mode, so it's each step's own velocity that reaches this curve — how hard you play the notes that trigger the sequence doesn't come into it."_s
                        : "The arpeggiator is running on this layer, so what reaches this curve is each step's velocity scaled by how hard you play the note that triggers the sequence — at the softest playing (e.g. MIDI velocity 1) the step velocities are 50% as intense, while at the hardest (velocity 127) they reach their full intensity. The red line follows that combined value."_s);
            }
            t;
        });

        auto const col = DoBox(g.builder,
                               page,
                               {
                                   .size = {k_fill, k_hug},
                                   .margins = {.t = 4},
                                   .gap = 2,
                                   .direction = Direction::Column,
                                   .cross_align = CrossAlign::Middle,
                                   .name = layer_index == 0 ? "velocity-curve"_s : String {},
                               });
        // Label
        DoBox(g.builder,
              col,
              {
                  .text = "Velocity to volume curve"_s,
                  .text_colour = k_glass_text_col,
                  .text_justify = TextJustification::CentredLeft,
                  .size = {k_fill, k_font_body_size},
                  .tooltip = k_velocity_curve_tooltip,
              });

        // Element
        auto const velo_box = DoBox(g.builder,
                                    col,
                                    {
                                        .size = {k_fill, 80},
                                    });

        if (auto const r = BoxRect(g.builder, velo_box)) {
            auto const window_r = g.imgui.ViewportRectToWindowRect(*r);

            Optional<f32> velocity {};
            if (g.engine.processor.voice_pool.active_voices_per_layer_for_gui[layer_index].Load(
                    LoadMemoryOrder::Relaxed))
                velocity =
                    g.engine.processor.voice_pool.last_velocity[layer_index].Load(LoadMemoryOrder::Relaxed);

            DoCurveMap(g,
                       layer.velocity_curve_map,
                       layer_index,
                       window_r,
                       velocity,
                       k_velocity_curve_tooltip);
        }
    }
}

static void
HarmonySelectionMenu(GuiState& g, LayerProcessor& layer, Box parent, HarmonyIntervalsBitset intervals) {
    auto const label = HarmonyIntervalsLabel(intervals, g.scratch_arena);
    auto const intervals_btn = MenuOpenButton(
        g.builder,
        parent,
        {
            .text = label,
            .tooltip =
                "Choose which intervals the Harmony knob can shift grains to. Pick a preset such as Octaves, Fifths or Major Triad, or toggle individual semitones in the grid, up to four octaves above and below the root.\n\n"
                "The root is always included, so grains that aren't shifted still play the note you pressed. Harmony is inactive until at least one interval is selected."_s,
            .width = 70,
            .surface = GuiSurface::Glass,
        });

    auto const popup_id = (imgui::Id)(SourceLocationHash() ^ (u64)layer.index);
    if (intervals_btn.button_fired) g.imgui.OpenPopupMenu(popup_id, intervals_btn.imgui_id);
    if (layer.index == 0 && IsScreenshotRequest("granular-harmony"_s) && !g.imgui.IsPopupMenuOpen(popup_id))
        g.imgui.OpenPopupMenu(popup_id, intervals_btn.imgui_id);
    RegisterLayerNamedRect(g, layer.index, "granular.intervals-button"_s, intervals_btn);

    DoRightClickMenu(g, intervals_btn, (imgui::Id)(SourceLocationHash() ^ (u64)layer.index), [&](Box root) {
        if (MenuItem(g.builder,
                     root,
                     {
                         .text = "Reset Value"_s,
                         .no_icon_gap = true,
                     })
                .button_fired) {
            layer.harmony_intervals.AssignBlockwise(MakeHarmonyPreset());
            RecordUndoableStep(g.engine, "Harmony intervals"_s);
        }
    });

    if (g.imgui.IsPopupMenuOpen(popup_id) && g.builder.IsInputAndRenderPass()) {
        auto const popup_r = ({
            auto const popup_size = WwToPixels(f32x2 {460, 450});
            Rect r {.size = popup_size};
            if (auto const btn_r = BoxRect(g.builder, intervals_btn)) {
                auto const avoid_r = g.imgui.ViewportRectToWindowRect(*btn_r);
                r.pos = imgui::BestPopupPos(Rect {.pos = avoid_r.pos, .size = popup_size},
                                            avoid_r,
                                            GuiIo().in.window_size.ToFloat2(),
                                            imgui::PopupJustification::LeftOrRight);
            }
            r;
        });
        if (layer.index == 0) g.imgui.RegisterNamedRect("granular.harmony-menu"_s, popup_r);

        DoBoxViewport(
            g.builder,
            {
                .run =
                    [&g, &layer](GuiBuilder&) {
                        auto const popup_root = DoBox(g.builder,
                                                      {
                                                          .size = k_fill,
                                                          .direction = Direction::Row,
                                                      });

                        // Left column: presets
                        {
                            auto const presets_col = DoBox(g.builder,
                                                           popup_root,
                                                           {
                                                               .size = {k_hug, k_fill},
                                                               .direction = Direction::Column,
                                                           });

                            DoBox(g.builder,
                                  presets_col,
                                  {
                                      .text = "PRESETS"_s,
                                      .font = FontType::Heading3,
                                      .text_colour = Col {.c = Col::Subtext0},
                                      .text_justify = TextJustification::CentredLeft,
                                      .size = {k_fill, 20},
                                      .margins = {.l = 8, .t = 2, .b = 2},
                                  });

                            auto const current_intervals = layer.harmony_intervals.GetBlockwise();
                            for (auto const i : Range(k_harmony_presets.size)) {
                                auto const& preset = k_harmony_presets[i];
                                if (preset.divider_before)
                                    DoBox(g.builder,
                                          presets_col,
                                          {
                                              .id_extra = SourceLocationHash() + i,
                                              .size = {k_fill, 1},
                                              .margins = {.tb = 2},
                                              .fill = Col {.c = Col::Surface2},
                                          });
                                bool const is_selected = current_intervals == preset.intervals;
                                auto const item = MenuItem(g.builder,
                                                           presets_col,
                                                           {
                                                               .text = preset.name,
                                                               .tooltip = preset.tooltip,
                                                               .is_selected = is_selected,
                                                               .close_on_click = false,
                                                           },
                                                           SourceLocationHash() + i);
                                if (item.button_fired) {
                                    layer.harmony_intervals.AssignBlockwise(preset.intervals);
                                    RecordUndoableStep(g.engine, "Harmony preset"_s);
                                }
                            }
                        }

                        // Divider
                        DoBox(g.builder,
                              popup_root,
                              {
                                  .size = {1, k_fill},
                                  .fill = Col {.c = Col::Surface2},
                              });

                        // Right column: interval grid (manually laid out)
                        {
                            constexpr int k_grid_cols = 12;
                            constexpr int k_num_rows = 9; // 4 neg + root + 4 pos
                            constexpr f32 k_heading_h = 18;
                            constexpr f32 k_cell_gap = 1;
                            constexpr f32 k_pad = 4;

                            auto const grid_box = DoBox(g.builder,
                                                        popup_root,
                                                        {
                                                            .size = k_fill,
                                                        });

                            if (auto const vp_r = BoxRect(g.builder, grid_box)) {
                                auto const r = g.imgui.ViewportRectToWindowRect(*vp_r);
                                auto const cell_w =
                                    (r.w - (k_pad * 2) - (k_cell_gap * (k_grid_cols - 1))) / (f32)k_grid_cols;
                                auto const cell_h =
                                    (r.h - (k_pad * 2) - k_heading_h - (k_cell_gap * (k_num_rows - 1))) /
                                    (f32)k_num_rows;
                                auto const grid_top = r.y + k_pad + k_heading_h;

                                // Heading
                                {
                                    Rect heading_r {
                                        .pos = {r.x + k_pad + 4, r.y + k_pad},
                                        .size = {r.w - (k_pad * 2), k_heading_h},
                                    };
                                    g.fonts.Push(g.fonts.atlas[ToInt(FontType::Heading3)]);
                                    g.imgui.draw_list->AddTextInRect(
                                        heading_r,
                                        ToU32(Col {.c = Col::Subtext0}),
                                        "INTERVALS",
                                        {.justification = TextJustification::CentredLeft});
                                    g.fonts.Pop();
                                }

                                g.imgui.PushId("interval_grid"_s);
                                DEFER { g.imgui.PopId(); };

                                auto const draw_cell = [&](int grid_row, int grid_col, int semitones) {
                                    auto const cx = r.x + k_pad + ((f32)grid_col * (cell_w + k_cell_gap));
                                    auto const cy = grid_top + ((f32)grid_row * (cell_h + k_cell_gap));
                                    Rect cell_r {.pos = {cx, cy}, .size = {cell_w, cell_h}};

                                    auto const bit = HarmonyIntervalBitIndex(semitones);
                                    bool const is_selected = layer.harmony_intervals.Get(bit);
                                    auto const id = g.imgui.MakeId((uintptr)bit);

                                    if (g.imgui.ButtonBehaviour(cell_r, id, imgui::ButtonConfig {})) {
                                        layer.harmony_intervals.Flip(bit);
                                        RecordUndoableStep(g.engine, "Harmony interval"_s);
                                    }

                                    bool const hot_or_active = g.imgui.IsHotOrActive(id);
                                    auto const rounding = WwToPixels(2.0f);

                                    // Hovering must not blur on and off: right after a click the cell is
                                    // still hovered, so a hovered off cell stays lighter than any on cell.
                                    u32 bg_col;
                                    if (is_selected && hot_or_active)
                                        bg_col = ToU32(Col {.c = Col::Surface2});
                                    else if (is_selected)
                                        bg_col = ToU32(Col {.c = Col::Surface1});
                                    else if (hot_or_active)
                                        bg_col = ToU32(Col {.c = Col::Background2});
                                    else
                                        bg_col = 0;

                                    if (bg_col) g.imgui.draw_list->AddRectFilled(cell_r, bg_col, rounding);

                                    auto const text_col = ToU32(Col {.c = Col::Text});
                                    auto const label = Format(g.scratch_arena, "{}", semitones);
                                    g.fonts.Push(g.fonts.atlas[ToInt(FontType::Heading3)]);
                                    g.imgui.draw_list->AddTextInRect(
                                        cell_r,
                                        text_col,
                                        label,
                                        {.justification = TextJustification::Centred});
                                    g.fonts.Pop();

                                    auto const tooltip_name = HarmonyIntervalName(semitones, g.scratch_arena);
                                    Tooltip(g, id, cell_r, {.value_popup = tooltip_name});
                                };

                                // Positive rows: +48 to +1 (top-left = 48, descending)
                                for (int row_idx = 0; row_idx < 4; ++row_idx) {
                                    for (int col = 0; col < k_grid_cols; ++col) {
                                        int semitones = ((4 - row_idx) * k_grid_cols) - col;
                                        draw_cell(row_idx, col, semitones);
                                    }
                                }

                                // Root row (row index 4)
                                {
                                    auto const root_y = grid_top + (4.0f * (cell_h + k_cell_gap));
                                    Rect root_r {
                                        .pos = {r.x + k_pad, root_y},
                                        .size = {r.w - (k_pad * 2), cell_h},
                                    };
                                    g.fonts.Push(g.fonts.atlas[ToInt(FontType::Heading3)]);
                                    g.imgui.draw_list->AddTextInRect(
                                        root_r,
                                        ToU32(Col {.c = Col::Subtext0}),
                                        "0",
                                        {.justification = TextJustification::Centred});
                                    g.fonts.Pop();
                                }

                                // Negative rows: -1 to -48 (below root, closest first)
                                for (int row_idx = 0; row_idx < 4; ++row_idx) {
                                    int grid_row = 5 + row_idx;
                                    for (int col = 0; col < k_grid_cols; ++col) {
                                        int semitones = -((row_idx * k_grid_cols) + col + 1);
                                        draw_cell(grid_row, col, semitones);
                                    }
                                }
                            }
                        }
                    },
                .bounds = popup_r,
                .imgui_id = popup_id,
                .viewport_config = ({
                    auto cfg = k_default_popup_menu_viewport;
                    cfg.positioning = imgui::ViewportPositioning::WindowAbsolute;
                    cfg.auto_size = false;
                    cfg.padding.lr = 1;
                    cfg.scrollbar_visibility = imgui::ViewportScrollbarVisibility::Never;
                    cfg;
                }),
            });
    }
}

static void DoPlaybackPage(GuiState& g, u8 layer_index, Box parent) {
    auto& layer = g.engine.Layer(layer_index);
    auto& params = g.engine.processor.main_params;

    if (layer_index == 0 && IsGranularScreenshotRequest()) {
        SetParameterValue(g.engine.processor,
                          ParamIndexFromLayerParamIndex(layer_index, LayerParamIndex::PlayMode),
                          (f32)param_values::PlayMode::GranularFixed,
                          {});
    }

    auto const page = DoBox(g.builder,
                            parent,
                            {
                                .size = k_fill,
                                .gap = k_page_row_gap_y,
                                .direction = Direction::Column,
                            });

    // Waveform Instruments ignore play mode, reverse and loop mode, so those controls are hidden.
    bool const is_waveform_synth = layer.instrument_id.tag == InstrumentType::WaveformSynth;

    auto const play_mode = params.IntValue<param_values::PlayMode>(layer_index, LayerParamIndex::PlayMode);

    // Engine type menu
    if (!is_waveform_synth) {
        auto const param = params.DescribedValue(layer_index, LayerParamIndex::PlayMode);

        auto const play_mode_menu = DoMenuParameter(
            g,
            page,
            param,
            {
                .width = k_fill,
                .label = false,
                .do_extra_row_buttons = IsGranular(play_mode) ? FunctionRef<void(Box)> {[&](Box row) {
                    {
                        auto const share_param =
                            params.DescribedValue(layer_index, LayerParamIndex::GranularShareGrains);
                        auto const btn = DoMidPanelIconButton(
                            g.builder,
                            row,
                            {
                                .icon = MidPanelIcon::ShareGrains,
                                .tooltip = ParamTooltipText(share_param, g.builder.arena),
                                .value_popup =
                                    share_param.BoolValue()
                                        ? "Shared grains: same density however many notes you hold"_s
                                        : "Per-voice grains: each held note adds its own grains"_s,
                                .is_on = share_param.BoolValue(),
                            });
                        if (btn.button_fired)
                            SetParameterValue(g.engine.processor,
                                              share_param.info.index,
                                              share_param.BoolValue() ? 0.0f : 1.0f,
                                              {});
                        AddParamContextMenuBehaviour(g, btn, share_param);
                        RegisterLayerNamedRect(g, layer_index, "playback.share-grains"_s, btn);
                    }
                    auto const variation_button = DoVariationButton(
                        g,
                        layer_index,
                        row,
                        {
                            .variation_mode_param = LayerParamIndex::GranularVariationMode,
                            .seed_param = LayerParamIndex::GranularSeed,
                            .description =
                                "Choose whether each note scatters its grains differently or plays back the exact same grains every time."_s,
                            .greyed_out = false,
                        });
                    RegisterLayerNamedRect(g, layer_index, "playback.variation"_s, variation_button);
                }}
                                                              : FunctionRef<void(Box)> {},
            });
        RegisterLayerNamedRect(g, layer_index, "playback.play-mode"_s, play_mode_menu);
    }

    // Waveform display + info strip
    {
        auto const waveform_group = DoBox(g.builder,
                                          page,
                                          {
                                              .size = {k_fill, k_hug},
                                              .direction = Direction::Column,
                                          });

        if (auto const r = BoxRect(g.builder,
                                   DoBox(g.builder,
                                         waveform_group,
                                         {
                                             .size = {k_fill, 78},
                                             .name = layer_index == 0 ? "playback.waveform"_s : String {},
                                         })))
            DoWaveformElement(
                g,
                layer,
                *r,
                {.play_mode = is_waveform_synth ? k_nullopt : Optional<param_values::PlayMode> {play_mode}});

        DoInstrumentInfoStrip(g, layer_index, waveform_group);
    }

    // Reverse toggle
    if (!is_waveform_synth) {
        auto const param = params.DescribedValue(layer_index, LayerParamIndex::Reverse);

        auto const button =
            DoButtonParameter(g,
                              DoBox(g.builder,
                                    page,
                                    {
                                        .size = {k_fill, k_hug},
                                        .direction = Direction::Row,
                                    }),
                              param,
                              {.extra_clickable_width = k_section_toggle_extra_clickable_width});
        RegisterLayerNamedRect(g, layer_index, "playback.reverse"_s, button);
    }

    if (!is_waveform_synth && play_mode != param_values::PlayMode::GranularFixed)
        DoLoopModeSelector(g, page, layer);

    if (!is_waveform_synth && IsGranular(play_mode)) {
        auto const granular_container = DoBox(g.builder,
                                              page,
                                              {
                                                  .size = {k_fill, k_hug},
                                                  .margins = {.t = 2},
                                                  .gap = 12,
                                                  .direction = Direction::Column,
                                              });

        auto const do_heading = [&g](Box parent, String text, u64 loc_hash = SourceLocationHash()) {
            DoBox(g.builder,
                  parent,
                  {
                      .id_extra = loc_hash,
                      .text = text,
                      .font = FontType::Heading3,
                      .text_colour = k_glass_text_dimmed_col,
                      .text_justify = TextJustification::CentredLeft,
                  });
        };

        auto const do_knob = [&](Box parent, LayerParamIndex param) {
            DoKnobParameter(g,
                            parent,
                            params.DescribedValue(layer_index, param),
                            {
                                .width = 28,
                                .bidirectional = param == LayerParamIndex::GranularSpeed,
                            });
        };

        auto const do_row = [&g](Box parent, u64 loc_hash = SourceLocationHash()) {
            return DoBox(g.builder,
                         parent,
                         {
                             .id_extra = loc_hash,
                             .size = {k_fill, k_hug},
                             .gap = 42,
                             .direction = Direction::Row,
                             .cross_align = CrossAlign::Start,
                         });
        };

        auto const do_section = [&g,
                                 layer_index](Box parent, String name, u64 loc_hash = SourceLocationHash()) {
            return DoBox(g.builder,
                         parent,
                         {
                             .id_extra = loc_hash,
                             .gap = 4,
                             .direction = Direction::Column,
                             .cross_align = CrossAlign::Start,
                             .name = layer_index == 0 ? name : String {},
                         });
        };

        auto const do_knob_container = [&g](Box parent, u64 loc_hash = SourceLocationHash()) {
            return DoBox(g.builder,
                         parent,
                         {
                             .id_extra = loc_hash,
                             .margins = {.l = 2},
                             .gap = 30,
                             .direction = Direction::Row,
                             .cross_align = CrossAlign::Start,
                         });
        };

        // Row 1: PLAYHEAD + GRAINS
        {
            auto const row = do_row(granular_container);

            {
                auto const section = do_section(row, "granular.playhead"_s);
                do_heading(section, "PLAYHEAD"_s);
                auto const knob_box = do_knob_container(section);
                do_knob(knob_box,
                        (play_mode == param_values::PlayMode::GranularPlayback)
                            ? LayerParamIndex::GranularSpeed
                            : LayerParamIndex::GranularPosition);
                do_knob(knob_box, LayerParamIndex::GranularSpread);
            }

            {
                auto const section = do_section(row, "granular.grains"_s);
                do_heading(section, "GRAINS"_s);
                auto const knob_box = do_knob_container(section);
                do_knob(knob_box, LayerParamIndex::GranularDensity);
                do_knob(knob_box, LayerParamIndex::GranularLength);
                do_knob(knob_box, LayerParamIndex::GranularSmoothing);
            }
        }

        // Row 2: RANDOM
        {
            auto const row = do_row(granular_container);

            {
                auto const section = do_section(row, "granular.random"_s);

                do_heading(section, "RANDOM"_s);

                // Inner box to allow the harmony menu to sit closer to the knob box.
                auto const row_inner = DoBox(g.builder,
                                             section,
                                             {
                                                 .size = {k_fill, k_hug},
                                                 .gap = 20, // Gap before harmony menu.
                                                 .direction = Direction::Row,
                                                 .align = Align::Middle,
                                             });

                auto const knob_box = do_knob_container(row_inner);
                do_knob(knob_box, LayerParamIndex::GranularRandomPan);
                do_knob(knob_box, LayerParamIndex::GranularRandomDetune);
                do_knob(knob_box, LayerParamIndex::GranularRandomDirection);

                // Harmony: knob + intervals button
                {
                    auto const intervals = layer.harmony_intervals.GetBlockwise();
                    auto non_unison = intervals;
                    non_unison.Clear(k_harmony_interval_centre_bit);
                    bool const has_intervals = non_unison.AnyValuesSet();

                    DoKnobParameter(g,
                                    knob_box,
                                    params.DescribedValue(layer_index, LayerParamIndex::GranularHarmony),
                                    {
                                        .width = 28,
                                        .greyed_out = !has_intervals,
                                        .inactive_reason = "no intervals selected"_s,
                                    });

                    HarmonySelectionMenu(g, layer, row_inner, intervals);
                }
            }
        }
    }
}

static void DoEnvelopeSection(GuiState& g, u8 layer_index, Box parent) {
    auto& layer = g.engine.Layer(layer_index);
    auto& params = g.engine.processor.main_params;

    auto const section = DoBox(g.builder,
                               parent,
                               {
                                   .size = {k_fill, k_hug},
                                   .direction = Direction::Column,
                                   .cross_align = CrossAlign::Start,
                                   .name = layer_index == 0 ? "main.volume-envelope"_s : String {},
                               });

    {
        auto const vol_env_on_param = params.DescribedValue(layer_index, LayerParamIndex::VolEnvOn);
        DoButtonParameter(
            g,
            section,
            vol_env_on_param,
            {
                .extra_clickable_width = k_section_toggle_extra_clickable_width,
                .override_tooltip =
                    layer.instrument.tag == InstrumentType::WaveformSynth
                        ? (String)Format(
                              g.builder.arena,
                              "{}\n\nThis layer has a waveform Instrument, which always uses the volume envelope, so this switch has no effect right now.",
                              vol_env_on_param.info.tooltip)
                        : String {},
            });
    }

    {
        auto const envelope_box = DoBox(g.builder,
                                        section,
                                        {
                                            .size = {k_fill, 80},
                                            .margins {
                                                .tb = 10,
                                            },
                                        });

        bool const env_on = params.BoolValue(layer_index, LayerParamIndex::VolEnvOn) ||
                            layer.instrument.tag == InstrumentType::WaveformSynth;
        if (auto const r = BoxRect(g.builder, envelope_box))
            DoEnvelopeGui(g,
                          layer,
                          *r,
                          !env_on,
                          {LayerParamIndex::VolumeAttack,
                           LayerParamIndex::VolumeDecay,
                           LayerParamIndex::VolumeSustain,
                           LayerParamIndex::VolumeRelease},
                          GuiEnvelopeType::Volume,
                          layer.instrument.tag == InstrumentType::WaveformSynth
                              ? Optional<ParamIndex> {}
                              : ParamIndexFromLayerParamIndex(layer_index, LayerParamIndex::VolEnvOn));
    }
}

static void DoMainPage(GuiState& g, u8 layer_index, Box parent) {
    auto const page = DoBox(g.builder,
                            parent,
                            {
                                .size = k_fill,
                                .direction = Direction::Column,
                            });

    DoEnvelopeSection(g, layer_index, page);
    DoFilterPage(g, layer_index, page);
}

static void DoArpPage(GuiState& g, u8 layer_index, Box parent) {
    auto& params = g.engine.processor.main_params;
    auto& layer_proc = g.engine.processor.layer_processors[layer_index];
    auto& arp_state = layer_proc.arp_state;

    auto const slices = ({
        Span<sample_lib::Region::Slice const> s {};
        if (auto sm = layer_proc.instrument.TryGetFromTag<InstrumentType::Sampler>()) {
            if (*sm) {
                if ((*sm)->instrument.category == sample_lib::SamplerCategory::Sliced)
                    s = (*sm)->instrument.regions[0].slices;
            }
        }
        s;
    });
    auto const snapshot = CreateArpGuiSnapshot(params, layer_index, arp_state, slices);
    auto const& edit = snapshot.edit;
    bool const is_fixed = snapshot.type == param_values::ArpMode::Fixed;
    bool const is_sliced = snapshot.activation == ArpGuiSnapshot::Activation::ForcedBySlicing;

    // Humanise/Rate/TriggerMode stay editable when arp is effectively on (including slice mode).
    bool const secondary_greyed = !snapshot.on;

    // Whether a control that's non-editable should be shown anyway. In slice mode we hide irrelevant
    // controls; in user-off mode we show everything greyed.
    auto const show_if_non_editable = [&](bool editable) { return editable || !is_sliced; };

    auto const page = DoBox(g.builder,
                            parent,
                            {
                                .size = k_fill,
                                .gap = k_page_row_gap_y,
                                .direction = Direction::Column,
                                .cross_align = CrossAlign::Middle,
                            });

    // Heading row: ArpOn toggle + ArpMode menu. Hidden for sliced instruments.
    if (snapshot.activation == ArpGuiSnapshot::Activation::UserDefined) {
        auto const heading_row = DoBox(g.builder,
                                       page,
                                       {
                                           .size = {k_fill, k_hug},
                                           .direction = Direction::Row,
                                           .align = Align::Justify,
                                           .name = layer_index == 0 ? "arp.heading-row"_s : String {},
                                       });
        DoButtonParameter(g,
                          heading_row,
                          params.DescribedValue(layer_index, LayerParamIndex::ArpOn),
                          {.extra_clickable_width = k_section_toggle_extra_clickable_width});
        DoMenuParameter(g,
                        heading_row,
                        params.DescribedValue(layer_index, LayerParamIndex::ArpMode),
                        {.width = 140, .greyed_out = !snapshot.on, .label = false});
    }

    // Step sequencer
    {
        auto const seq_box = DoBox(g.builder,
                                   page,
                                   {
                                       .size = {k_fill, is_sliced ? 120.0f : 165.0f},
                                   });

        if (auto const r = BoxRect(g.builder, seq_box)) {
            auto const window_r = g.imgui.ViewportRectToWindowRect(*r);
            auto const playing = arp_state.current_step_for_gui.Load(LoadMemoryOrder::Relaxed);
            auto const areas =
                DoArpStepSequencer(g,
                                   arp_state,
                                   window_r,
                                   snapshot,
                                   playing,
                                   g.layer_panel_states[layer_index].arp_step_sequencer_show_all);
            if (layer_index == 0) {
                g.imgui.RegisterNamedRect("arp.velocity-bars"_s, areas.velocity_bars);
                g.imgui.RegisterNamedRect("arp.step-rows"_s, areas.step_rows);
                if (areas.step_number_row)
                    g.imgui.RegisterNamedRect("arp.step-number-row"_s, *areas.step_number_row);
                if (areas.pitch_row) g.imgui.RegisterNamedRect("arp.pitch-row"_s, *areas.pitch_row);
                if (areas.tie_row) g.imgui.RegisterNamedRect("arp.tie-row"_s, *areas.tie_row);
                if (areas.gate_row) g.imgui.RegisterNamedRect("arp.gate-row"_s, *areas.gate_row);
            }
        }
    }

    if (!is_fixed) arp_state.recording.Store(false, StoreMemoryOrder::Relaxed);

    // Controls below the step sequencer, laid out in granular-tab style:
    // sections with headings, controls in horizontal rows with labels below.

    constexpr f32 k_control_width = 68;

    auto const controls = DoBox(g.builder,
                                page,
                                {
                                    .size = {k_fill, k_hug},
                                    .gap = 12,
                                    .direction = Direction::Column,
                                    .cross_align = CrossAlign::Start,
                                });

    auto const do_heading = [&](Box parent, String text, u64 loc_hash = SourceLocationHash()) {
        DoBox(g.builder,
              parent,
              {
                  .id_extra = loc_hash,
                  .text = text,
                  .font = FontType::Heading3,
                  .text_colour = k_glass_text_dimmed_col,
                  .text_justify = TextJustification::CentredLeft,
              });
    };

    auto const do_section = [&](Box parent, String name, u64 loc_hash = SourceLocationHash()) {
        return DoBox(g.builder,
                     parent,
                     {
                         .id_extra = loc_hash,
                         .gap = 4,
                         .direction = Direction::Column,
                         .cross_align = CrossAlign::Start,
                         .name = layer_index == 0 ? name : String {},
                     });
    };

    auto const do_control_row = [&](Box parent, u64 loc_hash = SourceLocationHash()) {
        return DoBox(g.builder,
                     parent,
                     {
                         .id_extra = loc_hash,
                         .margins = {.l = 2},
                         .gap = 6,
                         .direction = Direction::Row,
                         .cross_align = CrossAlign::Start,
                     });
    };

    auto const do_label = [&](Box parent, String text, bool grey, u64 loc_hash = SourceLocationHash()) {
        DoBox(g.builder,
              parent,
              {
                  .id_extra = loc_hash,
                  .text = text,
                  .text_colour = grey ? k_glass_text_dimmed_col : k_glass_text_col,
                  .text_justify = TextJustification::Centred,
                  .size = {k_control_width, k_font_body_size},
              });
    };

    auto const do_cell = [&](Box parent, u64 loc_hash = SourceLocationHash()) {
        return DoBox(g.builder,
                     parent,
                     {
                         .id_extra = loc_hash,
                         .gap = 2,
                         .direction = Direction::Column,
                         .align = Align::Middle,
                         .cross_align = CrossAlign::Middle,
                     });
    };

    auto const do_toggle_cell =
        [&](Box control_row, LayerParamIndex param_index, bool grey, u64 loc_hash = SourceLocationHash()) {
            auto const cell = do_cell(control_row, loc_hash);
            auto const param = params.DescribedValue(layer_index, param_index);
            bool const state = param.BoolValue();

            auto const btn = DoBox(g.builder,
                                   cell,
                                   {
                                       .size = {k_control_width, k_mid_button_height},
                                       .align = Align::Middle,
                                       .cross_align = CrossAlign::Middle,
                                       .button = true,
                                       .tooltip = FunctionRef<String()> {[&]() -> String {
                                           return ParamTooltipText(param, g.builder.arena);
                                       }},
                                       .tooltip_footer = ParamClickableTooltipFooter(param),
                                       .tooltip_placement = {.avoid_box = &cell},
                                   });

            DoToggleIcon(g.builder, btn, {.state = state, .greyed_out = grey});

            if (btn.button_fired)
                SetParameterValue(g.engine.processor, param.info.index, state ? 0.0f : 1.0f, {});

            AddParamContextMenuBehaviour(g, btn, param);
            do_label(cell, param.info.gui_label, grey, loc_hash + 1);
        };

    auto const do_menu_cell = [&](Box control_row,
                                  LayerParamIndex param_index,
                                  bool grey,
                                  bool allow_text_overflow = false,
                                  u64 loc_hash = SourceLocationHash()) {
        auto const cell = do_cell(control_row, loc_hash);
        auto const param = params.DescribedValue(layer_index, param_index);
        DoMenuParameter(g,
                        cell,
                        param,
                        {
                            .width = k_control_width,
                            .greyed_out = grey,
                            .label = false,
                            .allow_text_overflow = allow_text_overflow,
                            .tooltip_avoid_box = &cell,
                        });
        do_label(cell, param.info.gui_label, grey, loc_hash);
    };

    auto const do_int_dragger_cell = [&](Box control_row,
                                         String label,
                                         String tooltip,
                                         int current,
                                         int min_val,
                                         int max_val,
                                         String display_string,
                                         bool grey,
                                         u64 loc_hash = SourceLocationHash()) -> Optional<int> {
        auto const cell = do_cell(control_row, loc_hash);

        auto const prev_next_row = DoMidPanelPrevNextRow(g.builder, cell, k_control_width);

        auto const dragger_box = DoBox(g.builder,
                                       prev_next_row,
                                       {
                                           .text = display_string,
                                           .text_colour = grey ? k_glass_text_dimmed_col : k_glass_text_col,
                                           .text_justify = TextJustification::CentredLeft,
                                           .size = {k_fill, k_mid_button_height},
                                           .tooltip = tooltip,
                                           .tooltip_footer = "Shift-drag for fine control. " MODIFIER_KEY_NAME
                                                             "-click to reset. Double-click to type."_s,
                                           .tooltip_placement = {.avoid_box = &cell},
                                       });

        Optional<int> new_val {};
        Optional<imgui::TextInputResult> text_input_result {};

        if (auto const viewport_r = BoxRect(g.builder, dragger_box)) {
            auto const window_r = g.builder.imgui.RegisterAndConvertRect(*viewport_r);
            auto val = (f32)current;
            auto const dragger_result = g.builder.imgui.DraggerBehaviour({
                .rect_in_window_coords = window_r,
                .id = dragger_box.imgui_id,
                .text = display_string,
                .min = (f32)min_val,
                .max = (f32)max_val,
                .value = val,
                .default_value = (f32)min_val,
                .text_input_button_cfg {
                    .mouse_button = MouseButton::Left,
                    .event = MouseButtonEvent::DoubleClick,
                },
                .text_input_cfg {
                    .chars_decimal = true,
                    .escape_unfocuses = true,
                    .select_all_when_opening = true,
                },
                .slider_cfg {
                    .sensitivity = 15,
                    .slower_with_shift = true,
                    .default_on_modifer = true,
                },
            });
            if (dragger_result.new_string_value) {
                if (auto const o = ParseInt(*dragger_result.new_string_value, ParseIntBase::Decimal))
                    new_val = Clamp((int)o.Value(), min_val, max_val);
            }
            if (dragger_result.value_changed) new_val = (int)val;
            text_input_result = dragger_result.text_input_result;
        }

        auto const arrows =
            DoMidPanelPrevNextButtons(g.builder,
                                      prev_next_row,
                                      {
                                          .greyed_out = grey,
                                          .prev_tooltip = Format(g.scratch_arena, "Decrease {}", label),
                                          .next_tooltip = Format(g.scratch_arena, "Increase {}", label),
                                      });
        if (arrows.prev_fired || arrows.next_fired) {
            auto val = current + (arrows.prev_fired ? -1 : 1);
            new_val = Clamp(val, min_val, max_val);
        }

        if (text_input_result) {
            if (auto const rel_r = BoxRect(g.builder, dragger_box)) {
                auto const r = g.builder.imgui.ViewportRectToWindowRect(*rel_r);
                DrawParameterTextInput(g.builder.imgui, r, *text_input_result);
            }
        }

        do_label(cell, label, grey, loc_hash + 1);
        return new_val;
    };

    bool const auto_rate_on =
        edit.auto_rate_visible &&
        params.IntValue<param_values::ArpAutoRate>(layer_index, LayerParamIndex::ArpAutoRate) !=
            param_values::ArpAutoRate::Off;

    // SEQUENCE section
    {
        auto const section = do_section(controls, "arp.sequence-section"_s);
        do_heading(section, "SEQUENCE"_s);
        auto const row = do_control_row(section);

        if (edit.auto_rate_visible) do_menu_cell(row, LayerParamIndex::ArpAutoRate, secondary_greyed);

        if (auto_rate_on) {
            auto const cell = do_cell(row);
            auto const synced = arp_state.resolved_rate_for_gui.Load(LoadMemoryOrder::Relaxed);
            auto const rate_text = param_values::k_arp_synced_rate_strings[ToInt(synced)];
            DoBox(
                g.builder,
                cell,
                {
                    .text = rate_text,
                    .text_colour = secondary_greyed ? k_glass_text_dimmed_col : k_glass_text_col,
                    .text_justify = TextJustification::Centred,
                    .size = {k_control_width, k_mid_button_height},
                    .fill = k_glass_control_back_col,
                    .radius = k_corner_rounding,
                    .control_surface = ControlSurface::Normal,
                    .tooltip =
                        "The step rate Floe has chosen for this sliced Instrument, based on the loop's own recorded speed and your host tempo. Set Auto Rate to Off if you'd rather pick the rate yourself."_s,
                    .tooltip_placement = {.avoid_box = &cell},
                });
            do_label(cell, "Rate"_s, secondary_greyed);
        } else {
            do_menu_cell(row, LayerParamIndex::ArpRate, secondary_greyed, true);
        }

        if (!is_sliced && show_if_non_editable(edit.length)) {
            auto const cell = do_cell(row);
            DoIntParameter(g,
                           cell,
                           params.DescribedValue(layer_index, LayerParamIndex::ArpLength),
                           {
                               .width = k_control_width,
                               .greyed_out = !edit.length,
                               .label = false,
                               .tooltip_avoid_box = &cell,
                           });
            do_label(cell, "Length"_s, !edit.length);
        }

        if (!is_fixed && show_if_non_editable(edit.note_order))
            do_menu_cell(row, LayerParamIndex::ArpNoteOrder, !edit.note_order);

        {
            auto const cell = do_cell(row);
            DoPercentDraggerParameter(g,
                                      cell,
                                      params.DescribedValue(layer_index, LayerParamIndex::ArpHumanise),
                                      {
                                          .width = k_control_width,
                                          .greyed_out = secondary_greyed,
                                          .label = false,
                                          .tooltip_avoid_box = &cell,
                                      });
            do_label(cell, "Humanise"_s, secondary_greyed);
        }
    }

    // CONFIG section
    {
        auto const section = do_section(controls, "arp.config-section"_s);
        do_heading(section, "CONFIG"_s);
        auto const row = do_control_row(section);

        do_menu_cell(row, LayerParamIndex::ArpTriggerMode, secondary_greyed);
        do_menu_cell(row, LayerParamIndex::ArpOctavePolyrate, secondary_greyed);
        do_toggle_cell(row, LayerParamIndex::ArpOneShot, secondary_greyed);

        if (is_fixed) {
            auto const is_recording = !secondary_greyed && arp_state.recording.Load(LoadMemoryOrder::Relaxed);

            auto const cell = do_cell(row);
            auto const rec_btn = DoBox(
                g.builder,
                cell,
                {
                    .size = {k_control_width, k_mid_button_height},
                    .align = Align::Middle,
                    .cross_align = CrossAlign::Middle,
                    .button = true,
                    .tooltip =
                        "Fill the Fixed Notes sequence by playing it in. Click to start recording, then play on your keyboard: each note you press lands on the next step, and recording stops by itself once the last step is filled. Click again to stop early.\n\n"
                        "Only the notes are recorded — each step keeps the velocity, gate and tie you've already set."_s,
                    .tooltip_placement = {.avoid_box = &cell},
                    .name = layer_index == 0 ? "arp.record-button"_s : String {},
                });

            if (auto const r = BoxRect(g.builder, rec_btn)) {
                auto const window_r = g.imgui.ViewportRectToWindowRect(*r);
                auto const col = is_recording ? ToU32(Col {.c = Col::Coral, .alpha = 255})
                                              : ToU32(Col {.c = Col::White, .alpha = 60});
                g.imgui.draw_list->AddCircleFilled(window_r.Centre(), WwToPixels(5.5f), col);
            }

            do_label(cell, is_recording ? "Recording..."_s : "Record"_s, secondary_greyed && !is_recording);

            if (!secondary_greyed && rec_btn.button_fired) {
                if (is_recording) {
                    arp_state.recording.Store(false, StoreMemoryOrder::Relaxed);
                    arp_state.current_step_for_gui.Store(k_arp_max_steps, StoreMemoryOrder::Relaxed);
                } else {
                    arp_state.current_step_for_gui.Store(0, StoreMemoryOrder::Relaxed);
                    arp_state.recording.Store(true, StoreMemoryOrder::Relaxed);
                }
            }
        }
    }

    // SLICING section (slice mode only)
    if (is_sliced) {
        auto const section = do_section(controls, "arp.slicing-section"_s);
        do_heading(section, "SLICING"_s);
        auto const row = do_control_row(section);

        u32 num_slices = 0;
        if (auto s = layer_proc.instrument.TryGetFromTag<InstrumentType::Sampler>()) {
            if (*s) {
                auto const& regions = (*s)->instrument.regions;
                if (regions.size == 1) num_slices = (u32)regions[0].slices.size;
            }
        }
        if (num_slices > 1) {
            auto const offset_current = (int)arp_state.slice_start_offset.Load(LoadMemoryOrder::Relaxed);
            auto const offset_new = do_int_dragger_cell(
                row,
                "Offset"_s,
                "Offset picks which of the Instrument's slices the pattern starts from, so you can begin part-way into the loop. Shifting the start is an easy way to get a fresh groove out of a familiar loop."_s,
                offset_current,
                0,
                (int)Min(num_slices - 1, (u32)255),
                Format(g.scratch_arena, "{}", offset_current),
                secondary_greyed);
            if (offset_new && !secondary_greyed)
                arp_state.slice_start_offset.Store((u8)*offset_new, StoreMemoryOrder::Relaxed);

            auto const length_current = (int)arp_state.slice_loop_length.Load(LoadMemoryOrder::Relaxed);
            auto const length_new = do_int_dragger_cell(
                row,
                "Length"_s,
                "Length sets how many slices play before the pattern loops back to the Offset, counting from the offset onwards and wrapping round the end if it needs to. Set it to All to play every slice.\n\n"
                "Looping a short run of slices is how you turn a long loop into a tight, repeating figure."_s,
                length_current,
                0,
                (int)Min(num_slices, (u32)255),
                length_current ? (String)Format(g.scratch_arena, "{}", length_current) : "All"_s,
                secondary_greyed);
            if (length_new && !secondary_greyed)
                arp_state.slice_loop_length.Store((u8)*length_new, StoreMemoryOrder::Relaxed);
        }
    }
}

static bool IsLayerScreenshotRequest() {
    if (IsScreenshotRequest("layer-top-controls"_s)) return true;
    if (IsScreenshotRequest("layers"_s)) return true;
    if (IsScreenshotRequest("layer-playback-granular-fixed"_s)) return true;
    if (IsScreenshotRequest("key-range-controls"_s)) return true;
    if (IsScreenshotRequest("velocity-curve"_s)) return true;
    if (IsScreenshotRequest("loop-mode-menu"_s)) return true;
    if (IsScreenshotRequest("looping"_s)) return true;
    if (IsScreenshotRequest("layer-tab-menu"_s)) return true;
    if (IsGranularScreenshotRequest()) return true;
    if (IsArpSectionScreenshotRequest()) return true;
    // Layer 1's Instrument browser opens from this tab, where it sits directly below its selector.
    for (auto const region : Array {"browser-browse"_s, "browser-full"_s, "browser-menu"_s})
        if (IsScreenshotRequest(region)) return true;
    for (auto const page : EnumIterator<LayerPageType>()) {
        Array<char, 32> region_storage;
        FixedWriter region {region_storage};
        FormatAppend(region, "layer-{}", EnumToString(page));
        if (IsScreenshotRequest(region.WrittenString())) return true;
    }
    return false;
}

void LayerPanelPreUpdate(GuiState& g) {
    if (g.mid_panel_state.tab == MidPanelTab::Layers) return;
    if (!IsLayerScreenshotRequest()) return;
    g.mid_panel_state.tab = MidPanelTab::Layers;
}

void DoLayerPanel(GuiState& g, GuiFrameContext const& frame_context, u8 layer_index, Box parent) {
    if (IsScreenshotRequest("key-range-controls"_s) || IsScreenshotRequest("velocity-curve"_s))
        g.layer_panel_states[layer_index].selected_page = LayerPageType::Config;

    if (IsScreenshotRequest("layer-resonator"_s)) {
        // Experimental parameters aren't saved in the screenshot presets.
        if (!prefs::GetBool(g.prefs, PreferenceDescriptor(Preference::ExperimentalParams)))
            prefs::SetValue(g.prefs, PreferenceDescriptor(Preference::ExperimentalParams), true);
        if (layer_index == 0 &&
            !g.engine.processor.main_params.BoolValue(layer_index, LayerParamIndex::ResonatorOn))
            SetParameterValue(g.engine.processor,
                              ParamIndexFromLayerParamIndex(layer_index, LayerParamIndex::ResonatorOn),
                              1.0f,
                              {});
    }

    if (g.layer_panel_states[layer_index].selected_page == LayerPageType::Resonator &&
        !prefs::GetBool(g.prefs, PreferenceDescriptor(Preference::ExperimentalParams)))
        g.layer_panel_states[layer_index].selected_page = LayerPageType::Main;

    auto const root = DoBox(g.builder,
                            parent,
                            {
                                .size = k_fill,
                                .direction = Direction::Column,
                            });

    // Top controls: houses the instrument selector and will later contain volume, tune, pan, etc.
    auto const top_controls = DoBox(g.builder,
                                    root,
                                    {
                                        .size = {k_fill, k_hug},
                                        .padding {
                                            .lr = 6.3f,
                                            .t = 6.3f,
                                        },
                                        .direction = Direction::Column,
                                        .name = layer_index == 0 ? "layer-top.controls"_s : String {},
                                    });

    DoInstSelector(g, frame_context, layer_index, top_controls);

    if (g.engine.Layer(layer_index).instrument.tag == InstrumentType::None) return;

    DoWhitespace(g.builder, top_controls, 12);

    DoMixerRow(g, layer_index, top_controls);

    DoWhitespace(g.builder, top_controls, 12);

    DoPageTabs(g, layer_index, root);

    auto const page_container = DoBox(g.builder,
                                      root,
                                      {
                                          .size = k_fill,
                                          .padding = {.lr = 15, .tb = 12},
                                          .align = Align::Middle,
                                          .name = layer_index == 0 ? "layer.page-container"_s : String {},
                                      });

    // Page content
    switch (g.layer_panel_states[layer_index].selected_page) {
        case LayerPageType::Main: DoMainPage(g, layer_index, page_container); break;
        case LayerPageType::Playback: DoPlaybackPage(g, layer_index, page_container); break;
        case LayerPageType::Lfo: DoLfoPage(g, layer_index, page_container); break;
        case LayerPageType::Eq: DoEqPage(g, layer_index, page_container); break;
        case LayerPageType::Arp: DoArpPage(g, layer_index, page_container); break;
        case LayerPageType::Resonator: DoResonatorPage(g, layer_index, page_container); break;
        case LayerPageType::Config: DoConfigPage(g, layer_index, page_container); break;
        case LayerPageType::Count: PanicIfReached();
    }

    if (layer_index == 0) {
        // Page-switching state adjustments for layer-* screenshots. Capture is handled centrally by
        // MaybeFireScreenshot once the right page has rendered and registered its named rects.
        for (auto const page : EnumIterator<LayerPageType>()) {
            Array<char, 32> region_storage;
            FixedWriter region {region_storage};
            FormatAppend(region, "layer-{}", EnumToString(page));
            if (!IsScreenshotRequest(region.WrittenString())) continue;
            g.layer_panel_states[layer_index].selected_page = page;
            break;
        }

        if (IsGranularScreenshotRequest() || IsScreenshotRequest("loop-mode-menu"_s) ||
            IsScreenshotRequest("looping"_s)) {
            g.layer_panel_states[layer_index].selected_page = LayerPageType::Playback;
        }
        if (IsScreenshotRequest("layer-tab-menu"_s))
            g.layer_panel_states[layer_index].selected_page = LayerPageType::Main;
        if (IsArpSectionScreenshotRequest())
            g.layer_panel_states[layer_index].selected_page = LayerPageType::Arp;
    }
}

static constexpr u64 PageId(u32 layer_index) {
    constexpr u64 k_ids[] = {
        HashFnv1a("layer.0.page"),
        HashFnv1a("layer.1.page"),
        HashFnv1a("layer.2.page"),
    };
    return k_ids[layer_index];
}

static constexpr u64 ArpShowAllId(u32 layer_index) {
    constexpr u64 k_ids[] = {
        HashFnv1a("layer.0.arp_show_all"),
        HashFnv1a("layer.1.arp_show_all"),
        HashFnv1a("layer.2.arp_show_all"),
    };
    return k_ids[layer_index];
}

GuiSubsystem<LayerPanelState> const g_layer_panel_subsystem {
    .encode =
        [](LayerPanelState const& s, imgui::Context&, persistent_store::StoreTable& out, Arena& arena) {
            persistent_store::AddValue(out, arena, PageId(s.layer_index), s.selected_page);
            persistent_store::AddValue(out,
                                       arena,
                                       ArpShowAllId(s.layer_index),
                                       s.arp_step_sequencer_show_all);
        },
    .decode =
        [](LayerPanelState& s, imgui::Context&, persistent_store::StoreTable const& store) {
            persistent_store::ReadEnum(store, PageId(s.layer_index), s.selected_page);
            persistent_store::ReadValue(store, ArpShowAllId(s.layer_index), s.arp_step_sequencer_show_all);
        },
};
