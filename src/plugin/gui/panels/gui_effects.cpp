// Copyright 2024-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "gui_effects.hpp"

#include <IconsFontAwesome6.h>

#include "base/foundation/container/array_list.hpp"
#include "base/os/threading.hpp"

#include "shared/descriptors/param_descriptors.hpp"

#include "engine/engine.hpp"
#include "gui/controls/gui_bit_crush_display.hpp"
#include "gui/controls/gui_chorus_display.hpp"
#include "gui/controls/gui_compressor_display.hpp"
#include "gui/controls/gui_delay_display.hpp"
#include "gui/controls/gui_distortion_display.hpp"
#include "gui/controls/gui_filter_graphs.hpp"
#include "gui/controls/gui_limiter_display.hpp"
#include "gui/controls/gui_phaser_display.hpp"
#include "gui/controls/gui_reverb_display.hpp"
#include "gui/controls/gui_stereo_widen_display.hpp"
#include "gui/controls/gui_waveform.hpp"
#include "gui/core/custom_icons.hpp"
#include "gui/core/gui_screenshot.hpp"
#include "gui/core/gui_state.hpp"
#include "gui/elements/gui_common_elements.hpp"
#include "gui/elements/gui_element_drawing.hpp"
#include "gui/elements/gui_param_elements.hpp"
#include "gui/elements/gui_popup_menu.hpp"
#include "gui/framework/colours.hpp"
#include "gui/framework/gui_builder.hpp"
#include "gui/framework/gui_imgui.hpp"
#include "gui/panels/gui_ir_browser.hpp"
#include "gui/panels/gui_macros.hpp"
#include "gui/panels/gui_mid_panel.hpp"
#include "gui/panels/gui_section_menu.hpp"
#include "processor/effect.hpp"
#include "processor/effect_limiter.hpp"

constexpr f32 k_fx_knob_w = 30;
constexpr f32 k_fx_controls_gap_x = 30;
constexpr f32 k_fx_controls_gap_y = 8;
// A knob with its label beneath: the unit of height that rows of controls are built from.
constexpr f32 k_fx_cell_h = (k_fx_knob_w * 0.96f) + 2 + k_font_body_size;
constexpr f32 k_fx_box_w = 210;
constexpr f32 k_fx_row_h = 72;
constexpr f32 k_fx_docked_display_h = k_fx_row_h - 4 - k_mid_button_height;
constexpr f32 k_fx_heading_h = 20;
constexpr f32 k_fx_heading_text_pad_lr = 8;

// In display order. Parameters with the same grouping_within_module must be adjacent.
constexpr auto k_phaser_params = Array {
    ParamIndex::PhaserCenterSemitones,
    ParamIndex::PhaserFeedback,
    ParamIndex::PhaserShape,
    ParamIndex::PhaserModFreqHz,
    ParamIndex::PhaserModDepth,
    ParamIndex::PhaserStereoAmount,
};

static String EffectScreenshotIdName(EffectType type) {
    switch (type) {
        case EffectType::Distortion: return "effect-distortion"_s;
        case EffectType::BitCrush: return "effect-bit-crush"_s;
        case EffectType::Compressor: return "effect-compressor"_s;
        case EffectType::FilterEffect: return "effect-filter"_s;
        case EffectType::StereoWiden: return "effect-stereo-widen"_s;
        case EffectType::Chorus: return "effect-chorus"_s;
        case EffectType::Reverb: return "effect-reverb"_s;
        case EffectType::Delay: return "effect-delay"_s;
        case EffectType::ConvolutionReverb: return "effect-convolution-reverb"_s;
        case EffectType::Phaser: return "effect-phaser"_s;
        case EffectType::Eq: return "effect-eq"_s;
        case EffectType::Limiter: return "effect-limiter"_s;
        case EffectType::Count: break;
    }
    PanicIfReached();
}

static Optional<EffectType> RequestedEffectScreenshot() {
    for (auto const type_index : Range(k_num_effect_types))
        if (IsScreenshotRequest(EffectScreenshotIdName((EffectType)type_index)))
            return (EffectType)type_index;
    return k_nullopt;
}

bool IsEffectScreenshotRequest() { return RequestedEffectScreenshot().HasValue(); }

static void PrepareRackForEffectScreenshot(GuiState& g) {
    // The knob screenshots show the Filter's knobs, which must be in view whatever the preset's rack order.
    auto const requested = IsScreenshotRequest("knob"_s) || IsScreenshotRequest("knob-menu"_s)
                               ? Optional<EffectType> {EffectType::FilterEffect}
                               : RequestedEffectScreenshot();
    if (!requested) return;
    for (auto const type_index : Range(k_num_effect_types))
        g.engine.fx_visible.SetToValue(type_index, type_index == ToInt(*requested));
    auto const on_param = k_effect_info[ToInt(*requested)].on_param_index;
    if (!g.engine.processor.main_params.BoolValue(on_param))
        SetParameterValue(g.engine.processor, on_param, 1.0f, {});
}

struct FXColours {
    Col back;
    Col highlight;
    Col button;
};

static SectionMenuOptions EffectMenuOptions(EffectType type) {
    return {
        .section = EffectSection {type},
        .name = k_effect_info[ToInt(type)].name,
        .reset_section = ModuleTabSection {ParameterModule::Effect, EffectTypeToParameterModule(type)},
        .reset_options = {.preserve_enablement = true},
    };
}

static SectionMenuOptions FxRackMenuOptions() {
    return {
        .section = FxRackSection {},
        .name = "Entire FX Rack"_s,
    };
}

// Keeps the relative order within both groups, but moves every effect that is in the rack above every
// effect that isn't.
static EffectsArray EffectsOrderWithActiveFirst(EffectsArray const& effects,
                                                Bitset<k_num_effect_types> const& in_rack) {
    EffectsArray result {};
    usize index = 0;
    for (auto const fx : effects)
        if (in_rack.Get(ToInt(fx->type))) result[index++] = fx;
    for (auto const fx : effects)
        if (!in_rack.Get(ToInt(fx->type))) result[index++] = fx;
    ASSERT(index == effects.size);
    return result;
}

static void DoTidyFxOrderMenuItem(GuiState& g, Box root) {
    auto& processor = g.engine.processor;
    auto const current_order = processor.desired_effects_order.Load(LoadMemoryOrder::Relaxed);
    auto const new_order = EncodeEffectsArray(
        EffectsOrderWithActiveFirst(DecodeEffectsArray(current_order, processor.effects_ordered_by_type),
                                    g.engine.fx_visible));
    auto const already_ordered = new_order == current_order;

    if (MenuItem(
            g.builder,
            root,
            {
                .text = "Tidy FX Order"_s,
                .tooltip = "Group all the turned-on effects at the top without changing their order"_s,
                .mode = already_ordered ? MenuItemOptions::Mode::Disabled : MenuItemOptions::Mode::Active,
                .no_icon_gap = true,
            })
            .button_fired &&
        !already_ordered) {
        processor.desired_effects_order.Store(new_order, StoreMemoryOrder::Release);
        processor.inbox_flags.FetchOr(audio_thread_inbox::FxOrderChanged, RmwMemoryOrder::Release);
        processor.host.request_process(&processor.host);
        RecordUndoableStep(g.engine, "FX order");
    }
}

static imgui::Id EffectMenuPopupId(GuiState& g, EffectType type) {
    return g.imgui.MakeId(SourceLocationHash() + ToInt(type));
}

static void DoEffectRightClickMenu(GuiState& g,
                                   imgui::Id button_id,
                                   Rect window_r,
                                   EffectType type,
                                   bool in_switchboard) {
    DoRightClickMenu(g,
                     {
                         .button_id = button_id,
                         .popup_id = EffectMenuPopupId(g, type),
                         .interaction_r = window_r,
                         .do_menu_items =
                             [&](Box root) {
                                 auto const do_extra_items = [&](Box menu_root) {
                                     DoTidyFxOrderMenuItem(g, menu_root);
                                 };
                                 auto options = EffectMenuOptions(type);
                                 if (in_switchboard) options.do_extra_items = do_extra_items;
                                 DoSectionMenuItems(g, root, options);
                             },
                     });
}

constexpr auto k_fx_rack_context_menu_popup_id = (imgui::Id)SourceLocationHash();

// Items for the context menu shown on the empty background of the switchboard or effects rack: the whole
// rack's menu, plus pasting a previously copied single effect onto its matching effect.
static void DoFxRackContextMenuItems(GuiState& g, Box root) {
    auto const copied_effect = ({
        Optional<EffectType> type {};
        if (g.snapshot_clipboard.HasValue() &&
            g.snapshot_clipboard->section.tag == StateSnapshotSectionKind::Effect)
            type = g.snapshot_clipboard->section.Get<EffectSection>().type;
        type;
    });

    auto const do_extra_items = [&](Box menu_root) {
        if (g.fx_rack_context_menu_in_switchboard) DoTidyFxOrderMenuItem(g, menu_root);
        if (!copied_effect) return;
        if (MenuItem(
                g.builder,
                menu_root,
                {
                    .text = Format(g.scratch_arena, "Paste {}"_s, k_effect_info[ToInt(*copied_effect)].name),
                    .tooltip = "Paste the previously copied effect"_s,
                    .no_icon_gap = true,
                })
                .button_fired)
            ApplySectionOfState(g.engine,
                                g.snapshot_clipboard->snapshot,
                                g.snapshot_clipboard->section,
                                EffectSection {*copied_effect});
    };

    auto options = FxRackMenuOptions();
    if (g.fx_rack_context_menu_in_switchboard || copied_effect) options.do_extra_items = do_extra_items;
    DoSectionMenuItems(g, root, options);
}

// Detects a right-click on the empty background of the switchboard/rack and opens the context menu at the
// cursor. Register this BEFORE the effects/toggles so their own menus take precedence. Uses the default
// cursor so hovering the empty area doesn't show a button cursor. `id_seed` must be unique per call site.
static void
TryOpenFxRackContextMenu(GuiState& g, Rect background_window_r, u64 id_seed, bool in_switchboard) {
    if (g.imgui.ButtonBehaviour(background_window_r,
                                g.imgui.MakeId(id_seed),
                                {
                                    .mouse_button = MouseButton::Right,
                                    .event = MouseButtonEvent::Up,
                                    .cursor_type = CursorType::Default,
                                })) {
        g.fx_rack_context_menu_anchor = {.pos = GuiIo().in.cursor_pos, .size = {1, 1}};
        g.fx_rack_context_menu_in_switchboard = in_switchboard;
        g.imgui.OpenPopupMenu(k_fx_rack_context_menu_popup_id, g.imgui.MakeId(id_seed));
    }
}

// Renders the FX-rack context menu popup (anchored at the cursor) if it's open. Call once per frame.
static void DoFxRackContextMenuPopup(GuiState& g) {
    if (!g.imgui.IsPopupMenuOpen(k_fx_rack_context_menu_popup_id)) return;

    DoBoxViewport(g.builder,
                  {
                      .run =
                          [&](GuiBuilder&) {
                              auto const root = DoBox(g.builder,
                                                      {
                                                          .direction = Direction::Column,
                                                      });
                              DoFxRackContextMenuItems(g, root);
                          },
                      .bounds = g.fx_rack_context_menu_anchor,
                      .imgui_id = k_fx_rack_context_menu_popup_id,
                      .viewport_config = k_default_popup_menu_viewport,
                  });
}

static constexpr FXColours FxColoursFromHue(Col::Id hue, u8 back_alpha, u8 button_alpha) {
    return {
        .back = {.c = hue, .alpha = back_alpha},
        .highlight = {.c = hue},
        .button = {.c = hue, .alpha = button_alpha},
    };
}

static FXColours FxColoursForType(EffectType type) {
    switch (type) {
        case EffectType::Distortion: return FxColoursFromHue(Col::LimeGreen, 50, 207);
        case EffectType::BitCrush: return FxColoursFromHue(Col::YellowGreen, 68, 206);
        case EffectType::Compressor: return FxColoursFromHue(Col::Orchid, 56, 226);
        case EffectType::FilterEffect: return FxColoursFromHue(Col::HotPink, 61, 205);
        case EffectType::StereoWiden: return FxColoursFromHue(Col::Amber, 60, 223);
        case EffectType::Chorus: return FxColoursFromHue(Col::Lilac, 93, 238);
        case EffectType::Reverb: return FxColoursFromHue(Col::Coral, 74, 184);
        case EffectType::Delay: return FxColoursFromHue(Col::SkyBlue, 88, 255);
        case EffectType::ConvolutionReverb: return FxColoursFromHue(Col::Mint, 49, 165);
        case EffectType::Phaser: return FxColoursFromHue(Col::Cyan, 72, 179);
        case EffectType::Eq: return FxColoursFromHue(Col::Violet, 61, 205);
        case EffectType::Limiter: return FxColoursFromHue(Col::Crimson, 56, 226);
        case EffectType::Count: PanicIfReached();
    }
    return {};
}

static void DoKnobJoiningLine(GuiState& g, Box knob1, Box knob2) {
    if (auto const r1 = BoxRect(g.builder, knob1)) {
        if (auto const r2 = BoxRect(g.builder, knob2)) {
            auto const wr1 = g.imgui.ViewportRectToWindowRect(*r1);
            auto const wr2 = g.imgui.ViewportRectToWindowRect(*r2);
            auto const thickness = WwToPixels(3.0f);
            auto const pad = WwToPixels(6.0f);
            auto const y = wr1.CentreY() - (thickness / 2) - WwToPixels(7.4f);
            g.imgui.draw_list->AddHorizontalLine(wr1.Right() + pad,
                                                 wr2.x - pad,
                                                 y,
                                                 ToU32({.c = Col::White, .alpha = 37}),
                                                 thickness);
        }
    }
}

// Switchboard cards are narrow so they use the abbreviated names; the rack heading has room for the
// unabbreviated name.
static String EffectRackHeadingName(EffectType type) {
    if (type == EffectType::ConvolutionReverb) return "Convolution Reverb"_s;
    return k_effect_info[ToInt(type)].name;
}

static f32 FxColumnsWidth(f32 num_columns) {
    return (num_columns * (k_fx_knob_w + k_fx_controls_gap_x)) - k_fx_controls_gap_x;
}

// The single row of controls that every effect lays out on: fixed-width cells separated by the column gap,
// so controls in different effects line up down the rack.
static Box DoFxControlsRow(GuiBuilder& builder, Box parent, u64 loc_hash = SourceLocationHash()) {
    return DoBox(builder,
                 parent,
                 {
                     .size = {FxColumnsWidth(12), k_hug},
                     .gap = {k_fx_controls_gap_x, 0},
                     .direction = Direction::Row,
                 },
                 loc_hash);
}

static void
DoFxSpacer(GuiBuilder& builder, Box parent, f32 num_columns, u64 loc_hash = SourceLocationHash()) {
    DoBox(builder,
          parent,
          {
              .size = {FxColumnsWidth(num_columns), 1},
          },
          loc_hash);
}

// Pushes whatever follows it to the right-hand end of the controls row.
static void DoFxFillSpacer(GuiBuilder& builder, Box parent, u64 loc_hash = SourceLocationHash()) {
    DoBox(builder,
          parent,
          {
              .size = {k_fill, 1},
          },
          loc_hash);
}

static Optional<Rect>
DoFxDisplayBox(GuiBuilder& builder, Box parent, f32x2 size, u64 loc_hash = SourceLocationHash()) {
    return BoxRect(builder,
                   DoBox(builder,
                         parent,
                         {
                             .size = size,
                         },
                         loc_hash));
}

// A display with a menu docked beneath it, for displays that aren't interactive and so can spare the height.
static Box DoFxDockedDisplayColumn(GuiBuilder& builder, Box parent, u64 loc_hash = SourceLocationHash()) {
    return DoBox(builder,
                 parent,
                 {
                     .size = {k_fx_box_w, k_hug},
                     .gap = 4,
                     .direction = Direction::Column,
                 },
                 loc_hash);
}

// A small graph that sits level with the knobs it describes.
static Optional<Rect> DoFxMiniGraphBox(GuiBuilder& builder, Box parent, u64 loc_hash = SourceLocationHash()) {
    auto const cell = DoBox(builder,
                            parent,
                            {
                                .size = {FxColumnsWidth(2), k_fx_cell_h},
                                .direction = Direction::Column,
                                .align = Align::Start,
                            },
                            loc_hash);
    return BoxRect(builder,
                   DoBox(builder,
                         cell,
                         {
                             .size = {k_fill, 32},
                         },
                         loc_hash));
}

// A cell for a labelled menu whose label lines up with the knob labels beside it.
static Box DoFxMenuCell(GuiBuilder& builder, Box parent, u64 loc_hash = SourceLocationHash()) {
    return DoBox(builder,
                 parent,
                 {
                     .size = {FxColumnsWidth(3), k_fx_cell_h},
                     .direction = Direction::Column,
                     .align = Align::End,
                 },
                 loc_hash);
}

static void DoIrSelectorRightClickMenu(GuiState& g, Box selector_button) {
    auto const right_click_id = g.imgui.MakeId("ir-selector-popup");

    DoRightClickMenu(g, selector_button, right_click_id, [&](Box root) {
        if (MenuItem(g.builder,
                     root,
                     {
                         .text = "Unload IR"_s,
                         .mode = !g.engine.processor.convo.ir_id ? MenuItemOptions::Mode::Disabled
                                                                 : MenuItemOptions::Mode::Active,
                         .no_icon_gap = true,
                     })
                .button_fired) {
            LoadConvolutionIr(g.engine, k_nullopt);
        }
    });
}

// Run via DoBrowserOpenerViewport: while the IR browser is open, the row floats above the modal's dim and
// stays interactable, with the browser flush against it so the two read as one element.
static void DoImpulseResponseSelectorRow(GuiState& g, GuiFrameContext const& frame_context, bool greyed_out) {
    auto const ir_name = IrName(g.engine, frame_context.lib_table);
    auto const browser_id = g.ir_browser_state.k_panel_id;

    // Row for button + arrows + shuffle
    auto const btn_row = DoMidPanelPrevNextRow(g.builder,
                                               k_nullopt,
                                               PixelsToWw(g.imgui.curr_viewport->unpadded_bounds.w),
                                               BrowserOpenerCornersToRound(g.imgui, browser_id));

    // IR name button
    auto const ir_btn = DoBox(
        g.builder,
        btn_row,
        {
            .text = ir_name,
            .text_colour = greyed_out ? Colours {k_glass_text_dimmed_col}
                                      : Colours {ColSet {
                                            .base = k_glass_text_col,
                                            .hot = k_glass_text_hot_col,
                                            .active = k_glass_text_on_col,
                                        }},
            .text_justify = TextJustification::CentredLeft,
            .text_overflow = TextOverflow::DotsOnRight,
            .size = {k_fill, k_mid_button_height},
            .button = true,
            .tooltip = FunctionRef<String()> {[&]() -> String {
                AllocatingWriter buffer {g.scratch_arena};
                if (greyed_out) buffer.Append("Not active. "_s);
                buffer.Append(
                    "Open the IR Browser to choose an impulse response: the sample that gives this reverb its character."_s);
                if (!g.engine.processor.convo.ir_id)
                    buffer.Append(" There's no reverb until one is loaded."_s);
                if (auto const ir = CurrentIr(g.engine, frame_context.lib_table); ir && ir->description)
                    FormatAppend(buffer, "\n\n{}: {}", ir_name, *ir->description);
                return buffer.ToOwnedString();
            }},
        });

    if (ir_btn.button_fired) g.imgui.ToggleModalViewport(browser_id);

    DoIrSelectorRightClickMenu(g, ir_btn);

    IrBrowserContext context {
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

    // Prev/next arrows
    auto const prev_next = DoMidPanelPrevNextButtons(
        g.builder,
        btn_row,
        {
            .greyed_out = greyed_out,
            .prev_tooltip =
                "Step to the previous IR. A quick way to audition reverb spaces without opening the browser.\n\n" IR_BROWSER_FILTERS_TOOLTIP_NOTE
                ""_s,
            .next_tooltip =
                "Step to the next IR. A quick way to audition reverb spaces without opening the browser.\n\n" IR_BROWSER_FILTERS_TOOLTIP_NOTE
                ""_s,
        });
    if (prev_next.prev_fired) LoadAdjacentIr(context, g.ir_browser_state, SearchDirection::Backward);
    if (prev_next.next_fired) LoadAdjacentIr(context, g.ir_browser_state, SearchDirection::Forward);

    // Shuffle button
    auto const shuffle_btn = DoMidPanelIconButton(
        g.builder,
        btn_row,
        {.icon = MidPanelIcon::Shuffle,
         .tooltip =
             "Jump to a random IR. A quick way to stumble upon reverb spaces you might not have picked yourself.\n\n" IR_BROWSER_FILTERS_TOOLTIP_NOTE
             ""_s,
         .greyed_out = greyed_out});
    if (shuffle_btn.button_fired) LoadRandomIr(context, g.ir_browser_state);

    // Unload button
    auto const has_ir = g.engine.processor.convo.ir_id.HasValue();
    auto const unload_btn = DoMidPanelIconButton(g.builder,
                                                 btn_row,
                                                 {
                                                     .icon = MidPanelIcon::Unload,
                                                     .tooltip = "Unload the current IR."_s,
                                                     .greyed_out = greyed_out || !has_ir,
                                                 });
    if (unload_btn.button_fired && has_ir) LoadConvolutionIr(g.engine, k_nullopt);
}

static void DoImpulseResponseSelector(GuiState& g,
                                      GuiFrameContext const& frame_context,
                                      Box param_container,
                                      bool greyed_out) {
    auto const selector_column = DoBox(g.builder,
                                       param_container,
                                       {
                                           .size = {k_fx_box_w, k_hug},
                                           .gap = 4,
                                           .direction = Direction::Column,
                                       });

    auto const waveform_box = DoBox(
        g.builder,
        selector_column,
        {
            .size = {k_fill, k_fx_docked_display_h},
            .tooltip =
                g.engine.processor.convo.ir_id
                    ? "The waveform of the current impulse response, from start to end. Its shape hints at how the reverb unfolds: a sudden burst, a slow swell or a steady wash."_s
                    : "The waveform of the impulse response appears here once one is loaded."_s,
        });
    if (auto const r = BoxRect(g.builder, waveform_box)) DoImpulseResponseWaveform(g, *r, greyed_out);

    auto const btn_row_bounds = DoBox(g.builder,
                                      selector_column,
                                      {
                                          .size = {k_fill, k_mid_button_height},
                                      });
    DoBrowserOpenerViewport(
        g.builder,
        {
            .browser_id = g.ir_browser_state.k_panel_id,
            .browser_state = g.ir_browser_state.common_state,
            .viewport_id = g.imgui.MakeId("ir-selector"),
            .bounds = btn_row_bounds,
            .run = [&g, &frame_context, greyed_out](
                       GuiBuilder&) { DoImpulseResponseSelectorRow(g, frame_context, greyed_out); },
            .debug_name = "ir-selector",
        });
}

// Six dots marking something that can be dragged up and down the chain.
constexpr f32x2 k_fx_grip_size = {6, 10};

static void DrawFxGrip(DrawList& draw_list, Rect grip_r) {
    auto const dot_radius = WwToPixels(1.0f);
    for (auto const dot_column : Range(2))
        for (auto const dot_row : Range(3))
            draw_list.AddCircleFilled(
                f32x2 {
                    grip_r.x + dot_radius + ((f32)dot_column * (grip_r.w - (dot_radius * 2))),
                    grip_r.y + dot_radius + ((f32)dot_row * ((grip_r.h - (dot_radius * 2)) / 2)),
                },
                dot_radius,
                ToU32(k_glass_icon_dimmed_col));
}

// The right portion of a switchboard card shows a cross when the effect is in the rack and a plus when it
// isn't. This icon is the zone that adds/removes the effect. For an effect in the rack, clicking anywhere
// else on the card scrolls the rack to it; for an effect not in the rack, the rest of the card only responds
// to dragging.
static Rect SwitchboardCardIconRect(Rect card_r) {
    auto const w = WwToPixels(26.0f);
    return {.xywh = {card_r.Right() - w, card_r.y, w, card_r.h}};
}

// The left portion holds the power icon, which for an effect in the rack is the zone that bypasses it.
static Rect SwitchboardCardPowerRect(Rect card_r) {
    return {.xywh = {card_r.x, card_r.y, WwToPixels(20.0f), card_r.h}};
}

static Rect SwitchboardCardGripRect(Rect card_r) {
    auto const w = WwToPixels(18.0f);
    return {.xywh = {SwitchboardCardIconRect(card_r).x - w, card_r.y, w, card_r.h}};
}

struct SwitchboardCardOptions {
    EffectType type;
    bool in_rack; // Whether the effect is in the rack at all, not whether it's bypassed.
    bool bypassed; // Only meaningful when in_rack.
    // The body, the power icon and the add/remove icon light up separately so it's clear which one the
    // cursor will act on.
    bool body_hot;
    bool power_hot;
    bool icon_hot;
    bool show_grip;
    bool being_dragged;
};

static void DrawSwitchboardCard(GuiState& g, Rect card_r, SwitchboardCardOptions const& options) {
    auto& draw_list = *g.imgui.draw_list;
    auto const cols = FxColoursForType(options.type);
    auto const rounding = WwToPixels(k_corner_rounding);

    if (options.being_dragged) DrawDropShadow(draw_list, card_r, {.rounding = rounding, .opacity = 0.6f});

    auto const body_col = ToU32(Col {.c = Col::White,
                                     .alpha = options.body_hot  ? (u8)20
                                              : options.in_rack ? (u8)5
                                                                : (u8)0});
    if (options.in_rack)
        DrawControlSurface(g.imgui, card_r, body_col, {.rounding = rounding, .emphasised = options.body_hot});
    else
        draw_list.AddRectFilled(card_r, body_col, rounding);

    bool const lit = options.in_rack && !options.bypassed;

    // Bypassed sits between the two: dimmer than a working effect, but still clearly brighter than one
    // that isn't in the rack.
    auto const text_r =
        card_r.CutLeft(SwitchboardCardPowerRect(card_r).w).CutRight(SwitchboardCardIconRect(card_r).w);
    draw_list.AddTextInRect(text_r,
                            lit               ? ToU32(k_glass_text_col)
                            : options.in_rack ? ToU32(Col {.c = Col::White, .alpha = 170})
                                              : ToU32(k_glass_text_dimmed_col),
                            k_effect_info[ToInt(options.type)].name,
                            {.justification = TextJustification::CentredLeft});

    if (options.show_grip) {
        auto const zone_r = SwitchboardCardGripRect(card_r);
        auto const size = f32x2 {WwToPixels(k_fx_grip_size.x), WwToPixels(k_fx_grip_size.y)};
        DrawFxGrip(draw_list, {.pos = zone_r.Centre() - (size / 2), .size = size});
    }

    // An effect that isn't in the rack has nothing to bypass, so in place of the power icon it has an unlit
    // lamp in its colour.
    if (!options.in_rack)
        draw_list.AddCircleFilled(SwitchboardCardPowerRect(card_r).Centre(),
                                  WwToPixels(2.2f),
                                  ToU32(Col {.c = cols.highlight.c, .alpha = 128}));

    g.fonts.Push(ToInt(FontType::Icons));
    DEFER { g.fonts.Pop(); };

    // Power: the effect's colour only when it's actually processing.
    if (options.in_rack) {
        auto const power_r = SwitchboardCardPowerRect(card_r);
        if (options.power_hot)
            draw_list.AddRectFilled(power_r, ToU32(Col {.c = Col::White, .alpha = 30}), rounding);
        draw_list.AddTextInRect(power_r,
                                lit                                       ? ToU32(cols.button)
                                : (options.body_hot || options.power_hot) ? ToU32(k_glass_icon_col)
                                                                          : ToU32(k_glass_icon_dimmed_col),
                                ICON_FA_POWER_OFF ""_s,
                                {
                                    .justification = TextJustification::Centred,
                                    .font_scaling = 0.8f,
                                });
    }

    {
        auto const icon_r = SwitchboardCardIconRect(card_r);
        if (options.icon_hot)
            draw_list.AddRectFilled(icon_r, ToU32(Col {.c = Col::White, .alpha = 30}), rounding);
        draw_list.AddTextInRect(icon_r,
                                options.icon_hot  ? ToU32(k_glass_text_hot_col)
                                : options.in_rack ? ToU32(k_glass_icon_dimmed_col)
                                                  : ToU32(k_glass_text_dimmed_col),
                                options.in_rack ? ICON_FA_XMARK ""_s : ICON_FA_PLUS ""_s,
                                {
                                    .justification = TextJustification::Centred,
                                    .font_scaling = 0.8f,
                                });
    }
}

struct EffectSectionInfo {
    Effect* fx;
    Box container;
};

// Switchboard: a full-height column of cards, one per effect type, in chain order.
static void DoSwitchboard(GuiState& g, Box root) {
    auto ordered_effects =
        DecodeEffectsArray(g.engine.processor.desired_effects_order.Load(LoadMemoryOrder::Relaxed),
                           g.engine.processor.effects_ordered_by_type);
    auto const& params = g.engine.processor.main_params;

    Array<Box, k_num_effect_types> slots {};

    // Filling the parent divides the column evenly, so the cards stay the same size as each other and as a
    // whole fill the panel, whatever the effect is doing.
    for (auto const slot : Range(k_num_effect_types)) {
        slots[slot] = DoBox(g.builder,
                            root,
                            {
                                .id_extra = (u64)slot,
                                .size = {150.0f, 30},
                                .align = Align::Middle,
                            });
    }

    if (g.builder.IsInputAndRenderPass()) {
        auto& draw_list = *g.imgui.draw_list;

        // Registered before the slots so each slot's own menu takes precedence; this only fires on the
        // empty space around the cards.
        if (auto const r = BoxRect(g.builder, root))
            TryOpenFxRackContextMenu(g, g.imgui.ViewportRectToWindowRect(*r), SourceLocationHash(), true);

        usize fx_index = 0;
        for (auto const slot : Range(k_num_effect_types)) {
            auto const window_slot_r =
                g.imgui.ViewportRectToWindowRect(BoxRect(g.builder, slots[slot]).Value());

            // Drop zone: if dragging and cursor is over this slot (or it's the current drop slot)
            if (g.dragging_fx_switch &&
                (window_slot_r.Contains(GuiIo().in.cursor_pos) || g.dragging_fx_switch->drop_slot == slot)) {
                if (g.dragging_fx_switch->drop_slot != slot)
                    GuiIo().out.IncreaseUpdateInterval(GuiFrameOutput::UpdateInterval::ImmediatelyUpdate);
                g.dragging_fx_switch->drop_slot = slot;
                // Outlined in the effect's colour when it's one that will be heard there.
                auto const dragged_type = g.dragging_fx_switch->fx->type;
                draw_list.AddRectFilled(window_slot_r,
                                        ToU32({.c = Col::White, .alpha = 13}),
                                        WwToPixels(k_corner_rounding));
                draw_list.AddRect(
                    window_slot_r,
                    g.engine.fx_visible.Get(ToInt(dragged_type))
                        ? ToU32(Col {.c = FxColoursForType(dragged_type).highlight.c, .alpha = 150})
                        : ToU32(Col {.c = Col::White, .alpha = 80}),
                    WwToPixels(k_corner_rounding),
                    Corners {0b1111},
                    HairlineThickness());
            } else {
                // Normal slot
                auto fx = ordered_effects[fx_index++];
                if (g.dragging_fx_switch && fx == g.dragging_fx_switch->fx) fx = ordered_effects[fx_index++];

                bool const in_rack = g.engine.fx_visible.Get(ToInt(fx->type));
                bool const bypassed = !EffectIsOn(params, fx);

                auto const btn_id = g.imgui.MakeId(SourceLocationHash() + ToInt(fx->type));
                bool const fired = g.imgui.ButtonBehaviour(window_slot_r, btn_id, {});
                bool const is_hot = g.imgui.IsHot(btn_id);
                bool const is_active = g.imgui.IsActive(btn_id, MouseButton::Left);

                auto const grip_r = SwitchboardCardGripRect(window_slot_r);
                g.imgui.RegisterRectForMouseTracking(grip_r);
                bool const cursor_over_grip = grip_r.Contains(GuiIo().in.cursor_pos);
                bool const cursor_over_icon =
                    SwitchboardCardIconRect(window_slot_r).Contains(GuiIo().in.cursor_pos);

                // The power icon is only there for an effect that's in the rack; otherwise its zone is part
                // of the body.
                auto const power_r = SwitchboardCardPowerRect(window_slot_r);
                g.imgui.RegisterRectForMouseTracking(power_r);
                bool const cursor_over_power = in_rack && power_r.Contains(GuiIo().in.cursor_pos);

                DrawSwitchboardCard(
                    g,
                    window_slot_r,
                    {
                        .type = fx->type,
                        .in_rack = in_rack,
                        .bypassed = bypassed,
                        .body_hot =
                            in_rack && (is_hot || is_active) && !cursor_over_icon && !cursor_over_power,
                        .power_hot = is_hot && cursor_over_power,
                        .icon_hot = is_hot && cursor_over_icon,
                        .show_grip = (is_hot || cursor_over_grip) && !cursor_over_icon && !cursor_over_power,
                    });

                // Marks the effects that the rack is showing, when it's too tall to show them all.
                if (!g.dragging_fx_switch && g.fx_rack_view.scrolls &&
                    g.fx_rack_view.effects_on_screen.Get(ToInt(fx->type))) {
                    bool const next_is_on_screen =
                        fx_index < k_num_effect_types &&
                        g.fx_rack_view.effects_on_screen.Get(ToInt(ordered_effects[fx_index]->type));
                    auto const bottom =
                        next_is_on_screen
                            ? g.imgui.ViewportRectToWindowRect(BoxRect(g.builder, slots[slot + 1]).Value()).y
                            : window_slot_r.Bottom();
                    auto const bar_w = WwToPixels(1.5f);
                    draw_list.AddRectFilled(Rect {.xywh = {window_slot_r.Right() + WwToPixels(3.0f),
                                                           window_slot_r.y,
                                                           bar_w,
                                                           bottom - window_slot_r.y}},
                                            ToU32(Col {.c = Col::White, .alpha = 90}),
                                            next_is_on_screen ? 0 : bar_w / 2);
                }

                auto const action_and_state = ({
                    String s;
                    if (cursor_over_icon)
                        s = in_rack ? "Click to take this effect out of the rack."_s
                                    : "Click to add this effect to the rack."_s;
                    else if (cursor_over_power)
                        s = bypassed
                                ? "Click to un-bypass this effect so it processes the mix again."_s
                                : "Click to bypass this effect, letting the mix pass straight through it."_s;
                    else if (!in_rack)
                        s = "This effect isn't in the rack. Click + to add it."_s;
                    else
                        s = bypassed
                                ? "Click to jump to this effect in the rack. It's bypassed, so the mix passes straight through it."_s
                                : "Click to jump to this effect in the rack."_s;
                    s;
                });

                String const tooltip =
                    Format(g.scratch_arena,
                           "{}\n\n{}\n\nFloe's effect rack is processed in order, from top to bottom."_s,
                           action_and_state,
                           k_effect_info[ToInt(fx->type)].description);

                Tooltip(g,
                        btn_id,
                        window_slot_r,
                        {
                            .tooltip = tooltip,
                            .tooltip_footer = "Drag to reorder the chain. Right-click for more options."_s,
                            .placement = TooltipPlacement::RightThenBelow,
                        });

                DoEffectRightClickMenu(g, btn_id, window_slot_r, fx->type, true);

                if (fired) {
                    auto const press_pos = GuiIo().in.mouse_buttons[0].last_press.point;
                    bool const pressed_icon = SwitchboardCardIconRect(window_slot_r).Contains(press_pos);
                    if (pressed_icon) {
                        BeginUndoableStep(g.engine, in_rack ? "Remove FX"_s : "Add FX"_s);
                        DEFER { EndUndoableStep(g.engine); };
                        SetParameterValue(g.engine.processor,
                                          k_effect_info[ToInt(fx->type)].on_param_index,
                                          in_rack ? 0.0f : 1.0f,
                                          {});
                        g.engine.fx_visible.SetToValue(ToInt(fx->type), !in_rack);
                        if (!in_rack)
                            g.fx_scroll_to = GuiState::FxScrollRequest {.type = fx->type, .flash = false};
                    } else if (in_rack && power_r.Contains(press_pos)) {
                        SetParameterValue(g.engine.processor,
                                          k_effect_info[ToInt(fx->type)].on_param_index,
                                          bypassed ? 1.0f : 0.0f,
                                          {});
                    } else if (in_rack) {
                        g.fx_scroll_to = GuiState::FxScrollRequest {.type = fx->type, .flash = true};
                    }
                }

                // Decided after the right-click menu because that registers its own button behaviour on
                // the same id, which would otherwise reinstate the hand cursor.
                if (is_hot || is_active) {
                    GuiIo().out.wants.cursor_type = cursor_over_grip                ? CursorType::AllArrows
                                                    : (in_rack || cursor_over_icon) ? CursorType::Hand
                                                                                    : CursorType::Default;
                }

                // Drag start detection
                if (is_active && !g.dragging_fx_switch) {
                    auto const click_pos = GuiIo().in.mouse_buttons[0].last_press.point;
                    auto const current_pos = GuiIo().in.cursor_pos;
                    auto const delta = current_pos - click_pos;

                    constexpr f32 k_wiggle_room = 3;
                    if (Sqrt((delta.x * delta.x) + (delta.y * delta.y)) > k_wiggle_room)
                        g.dragging_fx_switch =
                            DraggingFX {btn_id, fx, slot, GuiIo().in.cursor_pos - window_slot_r.pos};
                }
            }
        }

        // Floating card during drag
        if (g.dragging_fx_switch) {
            Rect card_r = g.imgui.ViewportRectToWindowRect(BoxRect(g.builder, slots[0]).Value());
            card_r.pos = GuiIo().in.cursor_pos - g.dragging_fx_switch->relative_grab_point;

            DrawSwitchboardCard(
                g,
                card_r,
                {
                    .type = g.dragging_fx_switch->fx->type,
                    .in_rack = (bool)g.engine.fx_visible.Get(ToInt(g.dragging_fx_switch->fx->type)),
                    .bypassed = !EffectIsOn(params, g.dragging_fx_switch->fx),
                    .body_hot = true,
                    .icon_hot = false,
                    .show_grip = true,
                    .being_dragged = true,
                });

            GuiIo().out.wants.cursor_type = CursorType::AllArrows;
        }

        // Handle release
        if (g.dragging_fx_switch && g.imgui.WasJustDeactivated(g.dragging_fx_switch->id, MouseButton::Left)) {
            MoveEffectToNewSlot(ordered_effects, g.dragging_fx_switch->fx, g.dragging_fx_switch->drop_slot);
            g.engine.processor.desired_effects_order.Store(EncodeEffectsArray(ordered_effects),
                                                           StoreMemoryOrder::Release);
            g.engine.processor.inbox_flags.FetchOr(audio_thread_inbox::FxOrderChanged,
                                                   RmwMemoryOrder::Release);
            g.engine.processor.host.request_process(&g.engine.processor.host);
            RecordUndoableStep(g.engine, "FX order");
            g.dragging_fx_switch.Clear();
        }
    }
}

// A gain reduction meter is a single bar, so it's drawn much narrower than a stereo peak meter.
constexpr f32 k_gain_reduction_meter_w = 9.0f;

// Row of meters that fills the height of its parent.
static Box DoFxMetersRow(GuiState& g, Box parent) {
    return DoBox(g.builder,
                 parent,
                 {
                     .size = {k_hug, k_fill},
                     .gap = 14,
                     .direction = Direction::Row,
                 });
}

struct FxMeterColumnOptions {
    Box parent;
    u64 id_extra;
    String label;
    f32 width;
    bool greyed_out;
};

// A single meter in a row made by DoFxMetersRow, with its label underneath.
static void DoFxMeterColumn(GuiState& g,
                            FxMeterColumnOptions const& options,
                            FunctionRef<void(Rect)> draw,
                            FunctionRef<MeterTooltipText()> text) {
    auto const column = DoBox(g.builder,
                              options.parent,
                              {
                                  .id_extra = options.id_extra,
                                  .size = {options.width, k_fill},
                                  .gap = 3,
                                  .direction = Direction::Column,
                              });
    auto const meter_box =
        DoBox(g.builder,
              column,
              {
                  .size = k_fill,
                  .tooltip = FunctionRef<String()> {[&]() -> String { return text().tooltip; }},
                  .value_popup = FunctionRef<String()> {[&]() -> String { return text().value_popup; }},
              });
    if (auto const r = BoxRect(g.builder, meter_box)) draw(g.imgui.ViewportRectToWindowRect(*r));
    DoBox(g.builder,
          column,
          {
              .text = options.label,
              .text_colour =
                  options.greyed_out ? Colours {k_glass_text_dimmed_col} : Colours {k_glass_text_col},
              .text_justify = TextJustification::Centred,
              .size = {k_fill, k_font_body_size},
          });
}

// The display box for the level-controlling effects: a curve with the meters alongside it.
struct FxDynamicsBox {
    Optional<Rect> curve_r;
    Box meters_row;
};

static FxDynamicsBox DoFxDynamicsBox(GuiState& g, Box parent) {
    auto const box = DoBox(g.builder,
                           parent,
                           {
                               .size = {k_fx_box_w, k_fx_row_h},
                               .gap = 10,
                               .direction = Direction::Row,
                           });
    auto const curve = DoBox(g.builder,
                             box,
                             {
                                 .size = k_fill,
                             });
    return {.curve_r = BoxRect(g.builder, curve), .meters_row = DoFxMetersRow(g, box)};
}

// Per-effect-type parameter controls.
static void DoEffectParams(GuiState& g,
                           GuiFrameContext const& frame_context,
                           Effect& fx,
                           Box controls_pane,
                           Col highlight_col,
                           bool greyed_out) {

    auto& engine = g.engine;
    auto& params = engine.processor.main_params;

    auto const knob = [&](Box parent, ParamIndex index, bool bidirectional = false) {
        return DoKnobParameter(g,
                               parent,
                               params.DescribedValue(index),
                               {
                                   .width = k_fx_knob_w,
                                   .knob_highlight_col = highlight_col,
                                   .greyed_out = greyed_out,
                                   .bidirectional = bidirectional,
                               });
    };

    auto const row = DoFxControlsRow(g.builder, controls_pane);

    switch (fx.type) {
        case EffectType::StereoWiden: {
            auto const box = DoFxDockedDisplayColumn(g.builder, row);
            if (auto const r = DoFxDisplayBox(g.builder, box, f32x2 {k_fill, k_fx_docked_display_h}))
                DoStereoWidenDisplay(g, *r, greyed_out);
            DoMenuParameter(g,
                            box,
                            params.DescribedValue(ParamIndex::StereoWidenMode),
                            {.width = k_fx_box_w, .greyed_out = greyed_out, .label = false});

            knob(row, ParamIndex::StereoWidenWidth, true);
            if (params.IntValue<param_values::StereoWidenMode>(ParamIndex::StereoWidenMode) ==
                param_values::StereoWidenMode::BassMono)
                knob(row, ParamIndex::StereoWidenBassMono);
            break;
        }

        case EffectType::Distortion: {
            auto const is_legacy = param_values::IsLegacyDistortionType(
                params.IntValue<param_values::DistortionType>(ParamIndex::DistortionType));

            auto const box = DoFxDockedDisplayColumn(g.builder, row);
            if (auto const r = DoFxDisplayBox(g.builder, box, f32x2 {k_fill, k_fx_docked_display_h}))
                DoDistortionDisplay(g, *r, greyed_out);
            DoMenuParameter(g,
                            box,
                            params.DescribedValue(ParamIndex::DistortionType),
                            {.width = k_fx_box_w, .greyed_out = greyed_out, .label = false});

            knob(row, ParamIndex::DistortionDrive);
            knob(row, ParamIndex::DistortionPunish);
            knob(row, ParamIndex::DistortionTilt, true);
            DoFxFillSpacer(g.builder, row);
            // Only Legacy types can switch Auto Gain off; the other types always compensate, so the button
            // stays in place but is shown locked on.
            DoButtonParameter(
                g,
                row,
                params.DescribedValue(ParamIndex::DistortionAutoGain),
                {
                    .width = k_fx_knob_w,
                    .greyed_out = greyed_out,
                    .on_colour = highlight_col,
                    .locked_state = is_legacy ? Optional<bool> {} : Optional<bool> {true},
                    .override_tooltip =
                        is_legacy
                            ? String {}
                            : "Auto Gain is always on for this type, holding its loudness steady as Drive is increased. It can only be switched off for Legacy types."_s,
                    .label_below = true,
                });
            knob(row, ParamIndex::DistortionGain, true);
            break;
        }

        case EffectType::BitCrush: {
            if (auto const r = DoFxDisplayBox(g.builder, row, f32x2 {k_fx_box_w, k_fx_row_h}))
                DoBitCrushDisplay(g, *r, greyed_out);
            knob(row, ParamIndex::BitCrushBits);
            knob(row, ParamIndex::BitCrushBitRate);
            DoFxFillSpacer(g.builder, row);
            knob(row, ParamIndex::BitCrushOutput);
            break;
        }

        case EffectType::Compressor: {
            auto const type =
                params.DescribedValue(ParamIndex::CompressorType).IntValue<param_values::CompressorType>();
            auto& compressor = static_cast<Compressor&>(fx);

            auto const box = DoFxDynamicsBox(g, row);
            if (box.curve_r) DoCompressorDisplay(g, *box.curve_r, greyed_out);

            // The detectors are level-averaging rather than peak-reading, so the marker is where
            // compression starts to come in, not the exact level at which the meter shows it.
            auto const in_options = DrawPeakMeterOptions {
                .flash_when_clipping = false,
                .show_min_max_markers = true,
                .min_db = -42,
                .max_db = 6,
                .marker_interval_db = 6,
                .marker_db = params.DescribedValue(ParamIndex::CompressorThreshold).ProjectedValue(),
                .marker_col = ToU32(highlight_col),
                .marker_description = "Threshold"_s,
                .low_signal_threshold_db = -60.0f,
            };
            DoFxMeterColumn(
                g,
                {
                    .parent = box.meters_row,
                    .id_extra = 0,
                    .label = "In"_s,
                    .width = k_peak_meter_standard_width,
                    .greyed_out = greyed_out,
                },
                [&](Rect r) { DrawPeakMeter(g.imgui, r, &compressor.input_peak_meter, in_options); },
                [&]() -> MeterTooltipText {
                    return PeakMeterTooltipText(g.builder.arena, compressor.input_peak_meter, in_options);
                });

            // The two compressor types have quite different envelopes, so the same settings won't
            // produce the same reading on both.
            auto const gr_options = DrawGainReductionMeterOptions {
                .gain_reduction_db = compressor.GainReductionDb(),
                .col = ToU32(highlight_col),
                .max_reduction_db = 24.0f,
                .effect_name = "compressor"_s,
            };
            DoFxMeterColumn(
                g,
                {
                    .parent = box.meters_row,
                    .id_extra = 1,
                    .label = "GR"_s,
                    .width = k_gain_reduction_meter_w,
                    .greyed_out = greyed_out,
                },
                [&](Rect r) { DrawGainReductionMeter(g.imgui, r, gr_options); },
                [&]() -> MeterTooltipText {
                    return GainReductionMeterTooltipText(g.builder.arena, gr_options);
                });

            auto const out_options = DrawPeakMeterOptions {
                .flash_when_clipping = false,
                .show_min_max_markers = true,
                .min_db = -42,
                .max_db = 6,
                .marker_interval_db = 6,
                .low_signal_threshold_db = -60.0f,
            };
            DoFxMeterColumn(
                g,
                {
                    .parent = box.meters_row,
                    .id_extra = 2,
                    .label = "Out"_s,
                    .width = k_peak_meter_standard_width,
                    .greyed_out = greyed_out,
                },
                [&](Rect r) { DrawPeakMeter(g.imgui, r, &compressor.output_peak_meter, out_options); },
                [&]() -> MeterTooltipText {
                    return PeakMeterTooltipText(g.builder.arena, compressor.output_peak_meter, out_options);
                });

            DoMenuParameter(g,
                            DoFxMenuCell(g.builder, row),
                            params.DescribedValue(ParamIndex::CompressorType),
                            {.width = FxColumnsWidth(3), .greyed_out = greyed_out});

            knob(row, ParamIndex::CompressorThreshold);
            knob(row, ParamIndex::CompressorRatio);

            // Attack and Release belong to Modern, Auto Gain to Vintage. They share the same two columns
            // so that nothing else moves when switching type.
            switch (type) {
                case param_values::CompressorType::Modern: {
                    knob(row, ParamIndex::CompressorAttack);
                    knob(row, ParamIndex::CompressorRelease);
                    break;
                }
                case param_values::CompressorType::Vintage: {
                    DoFxSpacer(g.builder, row, 1);
                    DoButtonParameter(g,
                                      row,
                                      params.DescribedValue(ParamIndex::CompressorAutoGain),
                                      {
                                          .width = k_fx_knob_w,
                                          .greyed_out = greyed_out,
                                          .on_colour = highlight_col,
                                          .label_below = true,
                                      });
                    break;
                }
                case param_values::CompressorType::Count: PanicIfReached();
            }

            knob(row, ParamIndex::CompressorGain, true);
            break;
        }

        case EffectType::FilterEffect: {
            if (auto const r = DoFxDisplayBox(g.builder, row, f32x2 {k_fx_box_w, k_fx_row_h})) {
                DoEffectFilterGraph(g, *r, greyed_out);
                g.imgui.RegisterNamedRect("effects.filter-graph"_s, g.imgui.ViewportRectToWindowRect(*r));
            }

            DoMenuParameter(g,
                            DoFxMenuCell(g.builder, row),
                            params.DescribedValue(ParamIndex::FilterType),
                            {.width = FxColumnsWidth(3), .greyed_out = greyed_out});
            knob(row, ParamIndex::FilterCutoff);
            auto const resonance_knob = knob(row, ParamIndex::FilterResonance);
            if (auto const r = BoxRect(g.builder, resonance_knob))
                g.imgui.RegisterNamedRect("effects.filter-resonance-knob"_s,
                                          g.imgui.ViewportRectToWindowRect(*r));
            if (engine.processor.filter_effect.IsUsingGainParam(params))
                knob(row, ParamIndex::FilterGain, true);
            break;
        }

        case EffectType::Chorus: {
            if (auto const r = DoFxDisplayBox(g.builder, row, f32x2 {k_fx_box_w, k_fx_row_h}))
                DoChorusDisplay(g, *r, greyed_out);
            auto const rate_knob = knob(row, ParamIndex::ChorusRate);
            auto const depth_knob = knob(row, ParamIndex::ChorusDepth);
            DoKnobJoiningLine(g, rate_knob, depth_knob);
            if (auto const r = DoFxMiniGraphBox(g.builder, row)) DoChorusHighpassGraph(g, *r, greyed_out);
            knob(row, ParamIndex::ChorusHighpass);
            DoFxFillSpacer(g.builder, row);
            knob(row, ParamIndex::ChorusOutput);
            break;
        }

        case EffectType::Reverb: {
            if (auto const r = DoFxDisplayBox(g.builder,
                                              row,
                                              f32x2 {k_fx_box_w, (k_fx_cell_h * 2) + k_fx_controls_gap_y}))
                DoReverbDisplay(g, *r, greyed_out);

            auto const knob_rows = DoBox(g.builder,
                                         row,
                                         {
                                             .gap = {0, k_fx_controls_gap_y},
                                             .direction = Direction::Column,
                                             .cross_align = CrossAlign::Start,
                                         });
            auto const knob_row = [&](u64 id_extra) {
                return DoBox(g.builder,
                             knob_rows,
                             {
                                 .id_extra = id_extra,
                                 .gap = {k_fx_controls_gap_x, 0},
                                 .direction = Direction::Row,
                             });
            };

            // The two rows keep their filter graphs in the same columns, one above the other.
            {
                auto const top_row = knob_row(0);
                knob(top_row, ParamIndex::ReverbDecayTimeMs);
                knob(top_row, ParamIndex::ReverbSize);
                if (auto const r = DoFxMiniGraphBox(g.builder, top_row))
                    DoReverbPreFilterGraph(g, *r, greyed_out);
                knob(top_row, ParamIndex::ReverbPreHighPassCutoff);
                knob(top_row, ParamIndex::ReverbPreLowPassCutoff);
                auto const mod_rate = knob(top_row, ParamIndex::ReverbChorusFrequency);
                auto const mod_depth = knob(top_row, ParamIndex::ReverbChorusAmount);
                DoKnobJoiningLine(g, mod_rate, mod_depth);
            }
            {
                auto const bottom_row = knob_row(1);
                knob(bottom_row, ParamIndex::ReverbDelay);
                DoFxSpacer(g.builder, bottom_row, 1);
                if (auto const r = DoFxMiniGraphBox(g.builder, bottom_row))
                    DoReverbPostShelfGraph(g, *r, greyed_out);
                auto const low_cutoff = knob(bottom_row, ParamIndex::ReverbLowShelfCutoff);
                auto const low_gain = knob(bottom_row, ParamIndex::ReverbLowShelfGain);
                DoKnobJoiningLine(g, low_cutoff, low_gain);
                auto const high_cutoff = knob(bottom_row, ParamIndex::ReverbHighShelfCutoff);
                auto const high_gain = knob(bottom_row, ParamIndex::ReverbHighShelfGain);
                DoKnobJoiningLine(g, high_cutoff, high_gain);
            }
            break;
        }

        case EffectType::Phaser: {
            if (auto const r = DoFxDisplayBox(g.builder, row, f32x2 {k_fx_box_w, k_fx_row_h}))
                DoPhaserDisplay(g, *r, greyed_out);

            u8 previous_group = 0;
            Box previous_knob {};
            for (auto const param_index : k_phaser_params) {
                auto const group = k_param_descriptors[ToInt(param_index)].grouping_within_module;
                auto const this_knob = knob(row, param_index);
                if (group != 0 && group == previous_group) DoKnobJoiningLine(g, previous_knob, this_knob);
                previous_knob = this_knob;
                previous_group = group;
            }
            break;
        }

        case EffectType::Delay: {
            auto const box = DoFxDockedDisplayColumn(g.builder, row);
            if (auto const r = DoFxDisplayBox(g.builder, box, f32x2 {k_fill, k_fx_docked_display_h}))
                DoDelayDisplay(g, *r, greyed_out);
            DoMenuParameter(g,
                            box,
                            params.DescribedValue(ParamIndex::DelayMode),
                            {.width = k_fx_box_w, .greyed_out = greyed_out, .label = false});

            DoButtonParameter(g,
                              row,
                              params.DescribedValue(ParamIndex::DelayTimeSyncSwitch),
                              {
                                  .width = k_fx_knob_w,
                                  .greyed_out = greyed_out,
                                  .on_colour = highlight_col,
                                  .override_label = "Sync"_s,
                                  .label_below = true,
                              });

            if (params.BoolValue(ParamIndex::DelayTimeSyncSwitch)) {
                // The two menus stack so they take the same two columns as the two time knobs.
                auto const menus = DoBox(g.builder,
                                         row,
                                         {
                                             .size = {FxColumnsWidth(2), k_hug},
                                             .gap = 2,
                                             .direction = Direction::Column,
                                         });
                struct SyncedTime {
                    ParamIndex index;
                    String channel;
                };
                for (auto const& synced_time : Array {
                         SyncedTime {ParamIndex::DelayTimeSyncedL, "L"_s},
                         SyncedTime {ParamIndex::DelayTimeSyncedR, "R"_s},
                     }) {
                    auto const line = DoBox(g.builder,
                                            menus,
                                            {
                                                .id_extra = (u64)synced_time.index,
                                                .size = {k_fill, k_hug},
                                                .gap = 5,
                                                .direction = Direction::Row,
                                            });
                    DoBox(g.builder,
                          line,
                          {
                              .text = synced_time.channel,
                              .text_colour = greyed_out ? k_glass_text_dimmed_col : k_glass_text_col,
                              .text_justify = TextJustification::CentredLeft,
                              .size = {8, k_font_body_size},
                          });
                    DoMenuParameter(g,
                                    line,
                                    params.DescribedValue(synced_time.index),
                                    {.width = k_fill, .greyed_out = greyed_out, .label = false});
                }
            } else {
                auto const left_knob = knob(row, ParamIndex::DelayTimeLMs);
                auto const right_knob = knob(row, ParamIndex::DelayTimeRMs);
                DoKnobJoiningLine(g, left_knob, right_knob);
            }

            knob(row, ParamIndex::DelayFeedback);
            if (auto const r = DoFxMiniGraphBox(g.builder, row)) DoDelayFilterGraph(g, *r, greyed_out);
            auto const cutoff_knob = knob(row, ParamIndex::DelayFilterCutoffSemitones);
            auto const spread_knob = knob(row, ParamIndex::DelayFilterSpread);
            DoKnobJoiningLine(g, cutoff_knob, spread_knob);
            break;
        }

        case EffectType::ConvolutionReverb: {
            DoImpulseResponseSelector(g, frame_context, row, greyed_out);
            if (auto const r = DoFxMiniGraphBox(g.builder, row))
                DoConvolutionReverbHighpassGraph(g, *r, greyed_out);
            knob(row, ParamIndex::ConvolutionReverbHighpass);
            DoFxFillSpacer(g.builder, row);
            knob(row, ParamIndex::ConvolutionReverbOutput);
            break;
        }

        case EffectType::Eq: {
            if (auto const r =
                    DoFxDisplayBox(g.builder,
                                   row,
                                   f32x2 {FxColumnsWidth(6), (k_fx_cell_h * 3) + (k_fx_controls_gap_y * 2)}))
                DoEffectEqGraph(g, *r, greyed_out);

            auto const bands_container = DoBox(g.builder,
                                               row,
                                               {
                                                   .gap = {0, k_fx_controls_gap_y},
                                                   .direction = Direction::Column,
                                               });

            constexpr Array<Array<ParamIndex, 4>, k_num_eq_bands> k_band_params {{
                {ParamIndex::EqType1, ParamIndex::EqFreq1, ParamIndex::EqResonance1, ParamIndex::EqGain1},
                {ParamIndex::EqType2, ParamIndex::EqFreq2, ParamIndex::EqResonance2, ParamIndex::EqGain2},
                {ParamIndex::EqType3, ParamIndex::EqFreq3, ParamIndex::EqResonance3, ParamIndex::EqGain3},
            }};

            for (auto const band_index : Range(k_num_eq_bands)) {
                auto const& band_params = k_band_params[band_index];
                auto const band_number = (u8)(band_index + 1);

                auto const band_row = DoBox(g.builder,
                                            bands_container,
                                            {
                                                .id_extra = band_number,
                                                .gap = {k_fx_controls_gap_x, 0},
                                                .direction = Direction::Row,
                                            });

                // The menu sits level with the knobs rather than with the knobs and their labels.
                auto const label_and_menu = DoBox(g.builder,
                                                  band_row,
                                                  {
                                                      .size = {FxColumnsWidth(3), k_fx_cell_h},
                                                      .padding = {.t = 3.2f},
                                                      .gap = 5,
                                                      .direction = Direction::Row,
                                                      .cross_align = CrossAlign::Start,
                                                  });

                DoBox(g.builder,
                      label_and_menu,
                      {
                          .text = Format(g.scratch_arena, "{}", band_number),
                          .text_colour = greyed_out ? k_glass_text_dimmed_col : k_glass_text_col,
                          .text_justify = TextJustification::CentredLeft,
                          .size = {8, k_mid_button_height},
                      });

                DoMenuParameter(g,
                                label_and_menu,
                                params.DescribedValue(band_params[0]),
                                {
                                    .width = k_fill,
                                    .greyed_out = greyed_out,
                                    .label = false,
                                });

                knob(band_row, band_params[1]);
                knob(band_row, band_params[2]);

                auto const eq_type = params.DescribedValue(band_params[0]).IntValue<param_values::EqType>();
                DoKnobParameter(g,
                                band_row,
                                params.DescribedValue(band_params[3]),
                                {
                                    .width = k_fx_knob_w,
                                    .knob_highlight_col = highlight_col,
                                    .greyed_out = greyed_out || !param_values::EqTypeUsesGain(eq_type),
                                    .bidirectional = true,
                                });
            }
            break;
        }

        case EffectType::Limiter: {
            auto& limiter = static_cast<Limiter&>(fx);
            auto const ceiling_db = params.DescribedValue(ParamIndex::LimiterCeiling).ProjectedValue();
            auto const gain_db = params.DescribedValue(ParamIndex::LimiterGain).ProjectedValue();

            auto const box = DoFxDynamicsBox(g, row);
            if (box.curve_r) DoLimiterDisplay(g, *box.curve_r, greyed_out);

            // The input level at which limiting starts: whatever the Gain param pushes up to the ceiling.
            auto const in_options = DrawPeakMeterOptions {
                .flash_when_clipping = false,
                .show_min_max_markers = true,
                .min_db = -42,
                .max_db = 6,
                .marker_interval_db = 6,
                .marker_db = ceiling_db - gain_db,
                .marker_col = ToU32(highlight_col),
                .marker_description = "Limiting starts at"_s,
                .low_signal_threshold_db = -60.0f,
            };
            DoFxMeterColumn(
                g,
                {
                    .parent = box.meters_row,
                    .id_extra = 0,
                    .label = "In"_s,
                    .width = k_peak_meter_standard_width,
                    .greyed_out = greyed_out,
                },
                [&](Rect r) { DrawPeakMeter(g.imgui, r, &limiter.limiter_dsp.input_peak_meter, in_options); },
                [&]() -> MeterTooltipText {
                    return PeakMeterTooltipText(g.builder.arena,
                                                limiter.limiter_dsp.input_peak_meter,
                                                in_options);
                });

            auto const gr_options = DrawGainReductionMeterOptions {
                .gain_reduction_db = limiter.limiter_dsp.GainReductionDb(),
                .col = ToU32(highlight_col),
                .effect_name = "limiter"_s,
            };
            DoFxMeterColumn(
                g,
                {
                    .parent = box.meters_row,
                    .id_extra = 1,
                    .label = "GR"_s,
                    .width = k_gain_reduction_meter_w,
                    .greyed_out = greyed_out,
                },
                [&](Rect r) { DrawGainReductionMeter(g.imgui, r, gr_options); },
                [&]() -> MeterTooltipText {
                    return GainReductionMeterTooltipText(g.builder.arena, gr_options);
                });

            auto const out_options = DrawPeakMeterOptions {
                .flash_when_clipping = false,
                .show_min_max_markers = true,
                .min_db = -42,
                .max_db = 6,
                .marker_interval_db = 6,
                .marker_db = ceiling_db,
                .marker_col = ToU32(highlight_col),
                .marker_description = "Ceiling"_s,
                .low_signal_threshold_db = -50.0f,
            };
            DoFxMeterColumn(
                g,
                {
                    .parent = box.meters_row,
                    .id_extra = 2,
                    .label = "Out"_s,
                    .width = k_peak_meter_standard_width,
                    .greyed_out = greyed_out,
                },
                [&](Rect r) {
                    DrawPeakMeter(g.imgui, r, &limiter.limiter_dsp.output_peak_meter, out_options);
                },
                [&]() -> MeterTooltipText {
                    return PeakMeterTooltipText(g.builder.arena,
                                                limiter.limiter_dsp.output_peak_meter,
                                                out_options);
                });

            knob(row, ParamIndex::LimiterGain, true);
            knob(row, ParamIndex::LimiterCeiling);
            break;
        }

        case EffectType::Count: PanicIfReached(); break;
    }
}

static constexpr Col k_rack_divider_col {.c = Col::White, .alpha = 35};

// The rack viewport reserves right-hand padding for the scrollbar, so box rects stop short of the panel's
// right edge. This widens a rect to span that padding when no scrollbar is using it.
static Rect FxRectSpanningRackWidth(imgui::Viewport const& viewport, Rect window_r) {
    // Scrollbars are drawn before the viewport contents, so anything spanning a visible one would paint
    // over its track.
    window_r.w =
        (viewport.has_scrollbar.y ? viewport.bounds.Right() : viewport.unpadded_bounds.Right()) - window_r.x;
    return window_r;
}

static void PushFxClipSpanningRackWidth(GuiState& g) {
    auto const& viewport = *g.imgui.curr_viewport;
    auto clip = viewport.clipping_rect;
    clip.w = viewport.unpadded_bounds.Right() - clip.x;
    g.imgui.draw_list->PushClipRect(clip);
}

static void DrawFxDividerLine(GuiState& g, Rect window_r, u32 colour, Edges edge) {
    PushFxClipSpanningRackWidth(g);
    DEFER { g.imgui.draw_list->PopClipRect(); };
    g.imgui.draw_list->AddBorderEdges(FxRectSpanningRackWidth(*g.imgui.curr_viewport, window_r),
                                      colour,
                                      edge);
}

struct EffectHeading {
    Box box;
    imgui::Id drag_id;
    bool cursor_over_name;
};

// A bar across the top of an effect: grip, bypass, name and remove. The whole bar is the handle for dragging
// the effect up and down the chain, and clicking the name opens the effect's menu.
static EffectHeading DoEffectHeading(GuiState& g, Effect& fx, Box parent, bool at_rack_top, bool bypassed) {
    auto const cols = FxColoursForType(fx.type);
    auto const drag_id = g.imgui.MakeId(SourceLocationHash() + ToInt(fx.type));

    auto const heading_btn = DoBox(g.builder,
                                   parent,
                                   {
                                       .id_extra = ToInt(fx.type),
                                       .size = {k_fill, k_fx_heading_h},
                                       .padding {.l = 7, .r = 4},
                                       .gap = 6,
                                       .direction = Direction::Row,
                                   });

    bool clicked = false;
    if (auto const r = BoxRect(g.builder, heading_btn)) {
        auto const window_r = g.imgui.ViewportRectToWindowRect(*r);

        // The bar's own behaviours are registered before the buttons inside it, so that those buttons take
        // the cursor where they overlap it.
        clicked = g.imgui.ButtonBehaviour(window_r, drag_id, {}) && !g.dragging_fx_unit;
        Tooltip(g,
                drag_id,
                window_r,
                {
                    .tooltip = FunctionRef<String()> {[&]() -> String {
                        return Format(g.scratch_arena,
                                      "Drag to move this effect up or down the chain.\n\n{}"_s,
                                      k_effect_info[ToInt(fx.type)].description);
                    }},
                    .tooltip_footer = "Click the name, or right-click, for presets, copy, paste and reset."_s,
                });
        DoEffectRightClickMenu(g, drag_id, window_r, fx.type, false);

        PushFxClipSpanningRackWidth(g);
        DEFER { g.imgui.draw_list->PopClipRect(); };
        g.imgui.draw_list->AddRectFilled(FxRectSpanningRackWidth(*g.imgui.curr_viewport, window_r),
                                         ToU32(Col {.c = Col::White, .alpha = bypassed ? (u8)9 : (u8)15}),
                                         WwToPixels(k_panel_rounding),
                                         at_rack_top ? Corners {0b1100} : Corners {0});
    }

    if (auto const r = BoxRect(g.builder,
                               DoBox(g.builder,
                                     heading_btn,
                                     {
                                         .size = k_fx_grip_size,
                                     })))
        DrawFxGrip(*g.imgui.draw_list, g.imgui.ViewportRectToWindowRect(*r));

    {
        bool const is_on = !bypassed;
        auto const bypass_btn = DoBox(
            g.builder,
            heading_btn,
            {
                .text = String {ICON_FA_POWER_OFF},
                .font = FontType::Icons,
                .font_size = k_font_icons_size * 0.85f,
                .text_colour =
                    ColSet {
                        .base = is_on ? cols.highlight : k_glass_icon_col,
                        .hot = k_glass_text_hot_col,
                    },
                .text_justify = TextJustification::Centred,
                .size = {17, k_fx_heading_h},
                .button = true,
                .tooltip =
                    is_on
                        ? "Bypass this effect, letting the sound pass straight through while it stays in the rack. Useful for hearing exactly what it's contributing.\n\nA bypassed effect is skipped by the audio engine entirely, so it costs no CPU."_s
                        : "Un-bypass this effect so it processes the sound again."_s,
            });
        if (bypass_btn.button_fired)
            SetParameterValue(g.engine.processor,
                              k_effect_info[ToInt(fx.type)].on_param_index,
                              is_on ? 0.0f : 1.0f,
                              {});
    }

    auto const name_box = DoBox(g.builder,
                                heading_btn,
                                {
                                    .size = {k_hug, k_fx_heading_h},
                                    .gap = 4,
                                    .direction = Direction::Row,
                                    .cross_align = CrossAlign::Middle,
                                });
    bool cursor_over_name = false;
    if (auto const r = BoxRect(g.builder, name_box)) {
        auto const name_r = g.imgui.ViewportRectToWindowRect(*r);
        // The bar is a single hot item, so the name needs tracking for it to redraw as the cursor moves
        // onto it from elsewhere on the bar.
        g.imgui.RegisterRectForMouseTracking(name_r);
        cursor_over_name = name_r.Contains(GuiIo().in.cursor_pos);
        if (clicked && name_r.Contains(GuiIo().in.Mouse(MouseButton::Left).last_press.point))
            g.imgui.OpenPopupMenu(EffectMenuPopupId(g, fx.type), drag_id);
    }
    auto const name_col = cursor_over_name && g.imgui.IsHotOrActive(drag_id, MouseButton::Left)
                              ? k_glass_text_hot_col
                              : (bypassed ? k_glass_text_dimmed_col : k_glass_text_col);
    DoBox(g.builder,
          name_box,
          {
              .text = EffectRackHeadingName(fx.type),
              .text_colour = name_col,
              .text_justify = TextJustification::CentredLeft,
              .size = {k_hug, k_fx_heading_h},
          });
    DoBox(g.builder,
          name_box,
          {
              .text = ICON_FA_CARET_DOWN,
              .font = FontType::Icons,
              .font_size = k_font_icons_size * 0.6f,
              .text_colour = name_col,
          });

    DoBox(g.builder,
          heading_btn,
          {
              .size = {k_fill, 1},
          });

    {
        auto const close_btn = DoBox(
            g.builder,
            heading_btn,
            {
                .text = String {ICON_FA_XMARK},
                .font = FontType::Icons,
                .font_size = k_font_icons_size * 0.85f,
                .text_colour =
                    ColSet {
                        .base = k_glass_icon_col,
                        .hot = k_glass_text_hot_col,
                    },
                .text_justify = TextJustification::Centred,
                .size = {19, k_fx_heading_h},
                .button = true,
                .tooltip =
                    "Remove this effect from the rack. You can add it back from the switchboard on the left whenever you want it again."_s,
            });
        if (close_btn.button_fired) {
            BeginUndoableStep(g.engine, "Remove FX"_s);
            DEFER { EndUndoableStep(g.engine); };
            SetParameterValue(g.engine.processor, k_effect_info[ToInt(fx.type)].on_param_index, 0, {});
            g.engine.fx_visible.SetToValue(ToInt(fx.type), false);
        }
    }

    return {.box = heading_btn, .drag_id = drag_id, .cursor_over_name = cursor_over_name};
}

// Effect sections: heading bar above the effect's controls, with its Mix knob in a pane on the right.
static BoundedArray<EffectSectionInfo, k_num_effect_types>
DoEffectSections(GuiState& g, GuiFrameContext const& frame_context, Box root, EffectsArray& ordered_effects) {
    auto& params = g.engine.processor.main_params;
    auto& dragging_fx_unit = g.dragging_fx_unit;
    BoundedArray<EffectSectionInfo, k_num_effect_types> effect_sections;

    for (auto fx : ordered_effects) {
        if (!g.engine.fx_visible.Get(ToInt(fx->type))) continue;

        g.imgui.PushId((u64)fx->type);
        DEFER { g.imgui.PopId(); };

        bool const is_being_dragged = dragging_fx_unit && dragging_fx_unit->fx == fx;

        auto const highlight_col = FxColoursForType(fx->type).highlight;

        auto const section = DoBox(g.builder,
                                   root,
                                   {
                                       .size = {k_fill, k_hug},
                                       .direction = Direction::Column,
                                   });

        // The first heading sits in the rack panel's rounded corners when unscrolled.
        bool const at_rack_top = effect_sections.size == 0 && g.imgui.curr_viewport->scroll_offset.y == 0;

        bool const bypassed = !EffectIsOn(params, fx);

        auto const heading = DoEffectHeading(g, *fx, section, at_rack_top, bypassed);
        if (effect_sections.size == 1)
            if (auto const r = BoxRect(g.builder, heading.box))
                g.imgui.RegisterNamedRect("effects.second-heading"_s, g.imgui.ViewportRectToWindowRect(*r));

        if (!is_being_dragged) {
            // Dragging needs some movement to start, so that a click can open the menu.
            auto const press_delta =
                GuiIo().in.cursor_pos - GuiIo().in.Mouse(MouseButton::Left).last_press.point;
            if (g.imgui.IsActive(heading.drag_id, MouseButton::Left) &&
                Sqrt((press_delta.x * press_delta.x) + (press_delta.y * press_delta.y)) > WwToPixels(4.0f)) {
                dragging_fx_unit =
                    DraggingFX {heading.drag_id, fx, FindSlotInEffects(ordered_effects, fx), {}};
                GuiIo().out.IncreaseUpdateInterval(GuiFrameOutput::UpdateInterval::ImmediatelyUpdate);
            }
            if (g.imgui.IsHotOrActive(heading.drag_id, MouseButton::Left) && !heading.cursor_over_name)
                GuiIo().out.wants.cursor_type = CursorType::AllArrows;
        }

        auto const body = DoBox(g.builder,
                                section,
                                {
                                    .size = {k_fill, k_hug},
                                    .direction = Direction::Row,
                                });

        auto const controls_pane = DoBox(g.builder,
                                         body,
                                         {
                                             .size = {k_fill, k_hug},
                                             .padding = {.l = 18, .tb = 10},
                                             .direction = Direction::Row,
                                         });

        auto const mix_pane = DoBox(g.builder,
                                    body,
                                    {
                                        .size = {k_hug, k_fill},
                                        .padding = {.l = 13, .r = 7},
                                        .gap = 7,
                                        .direction = Direction::Row,
                                        .align = Align::Middle,
                                        .border = k_rack_divider_col,
                                        .border_edges = 0b0001,
                                    });

        DoEffectParams(g, frame_context, *fx, controls_pane, highlight_col, bypassed);
        if (effect_sections.size == 0)
            if (auto const r = BoxRect(g.builder, mix_pane))
                g.imgui.RegisterNamedRect("effects.first-common-controls"_s,
                                          g.imgui.ViewportRectToWindowRect(*r));

        DoKnobParameter(g,
                        mix_pane,
                        params.DescribedValue(k_effect_info[ToInt(fx->type)].mix_param_index),
                        {.width = k_fx_knob_w, .knob_highlight_col = highlight_col, .greyed_out = bypassed});

        // Mid-chain, so a hot reading isn't in itself a problem.
        auto const peak_meter_options = DrawPeakMeterOptions {
            .flash_when_clipping = false,
            .show_min_max_markers = true,
            .min_db = -60,
            .max_db = 12,
            .show_warning_zones = false,
        };
        auto const peak_meter_box = DoBox(
            g.builder,
            mix_pane,
            {
                .size = {k_peak_meter_standard_width, k_fx_cell_h},
                .tooltip = FunctionRef<String()> {[&]() -> String {
                    return Format(
                        g.builder.arena,
                        "Level of the sound as it leaves this effect, on its way to the next one in the chain.\n\n{}",
                        PeakMeterTooltipText(g.builder.arena, fx->peak_meter, peak_meter_options).tooltip);
                }},
                .value_popup = FunctionRef<String()> {[&]() -> String {
                    return PeakMeterTooltipText(g.builder.arena, fx->peak_meter, peak_meter_options)
                        .value_popup;
                }},
            });
        if (auto const r = BoxRect(g.builder, peak_meter_box))
            DrawPeakMeter(g.imgui, g.imgui.ViewportRectToWindowRect(*r), &fx->peak_meter, peak_meter_options);

        if (auto const r = BoxRect(g.builder, section)) {
            auto const window_r = g.imgui.ViewportRectToWindowRect(*r);

            if (RequestedEffectScreenshot() == fx->type)
                g.imgui.RegisterNamedRect("effects.screenshot-section"_s, window_r);

            // Jump requested from the switchboard. The request is only cleared once we've actually
            // scrolled, because on the frame an effect is added to the rack it has no section yet.
            if (g.fx_scroll_to && g.fx_scroll_to->type == fx->type) {
                auto& viewport = *g.imgui.curr_viewport;

                // Move as little as possible: nothing if the section already fits on screen, otherwise
                // just enough to bring the nearest edge into view.
                auto const scroll_delta = ({
                    f32 d = 0;
                    if (window_r.y < viewport.visible_bounds.y || window_r.h > viewport.visible_bounds.h)
                        d = window_r.y - viewport.visible_bounds.y;
                    else if (window_r.Bottom() > viewport.visible_bounds.Bottom())
                        d = window_r.Bottom() - viewport.visible_bounds.Bottom();
                    d;
                });

                // No upper clamp: scroll_max is derived from the previous frame's content height, which
                // doesn't yet include a just-added section, so it'd cap the jump short. The viewport clamps
                // the offset itself next frame, when it knows the real height.
                if (scroll_delta != 0)
                    imgui::Context::SetYScroll(&viewport, Max(0.0f, viewport.scroll_offset.y + scroll_delta));
                if (g.fx_scroll_to->flash) g.imgui.StartAnimation(heading.drag_id, 1.0f, 0.6f, true);
                g.fx_scroll_to.Clear();
            }

            // Brief flash so you can see where the jump landed.
            // The animation system's ease-out decays as (1-t)^2, which is nearly invisible for the second
            // half of its duration. Sqrt undoes that to a linear fade, and the clamped scale holds it at
            // full for the first ~150ms so the eye can land on it before it starts fading.
            auto const flash = Min(1.0f, Sqrt(g.imgui.GetAnimatedValue(heading.drag_id, 0.0f)) * 1.3f);
            if (flash > 0.001f) {
                auto const flash_col = Col {.c = Col::White, .alpha = (u8)(flash * 30.0f)};
                g.imgui.draw_list->AddRectFilled(window_r, ToU32(flash_col));
                GuiIo().out.IncreaseUpdateInterval(GuiFrameOutput::UpdateInterval::Animate);
            }
        }

        Append(effect_sections, EffectSectionInfo {fx, section});
    }

    return effect_sections;
}

// Drag-and-drop for both effect unit reordering and switchboard reordering.
static void DoEffectDragAndDrop(GuiState& g,
                                Span<EffectSectionInfo const> effect_sections,
                                EffectsArray& ordered_effects) {
    if (!g.builder.IsInputAndRenderPass()) return;
    auto& engine = g.engine;

    // Effect unit drag (heading drag to reorder sections)
    if (g.dragging_fx_unit && g.imgui.IsViewportHovered(g.imgui.curr_viewport)) {
        // Find closest section boundary

        EffectSectionInfo zeroth_section {};

        EffectSectionInfo const* closest_section = nullptr;
        {
            f32 const rel_y_pos = g.imgui.WindowPosToViewportPos(GuiIo().in.cursor_pos).y;

            f32 distance = FLT_MAX;

            // Use the top of the first visible effect section as the zeroth boundary
            if (effect_sections.size) {
                if (auto const r = BoxRect(g.builder, effect_sections[0].container)) {
                    distance = Abs(r->y - rel_y_pos);
                    zeroth_section = {
                        .fx = effect_sections[0].fx,
                        .container = effect_sections[0].container,
                    };
                    closest_section = &zeroth_section;
                }
            }

            for (auto const& section : effect_sections) {
                if (auto const r = BoxRect(g.builder, section.container)) {
                    if (f32 const d = Abs(r->Bottom() - rel_y_pos); d < distance) {
                        distance = d;
                        closest_section = &section;
                    }
                }
            }
        }

        ASSERT(closest_section);

        auto const closest_slot = ({
            usize dest = 0;
            auto const source = FindSlotInEffects(ordered_effects, g.dragging_fx_unit->fx);
            dest = FindSlotInEffects(ordered_effects, closest_section->fx);
            if (dest < source && closest_section != &zeroth_section) ++dest;
            dest;
        });

        // Highlight closest section boundary
        if (auto const r = BoxRect(g.builder, closest_section->container)) {
            auto const window_r = g.imgui.ViewportRectToWindowRect(*r);
            // Zeroth section: highlight top edge (above first section); others: highlight bottom edge
            Edges const edge = (closest_section == &zeroth_section) ? Edges {0b1000} : Edges {0b0010};
            DrawFxDividerLine(g, window_r, ToU32({.c = Col::Highlight200}), edge);
        }

        if (g.dragging_fx_unit->drop_slot != closest_slot)
            GuiIo().out.IncreaseUpdateInterval(GuiFrameOutput::UpdateInterval::ImmediatelyUpdate);
        g.dragging_fx_unit->drop_slot = closest_slot;
    }

    // Floating heading during drag
    if (g.dragging_fx_unit) {
        GuiIo().out.wants.cursor_type = CursorType::AllArrows;

        auto const drag_cols = FxColoursForType(g.dragging_fx_unit->fx->type);
        auto const text = EffectRackHeadingName(g.dragging_fx_unit->fx->type);

        auto const cursor_pos = GuiIo().in.cursor_pos;
        auto const heading_h = WwToPixels(k_fx_heading_h);
        auto const pad_lr = WwToPixels(k_fx_heading_text_pad_lr);
        auto const text_w = g.fonts.CalcTextSize(text, {}).x;
        auto const rounding = WwToPixels(k_corner_rounding);

        auto const floating_r = Rect {
            .x = cursor_pos.x + heading_h,
            .y = cursor_pos.y,
            .w = text_w + (pad_lr * 2),
            .h = heading_h,
        };

        g.imgui.draw_list->AddRectFilled(floating_r,
                                         ChangeBrightness(ToU32(drag_cols.highlight), 0.6f),
                                         rounding);
        g.imgui.draw_list->AddTextInRect(floating_r,
                                         ToU32(k_glass_text_col),
                                         text,
                                         {.justification = TextJustification::Centred});

        // Auto-scroll
        {
            auto const space_around_cursor = 100.0f;
            Rect spacer_r;
            spacer_r.pos = GuiIo().in.cursor_pos;
            spacer_r.y -= space_around_cursor / 2;
            spacer_r.w = 1;
            spacer_r.h = space_around_cursor;

            auto wnd = g.imgui.curr_viewport;
            if (!Rect::DoRectsIntersect(spacer_r, wnd->clipping_rect.ReducedVertically(spacer_r.h))) {
                bool const going_up = GuiIo().in.cursor_pos.y < wnd->clipping_rect.CentreY();
                auto const d = WwToPixels(210.0f) * GuiIo().in.delta_time;
                GuiIo().out.IncreaseUpdateInterval(GuiFrameOutput::UpdateInterval::Animate);
                g.imgui.SetYScroll(
                    wnd,
                    Clamp(wnd->scroll_offset.y + (going_up ? -d : d), 0.0f, wnd->scroll_max.y));
            }
        }
    }

    // Handle release for both drag types
    bool effects_order_changed = false;

    if (g.dragging_fx_unit && g.imgui.WasJustDeactivated(g.dragging_fx_unit->id, MouseButton::Left)) {
        MoveEffectToNewSlot(ordered_effects, g.dragging_fx_unit->fx, g.dragging_fx_unit->drop_slot);
        effects_order_changed = true;
        g.dragging_fx_unit.Clear();
    }

    if (g.dragging_fx_switch && g.imgui.WasJustDeactivated(g.dragging_fx_switch->id, MouseButton::Left)) {
        MoveEffectToNewSlot(ordered_effects, g.dragging_fx_switch->fx, g.dragging_fx_switch->drop_slot);
        effects_order_changed = true;
        g.dragging_fx_switch.Clear();
    }

    if (effects_order_changed) {
        engine.processor.desired_effects_order.Store(EncodeEffectsArray(ordered_effects),
                                                     StoreMemoryOrder::Release);
        engine.processor.inbox_flags.FetchOr(audio_thread_inbox::FxOrderChanged, RmwMemoryOrder::Release);
        engine.processor.host.request_process(&engine.processor.host);
        RecordUndoableStep(engine, "FX order");
    }
}

static void DoEffects(GuiState& g, GuiFrameContext const& frame_context, Box strip_parent) {
    DoBoxViewport(g.builder,
                  {
                      .run =
                          [&](GuiBuilder&) {
                              auto ordered_effects = DecodeEffectsArray(
                                  g.engine.processor.desired_effects_order.Load(LoadMemoryOrder::Relaxed),
                                  g.engine.processor.effects_ordered_by_type);

                              auto const effects_col = DoBox(g.builder,
                                                             {
                                                                 .size = {k_fill, k_hug},
                                                                 .direction = Direction::Column,
                                                             });

                              // Registered before the effect sections so each effect's own menu takes
                              // precedence; this only fires on the empty space of the rack.
                              if (g.builder.IsInputAndRenderPass())
                                  TryOpenFxRackContextMenu(g,
                                                           g.imgui.curr_viewport->visible_bounds,
                                                           SourceLocationHash(),
                                                           false);

                              auto const effect_sections =
                                  DoEffectSections(g, frame_context, effects_col, ordered_effects);
                              DoEffectDragAndDrop(g, effect_sections, ordered_effects);

                              if (g.builder.IsInputAndRenderPass()) {
                                  auto const& viewport = *g.imgui.curr_viewport;
                                  GuiState::FxRackView view {.scrolls = viewport.scroll_max.y > 0};
                                  for (auto const& section : effect_sections) {
                                      auto const r = BoxRect(g.builder, section.container);
                                      if (!r) continue;
                                      auto const window_r = g.imgui.ViewportRectToWindowRect(*r);
                                      auto const visible_h =
                                          Min(window_r.Bottom(), viewport.visible_bounds.Bottom()) -
                                          Max(window_r.y, viewport.visible_bounds.y);
                                      if (visible_h >= window_r.h / 2)
                                          view.effects_on_screen.Set(ToInt(section.fx->type));
                                  }
                                  if (view != g.fx_rack_view) {
                                      g.fx_rack_view = view;
                                      GuiIo().out.IncreaseUpdateInterval(
                                          GuiFrameOutput::UpdateInterval::ImmediatelyUpdate);
                                  }
                              }

                              // Add gap at bottom so you can see the last border.
                              DoBox(g.builder,
                                    effects_col,
                                    {
                                        .size = {1, 9},
                                    });
                          },
                      .bounds = strip_parent,
                      .imgui_id = SourceLocationHash(),
                      .viewport_config =
                          {
                              .draw_scrollbars = DrawGlassScrollbars,
                              .padding = {.r = k_scrollbar_width},
                              .scrollbar_padding = k_scrollbar_rhs_space,
                              .scroll_button_size = k_scroll_button_size,
                              .scrollbar_visibility = {imgui::ViewportScrollbarVisibility::Never,
                                                       imgui::ViewportScrollbarVisibility::Auto},
                              .scrollbar_inside_padding = true,
                          },
                      .debug_name = "EffectsStrip",
                  });
}

void MidPanelEffectsContent(GuiBuilder& builder,
                            GuiState& g,
                            GuiFrameContext const& frame_context,
                            Box parent,
                            Box tab_extra_buttons_box) {
    PrepareRackForEffectScreenshot(g);

    // Add randomise button to heading.
    {
        auto const rand_btn = DoMidPanelIconButton(
            builder,
            tab_extra_buttons_box,
            {.icon = MidPanelIcon::Shuffle,
             .tooltip =
                 "Roll the dice on the rack: each effect is randomly put in or taken out, and the chain is shuffled into a new order. A quick way to land on combinations you'd never have reached for, and you can undo if a roll doesn't work out."_s});

        if (auto const r = BoxRect(builder, rand_btn))
            g.imgui.RegisterNamedRect("effects.randomise-button"_s, g.imgui.ViewportRectToWindowRect(*r));

        if (rand_btn.button_fired) {
            BeginUndoableStep(g.engine, "Randomise effects"_s);
            DEFER { EndUndoableStep(g.engine); };
            for (auto const fx : g.engine.processor.effects_ordered_by_type) {
                bool const on = RandomIntInRange<u32>(g.engine.random_seed, 0, 1) != 0;
                g.engine.fx_visible.SetToValue(ToInt(fx->type), on);
                SetParameterValue(g.engine.processor,
                                  k_effect_info[ToInt(fx->type)].on_param_index,
                                  on ? 1.0f : 0.0f,
                                  {});
            }

            auto ordered_effects =
                DecodeEffectsArray(g.engine.processor.desired_effects_order.Load(LoadMemoryOrder::Relaxed),
                                   g.engine.processor.effects_ordered_by_type);
            Shuffle(ordered_effects, g.engine.random_seed);
            g.engine.processor.desired_effects_order.Store(EncodeEffectsArray(ordered_effects),
                                                           StoreMemoryOrder::Relaxed);
        }
    }

    // Add bypass-all and remove-all buttons to heading.
    {
        auto const& params = g.engine.processor.main_params;
        bool any_visible = false;
        bool any_on = false;
        for (auto const fx : g.engine.processor.effects_ordered_by_type) {
            if (!g.engine.fx_visible.Get(ToInt(fx->type))) continue;
            any_visible = true;
            if (EffectIsOn(params, fx)) {
                any_on = true;
                break;
            }
        }

        auto const power_tooltip = ({
            String t;
            if (!any_visible)
                t = "Bypass every effect in the rack at once. The rack is empty at the moment, so there's nothing to bypass."_s;
            else if (any_on)
                t = "Bypass every effect in the rack at once, for a quick A/B against the dry sound of your layers. Click again to bring them all back."_s;
            else
                t = "Switch every effect in the rack back on, so the whole chain processes the sound again."_s;
            t;
        });

        auto const power_btn = DoMidPanelIconButton(builder,
                                                    tab_extra_buttons_box,
                                                    {.icon = MidPanelIcon::Power,
                                                     .tooltip = power_tooltip,
                                                     .greyed_out = !any_visible,
                                                     .is_on = any_on});

        if (power_btn.button_fired && any_visible) {
            BeginUndoableStep(g.engine, "Bypass all effects"_s);
            DEFER { EndUndoableStep(g.engine); };
            f32 const new_value = any_on ? 0.0f : 1.0f;
            for (auto const fx : g.engine.processor.effects_ordered_by_type) {
                if (!g.engine.fx_visible.Get(ToInt(fx->type))) continue;
                SetParameterValue(g.engine.processor,
                                  k_effect_info[ToInt(fx->type)].on_param_index,
                                  new_value,
                                  {});
            }
        }

        auto const remove_btn = DoMidPanelIconButton(builder,
                                                     tab_extra_buttons_box,
                                                     {.icon = MidPanelIcon::Unload,
                                                      .tooltip = "Remove all effects from the rack.",
                                                      .greyed_out = !any_visible});

        if (auto const r = BoxRect(builder, remove_btn))
            g.imgui.RegisterNamedRect("effects.remove-all-button"_s, g.imgui.ViewportRectToWindowRect(*r));

        if (remove_btn.button_fired && any_visible) {
            BeginUndoableStep(g.engine, "Remove all effects"_s);
            DEFER { EndUndoableStep(g.engine); };
            for (auto const fx : g.engine.processor.effects_ordered_by_type) {
                if (!g.engine.fx_visible.Get(ToInt(fx->type))) continue;
                SetParameterValue(g.engine.processor, k_effect_info[ToInt(fx->type)].on_param_index, 0, {});
                g.engine.fx_visible.SetToValue(ToInt(fx->type), false);
            }
        }
    }

    DoSectionMenuButton(g, tab_extra_buttons_box, FxRackMenuOptions());

    auto const root = DoBox(builder,
                            parent,
                            {
                                .size = k_fill,
                                .padding = {.t = 6.08f},
                                .gap = 8,
                                .direction = Direction::Row,
                                .align = Align::Middle,
                            });

    // Switchboard
    {
        auto const switchboard = DoBox(builder,
                                       root,
                                       {
                                           .size = {k_hug, k_fill},
                                           .padding = {.lr = 8, .tb = 8},
                                           .gap = 4,
                                           .direction = Direction::Column,
                                           .name = "effects.switchboard"_s,
                                       });

        if (auto const r = BoxRect(builder, switchboard))
            DrawMidBlurredPanelSurface(g,
                                       frame_context,
                                       builder.imgui.ViewportRectToWindowRect(*r),
                                       LibraryForOverallBackground(g.engine));
        DoSwitchboard(g, switchboard);
    }

    // Effects rack
    {
        auto const rack = DoBox(builder,
                                root,
                                {
                                    .size = k_fill,
                                    .align = Align::Middle,
                                    .name = "effects.rack"_s,
                                });

        if (auto const r = BoxRect(builder, rack))
            DrawMidBlurredPanelSurface(g,
                                       frame_context,
                                       builder.imgui.ViewportRectToWindowRect(*r),
                                       LibraryForOverallBackground(g.engine));

        DoEffects(g, frame_context, rack);
    }

    // Context menu opened by right-clicking the empty background of the switchboard or rack (above).
    DoFxRackContextMenuPopup(g);
}
