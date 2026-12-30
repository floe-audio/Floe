// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "gui/controls/gui_filter_graphs.hpp"

#include "shared/audio/audio_utils.hpp"
#include "shared/descriptors/param_descriptors.hpp"

#include "dsp/filters.hpp"
#include "dsp/resonator.hpp"
#include "engine/engine.hpp"
#include "gui/controls/gui_filter_graph_draw.hpp"
#include "gui/controls/gui_spectrum.hpp"
#include "gui/core/gui_prefs.hpp"
#include "gui/core/gui_state.hpp"
#include "gui/elements/gui_param_elements.hpp"
#include "gui/elements/gui_popup_menu.hpp"
#include "gui/panels/gui_macros.hpp"
#include "processor/effect_filter_iir.hpp"
#include "processor/processor.hpp"

constexpr f32 k_grabber_radius_ww = 14.0f;

// =============================================================================
// Shared building blocks. Each visualiser assembles itself from these.

static Rect MakeGrabberWindowRect(imgui::Context& imgui, f32x2 node_pos_viewport, f32 grabber_radius) {
    Rect const viewport_r {.xywh {node_pos_viewport.x - grabber_radius,
                                  node_pos_viewport.y - grabber_radius,
                                  grabber_radius * 2,
                                  grabber_radius * 2}};
    return imgui.RegisterAndConvertRect(viewport_r);
}

enum class GrabberYDrag : u8 {
    None,
    Node, // The node follows the cursor: y_t is the position in the graph, 1 at the top.
    Offset, // The node stays where it is: y_t is y_offset_base shifted by the drag distance.
};

struct GrabberDragOptions {
    Rect viewport_r;
    Rect grabber_window_r;
    imgui::Id interaction_id;
    f32x2 node_pos_viewport;
    Span<ParamIndex const> moving_params;
    ParamIndex double_click_target;
    GrabberYDrag y_drag;
    f32 y_offset_base; // GrabberYDrag::Offset: linear value that up/down drag moves away from.
    TrivialFunctionRef<void(f32 x_t, f32 y_t)> on_drag;
    String drag_name;
    Optional<ParamIndex> on_param; // Switched on, if it's off, when the grabber is dragged.
};

constexpr f32 k_grabber_shift_slowdown = 4;

// One of each suffices: only one grabber can be dragged at a time.
struct GrabberDragState {
    f32x2 rel_click_pos; // Cursor offset from the node's centre when the drag started.
    // The position the node follows. Holding shift advances it by a fraction of the cursor's movement, so
    // position still maps to value the same way at both speeds.
    f32x2 virtual_cursor;
    f32 virtual_cursor_y_at_click;
    f32 y_base_at_click; // GrabberYDrag::Offset: linear value that up/down drag moves away from.
    bool reset_click; // Modifier-click resets the parameters instead of dragging them.
};
static GrabberDragState g_grabber_drag;

static void RunGrabberDrag(GuiState& g, GrabberDragOptions const& opt) {
    auto& imgui = g.imgui;
    auto& processor = g.engine.processor;

    if (imgui.ButtonBehaviour(opt.grabber_window_r,
                              opt.interaction_id,
                              imgui::SliderConfig::k_activation_cfg)) {
        auto const cursor_pos = GuiIo().in.cursor_pos;
        g_grabber_drag = {
            .rel_click_pos = cursor_pos - imgui.ViewportPosToWindowPos(opt.node_pos_viewport),
            .virtual_cursor = cursor_pos,
            .virtual_cursor_y_at_click = cursor_pos.y,
            .y_base_at_click = opt.y_offset_base,
            .reset_click = GuiIo().in.modifiers.Get(ModifierKey::Modifier),
        };
    }

    if (imgui.ButtonBehaviour(opt.grabber_window_r,
                              opt.interaction_id,
                              {.mouse_button = MouseButton::Left, .event = MouseButtonEvent::DoubleClick}))
        g.param_text_editor_to_open = GuiState::ParamTextEditorRequest {
            .param = opt.double_click_target,
            .widget_id = ParamTextEditorOverlayId(imgui),
        };

    if (imgui.WasJustActivated(opt.interaction_id, MouseButton::Left)) {
        BeginUndoableStep(g.engine, opt.drag_name);
        for (auto const p : opt.moving_params)
            ParameterJustStartedMoving(processor, p);
        if (g_grabber_drag.reset_click)
            for (auto const p : opt.moving_params)
                SetParameterValue(processor, p, k_param_descriptors[ToInt(p)].default_linear_value, {});
    }

    if (imgui.IsActive(opt.interaction_id, MouseButton::Left) && !g_grabber_drag.reset_click) {
        auto const min_x = imgui.ViewportPosToWindowPos({opt.viewport_r.x, 0}).x;
        auto const max_x = imgui.ViewportPosToWindowPos({opt.viewport_r.Right(), 0}).x;
        auto const min_y = imgui.ViewportPosToWindowPos({0, opt.viewport_r.y}).y;
        auto const max_y = imgui.ViewportPosToWindowPos({0, opt.viewport_r.Bottom()}).y;

        auto& drag = g_grabber_drag;
        auto const cursor_delta = GuiIo().in.cursor_delta;
        drag.virtual_cursor += GuiIo().in.modifiers.Get(ModifierKey::Shift)
                                   ? cursor_delta / k_grabber_shift_slowdown
                                   : cursor_delta;

        // Clamp where the node has nowhere further to go, so that dragging past the edge and back doesn't
        // leave the node trailing behind the cursor. Offset drags aren't bounded by the graph, so they're
        // clamped on the value instead.
        drag.virtual_cursor.x =
            Clamp(drag.virtual_cursor.x, min_x + drag.rel_click_pos.x, max_x + drag.rel_click_pos.x);
        if (opt.y_drag == GrabberYDrag::Node)
            drag.virtual_cursor.y =
                Clamp(drag.virtual_cursor.y, min_y + drag.rel_click_pos.y, max_y + drag.rel_click_pos.y);

        auto const cursor = drag.virtual_cursor - drag.rel_click_pos;
        auto const x_t = MapTo01(cursor.x, min_x, max_x);

        f32 y_t = 0;
        switch (opt.y_drag) {
            case GrabberYDrag::None: break;
            case GrabberYDrag::Node: {
                y_t = 1.0f - MapTo01(cursor.y, min_y, max_y);
                break;
            }
            case GrabberYDrag::Offset: {
                auto const drag_distance = drag.virtual_cursor.y - drag.virtual_cursor_y_at_click;
                y_t = Clamp01(drag.y_base_at_click - (drag_distance / (max_y - min_y)));
                break;
            }
        }
        opt.on_drag(x_t, y_t);

        if (opt.on_param) TurnOnWhenDragged(g, opt.interaction_id, *opt.on_param);
    }

    if (imgui.WasJustDeactivated(opt.interaction_id, MouseButton::Left)) {
        for (auto const p : opt.moving_params)
            ParameterJustStoppedMoving(processor, p);
        EndUndoableStep(g.engine);
    }
}

static void DoScrollResonance(GuiState& g,
                              imgui::Id interaction_id,
                              Rect grabber_window_r,
                              ParamIndex reso_index,
                              f32 current_linear) {
    g.imgui.ConsumeScrollAtRect(grabber_window_r);
    if (!g.imgui.IsHot(interaction_id)) return;
    auto const scroll = GuiIo().in.mouse_scroll_delta_in_lines;
    if (scroll == 0) return;
    auto const new_reso = Clamp01(current_linear + (scroll * 0.03f));
    SetParameterValue(g.engine.processor, reso_index, new_reso, {});
}

// What a node responds to. Nodes differ: some only move horizontally, some also take the wheel, and for
// the effect filter and EQ it depends on the type currently selected. Double-click always types the
// horizontal parameter.
struct GrabberInteractions {
    DescribedParamValue const& horizontal_drag;
    DescribedParamValue const* vertical_drag = nullptr; // Nullptr if the node only moves horizontally.
    DescribedParamValue const* scroll = nullptr; // Nullptr if the wheel does nothing.
};

static String GrabberTooltipFooter(Arena& arena, GrabberInteractions const& interactions) {
    AllocatingWriter buf {arena};

    FormatAppend(buf, "Drag left/right for {}", interactions.horizontal_drag.info.name);
    if (interactions.vertical_drag)
        FormatAppend(buf, ", up/down for {}", interactions.vertical_drag->info.name);
    buf.Append(". "_s);

    auto const scroll_is_separate_param =
        interactions.scroll && (!interactions.vertical_drag ||
                                interactions.scroll->info.index != interactions.vertical_drag->info.index);
    if (scroll_is_separate_param) FormatAppend(buf, "Scroll for {}. ", interactions.scroll->info.name);

    buf.Append("Shift-drag for fine control. " MODIFIER_KEY_NAME "-click to reset. "_s);

    if (interactions.vertical_drag || interactions.scroll)
        FormatAppend(buf, "Double-click to type a {} value. ", interactions.horizontal_drag.info.name);
    else
        buf.Append("Double-click to type. "_s);

    buf.Append("Right-click for more options."_s);

    return buf.ToOwnedString();
}

// Whole-graph tooltip describing what the display is and what the gridlines mean. Registered before the
// node grabbers so that hovering a handle takes priority over this larger area.
static void DoFilterGraphAreaTooltip(GuiState& g, Rect viewport_r, String description) {
    auto const id = g.imgui.MakeId("filter_graph_area");
    auto const window_r = g.imgui.ViewportRectToWindowRect(viewport_r);
    g.imgui.RegisterRectForMouseTracking(window_r, false);
    g.imgui.SetHot(window_r, id);
    String const tooltip_text =
        Format(g.scratch_arena,
               "{} Vertical lines: 100 Hz, 1 kHz, 10 kHz. Horizontal lines: every 6 dB.",
               description);
    Tooltip(g, id, window_r, {.tooltip = tooltip_text});
}

// Graph nodes sit at the values their parameters are set to. The macro-adjusted position is only drawn.
enum class NodeValues : u8 { Set, MacroAdjusted };

static f32 NodeLinearValue(GuiState& g, DescribedParamValue const& param, NodeValues values) {
    switch (values) {
        case NodeValues::Set: return param.LinearValue();
        case NodeValues::MacroAdjusted:
            return AdjustedLinearValue(g.engine.processor.main_params.values,
                                       g.engine.processor.main_macro_destinations,
                                       param.LinearValue(),
                                       param.info.index);
    }
    PanicIfReached();
    return 0;
}

struct GrabberDrawOptions {
    f32x2 node_pos_viewport;
    f32x2 macro_adjusted_node_pos_viewport; // Where macros have moved the node to.
    f32 handle_radius;
    imgui::Id interaction_id;
    Rect grabber_window_r;
    Rect graph_viewport_r; // The popup is placed outside of this.
    Span<DescribedParamValue const*> popup_params;
    GrabberInteractions interactions;
    bool greyed_out;
    CursorType active_cursor;
    // Names the node above its values, for graphs where several identical-looking handles are hard to tell
    // apart.
    String value_popup_heading {};
    // If empty, the moved parameters' own tooltips are shown one after another.
    String tooltip {};
};

static void DrawGrabberHandleAndPopup(GuiState& g, GrabberDrawOptions const& opt) {
    // Note names vary in length as you drag (sharps make them longer), which otherwise makes the popup
    // resize/jump every frame. Hz/kHz display doesn't have this problem, so only fix the width when note
    // names are shown.
    Optional<f32> const popup_fixed_width =
        ShowCutoffInSemitones(g.prefs) ? Optional<f32> {150.0f} : k_nullopt;
    auto const avoid_r = g.imgui.ViewportRectToWindowRect(opt.graph_viewport_r);
    auto const footer = GrabberTooltipFooter(g.scratch_arena, opt.interactions);

    Tooltip(g,
            opt.interaction_id,
            opt.grabber_window_r,
            {
                .value_popup = FunctionRef<String()> {[&]() -> String {
                    auto const values = ParamValuePopupText(g, opt.popup_params, g.scratch_arena);
                    if (!opt.value_popup_heading.size) return values;
                    return Format(g.scratch_arena, "{}\n{}", opt.value_popup_heading, values);
                }},
                .value_popup_fixed_width = popup_fixed_width,
                .tooltip = FunctionRef<String()> {[&]() -> String {
                    if (opt.tooltip.size) return opt.tooltip;
                    AllocatingWriter buf {g.scratch_arena};
                    for (auto param : opt.popup_params) {
                        buf.Append(ParamTooltipText(*param, g.scratch_arena));
                        if (param != Last(opt.popup_params)) buf.Append("\n\n"_s);
                    }
                    return buf.ToOwnedString();
                }},
                .tooltip_footer = footer,
                .avoid_r = avoid_r,
            });
    DrawMacroAdjustedGraphHandle(g.imgui,
                                 g.imgui.ViewportPosToWindowPos(opt.node_pos_viewport),
                                 g.imgui.ViewportPosToWindowPos(opt.macro_adjusted_node_pos_viewport),
                                 opt.handle_radius);
    filter_graph_draw::DrawHandle(g.imgui,
                                  g.imgui.ViewportPosToWindowPos(opt.node_pos_viewport),
                                  opt.handle_radius,
                                  opt.interaction_id,
                                  opt.greyed_out);
    if (g.imgui.IsHotOrActive(opt.interaction_id, MouseButton::Left))
        GuiIo().out.wants.cursor_type = opt.active_cursor;
}

static void DoParamTextEditorOverlay(GuiState& g, Rect viewport_r, Span<ParamIndex const> indices) {
    if (!g.param_text_editor_to_open) return;
    auto const cut = viewport_r.w / 3;
    Rect const edit_r {.xywh {viewport_r.x + cut, viewport_r.y, viewport_r.w - (cut * 2), viewport_r.h}};
    HandleShowingTextEditorForParams(g, edit_r, indices);
}

static f32 SemitonesToHz(f32 semitones) { return 440.0f * Exp2((semitones - 69.0f) / 12.0f); }

// X-axis position for a Hz cutoff stored as MIDI semitones, mapped through the standard FilterCutoff
// descriptor.
static f32 SemitoneCutoffXViewport(Rect viewport_r, ParamDescriptor const& freq_info, f32 semitones) {
    auto const x_lin = freq_info.LineariseValue(SemitonesToHz(semitones), true).ValueOr(0.0f);
    return viewport_r.x + (x_lin * viewport_r.w);
}

// Inverse: take an x_t in [0,1] from drag, project to Hz via freq_info, convert to semitones, clamp.
static f32 SemitonesFromXt(f32 x_t, ParamDescriptor const& freq_info, ParamDescriptor const& target_info) {
    auto const target_hz = freq_info.ProjectValue(x_t);
    return Clamp(FrequencyToMidiNote(target_hz), target_info.linear_range.min, target_info.linear_range.max);
}

// =============================================================================
// Layer filter visualiser.

static sv_filter::Type MapLayerFilterType(param_values::LayerFilterType t) {
    switch (t) {
        case param_values::LayerFilterType::Lowpass: return sv_filter::Type::Lowpass;
        case param_values::LayerFilterType::Highpass: return sv_filter::Type::Highpass;
        case param_values::LayerFilterType::Bandpass: return sv_filter::Type::UnitGainBandpass;
        case param_values::LayerFilterType::BandpassResonant: return sv_filter::Type::Bandpass;
        case param_values::LayerFilterType::BandShelving: return sv_filter::Type::BandShelving;
        case param_values::LayerFilterType::Notch: return sv_filter::Type::Notch;
        case param_values::LayerFilterType::Peak: return sv_filter::Type::Peak;
        case param_values::LayerFilterType::Count: break;
    }
    return sv_filter::Type::Lowpass;
}

// Right-click menu for filter-graph nodes that have no type selector. Resets all of the node's params
// together to either default or pinned-preset values.
static void DoResetParamsRightClickMenu(GuiState& g,
                                        Rect window_r,
                                        imgui::Id interaction_id,
                                        Span<ParamIndex const> param_indices) {
    auto const right_click_id = (imgui::Id)(SourceLocationHash() ^ ((u64)ToInt(param_indices[0]) << 8));

    DoRightClickMenu(
        g,
        {
            .button_id = interaction_id,
            .popup_id = right_click_id,
            .interaction_r = window_r,
            .do_menu_items =
                [&g, param_indices = ({
                         auto const copy = g.scratch_arena.Alloc<ParamIndex>(param_indices.size);
                         for (auto const i : Range(param_indices.size))
                             copy[i] = param_indices[i];
                         (Span<ParamIndex const>)copy;
                     })](Box root) {
                    if (MenuItem(g.builder, root, {.text = "Reset Value to Default"}).button_fired) {
                        BeginUndoableStep(g.engine, "Reset filter"_s);
                        DEFER { EndUndoableStep(g.engine); };
                        for (auto const idx : param_indices)
                            SetParameterValue(g.engine.processor,
                                              idx,
                                              k_param_descriptors[ToInt(idx)].default_linear_value,
                                              {});
                    }

                    if (auto const pinned = PinnedPresetState(g.engine)) {
                        if (MenuItem(g.builder,
                                     root,
                                     {.text = Format(g.scratch_arena,
                                                     "Reset Value to \"{}\" state",
                                                     pinned->extras.display_name)})
                                .button_fired) {
                            BeginUndoableStep(g.engine, "Reset filter"_s);
                            DEFER { EndUndoableStep(g.engine); };
                            for (auto const idx : param_indices)
                                SetParameterValue(g.engine.processor, idx, pinned->LinearParam(idx), {});
                        }
                    }
                },
        });
}

static void DoFilterTypeRightClickMenu(GuiState& g, Rect window_r, imgui::Id interaction_id, u8 layer_index) {
    auto const right_click_id = (imgui::Id)(SourceLocationHash() ^ ((u64)layer_index << 8));

    auto const param =
        g.engine.processor.main_params.DescribedValue(layer_index, LayerParamIndex::FilterType);
    auto const current_type = param.IntValue<param_values::LayerFilterType>();
    auto const param_index = ParamIndexFromLayerParamIndex(layer_index, LayerParamIndex::FilterType);

    DoRightClickMenu(
        g,
        {
            .button_id = interaction_id,
            .popup_id = right_click_id,
            .interaction_r = window_r,
            .do_menu_items =
                [current_type, param_index, layer_index, &g](Box root) {
                    for (auto const i : Range(ToInt(param_values::LayerFilterType::Count))) {
                        auto const type_val = (param_values::LayerFilterType)i;
                        auto const item = MenuItem(g.builder,
                                                   root,
                                                   {
                                                       .text = param_values::k_layer_filter_type_strings[i],
                                                       .is_selected = type_val == current_type,
                                                   },
                                                   (u64)i);
                        if (item.button_fired && type_val != current_type)
                            SetParameterValue(g.engine.processor, param_index, (f32)i, {});
                    }

                    MenuDivider(g.builder, root);

                    auto const cutoff_idx =
                        ParamIndexFromLayerParamIndex(layer_index, LayerParamIndex::FilterCutoff);
                    auto const reso_idx =
                        ParamIndexFromLayerParamIndex(layer_index, LayerParamIndex::FilterResonance);

                    if (MenuItem(g.builder, root, {.text = "Reset Value to Default"}).button_fired) {
                        BeginUndoableStep(g.engine, "Reset filter"_s);
                        DEFER { EndUndoableStep(g.engine); };
                        SetParameterValue(g.engine.processor,
                                          cutoff_idx,
                                          k_param_descriptors[ToInt(cutoff_idx)].default_linear_value,
                                          {});
                        SetParameterValue(g.engine.processor,
                                          reso_idx,
                                          k_param_descriptors[ToInt(reso_idx)].default_linear_value,
                                          {});
                    }

                    if (auto const pinned = PinnedPresetState(g.engine)) {
                        if (MenuItem(g.builder,
                                     root,
                                     {.text = Format(g.scratch_arena,
                                                     "Reset Value to \"{}\" state",
                                                     pinned->extras.display_name)})
                                .button_fired) {
                            BeginUndoableStep(g.engine, "Reset filter"_s);
                            DEFER { EndUndoableStep(g.engine); };
                            SetParameterValue(g.engine.processor,
                                              cutoff_idx,
                                              pinned->LinearParam(cutoff_idx),
                                              {});
                            SetParameterValue(g.engine.processor,
                                              reso_idx,
                                              pinned->LinearParam(reso_idx),
                                              {});
                        }
                    }
                },
        });
}

void DoFilterGraph(GuiState& g, u8 layer_index, Rect viewport_r, bool greyed_out) {
    auto& imgui = g.imgui;
    auto& engine = g.engine;
    auto& params = engine.processor.main_params;

    auto const handle_radius = WwToPixels(k_graph_handle_radius);
    auto const grabber_radius = WwToPixels(k_grabber_radius_ww);

    auto push_id = HashInit();
    HashUpdate(push_id, SourceLocationHash());
    HashUpdate(push_id, layer_index);
    imgui.PushId(push_id);
    DEFER { imgui.PopId(); };

    auto const cutoff_param = params.DescribedValue(layer_index, LayerParamIndex::FilterCutoff);
    auto const reso_param = params.DescribedValue(layer_index, LayerParamIndex::FilterResonance);
    auto const type_param = params.DescribedValue(layer_index, LayerParamIndex::FilterType);

    auto const cutoff_index = ParamIndexFromLayerParamIndex(layer_index, LayerParamIndex::FilterCutoff);
    auto const reso_index = ParamIndexFromLayerParamIndex(layer_index, LayerParamIndex::FilterResonance);

    filter_graph_draw::DrawBackground(imgui, viewport_r, cutoff_param.info);
    DoFilterGraphAreaTooltip(g, viewport_r, "This layer's filter."_s);

    auto const node_pos = [&](NodeValues values = NodeValues::Set) {
        return f32x2 {viewport_r.x + (NodeLinearValue(g, cutoff_param, values) * viewport_r.w),
                      filter_graph_draw::DbToY(0.0f, viewport_r)};
    };

    auto const interaction_id = imgui.MakeId(SourceLocationHash());
    auto const grabber_window_r = MakeGrabberWindowRect(imgui, node_pos(), grabber_radius);

    ParamIndex const moving[] = {cutoff_index, reso_index};
    RunGrabberDrag(g,
                   {
                       .viewport_r = viewport_r,
                       .grabber_window_r = grabber_window_r,
                       .interaction_id = interaction_id,
                       .node_pos_viewport = node_pos(),
                       .moving_params = moving,
                       .double_click_target = cutoff_index,
                       .y_drag = GrabberYDrag::Offset,
                       .y_offset_base = reso_param.LinearValue(),
                       .on_drag =
                           [&](f32 x_t, f32 y_t) {
                               SetParameterValue(engine.processor, cutoff_index, x_t, {});
                               SetParameterValue(engine.processor, reso_index, y_t, {});
                           },
                       .drag_name = "Layer filter node"_s,
                       .on_param = ParamIndexFromLayerParamIndex(layer_index, LayerParamIndex::FilterOn),
                   });

    DoScrollResonance(g, interaction_id, grabber_window_r, reso_index, reso_param.LinearValue());

    DoFilterTypeRightClickMenu(g, grabber_window_r, interaction_id, layer_index);

    auto const& macro_dests = engine.processor.main_macro_destinations;

    auto const cutoff_adj_linear =
        AdjustedLinearValue(params.values, macro_dests, cutoff_param.LinearValue(), cutoff_param.info.index);
    auto const reso_adj_linear =
        AdjustedLinearValue(params.values, macro_dests, reso_param.LinearValue(), reso_param.info.index);

    auto const sv_type = MapLayerFilterType(type_param.IntValue<param_values::LayerFilterType>());

    auto const magnitude_db = [&](f32 cutoff_linear, f32 reso_linear, f32 hz) {
        auto const cutoff_hz = Clamp(cutoff_param.info.ProjectValue(cutoff_linear),
                                     15.0f,
                                     filter_graph_draw::k_sample_rate * 0.49f);
        // Clamp to just below 1 to avoid a divide-by-zero in ResonanceToQ at exactly 1.
        auto const res = Clamp(reso_linear, 0.0f, 0.9999f);
        return sv_filter::MagnitudeDb(sv_type, cutoff_hz, filter_graph_draw::k_sample_rate, res, hz);
    };

    filter_graph_draw::DrawResponseCurve(
        imgui,
        viewport_r,
        [&](f32 hz) { return magnitude_db(cutoff_adj_linear, reso_adj_linear, hz); },
        [&](f32 hz) { return magnitude_db(cutoff_param.LinearValue(), reso_param.LinearValue(), hz); },
        cutoff_param.info,
        greyed_out);

    DescribedParamValue const* popup_params[] = {&cutoff_param, &reso_param};
    DrawGrabberHandleAndPopup(
        g,
        {
            .node_pos_viewport = node_pos(),
            .macro_adjusted_node_pos_viewport = node_pos(NodeValues::MacroAdjusted),
            .handle_radius = handle_radius,
            .interaction_id = interaction_id,
            .grabber_window_r = grabber_window_r,
            .graph_viewport_r = viewport_r,
            .popup_params = popup_params,
            .interactions = {.horizontal_drag = cutoff_param,
                             .vertical_drag = &reso_param,
                             .scroll = &reso_param},
            .greyed_out = greyed_out,
            .active_cursor = CursorType::AllArrows,
            .tooltip =
                "Click and drag to control the filter. Movement here is just another way to move the knobs below."_s,
        });

    ParamIndex const editor_indices[] = {
        cutoff_index,
        reso_index,
        ParamIndexFromLayerParamIndex(layer_index, LayerParamIndex::FilterType),
    };
    DoParamTextEditorOverlay(g, viewport_r, editor_indices);
}

void DoResonatorGraph(GuiState& g, u8 layer_index, Rect viewport_r, bool greyed_out) {
    auto& imgui = g.imgui;
    auto& params = g.engine.processor.main_params;
    auto const& macro_dests = g.engine.processor.main_macro_destinations;

    auto push_id = HashInit();
    HashUpdate(push_id, SourceLocationHash());
    HashUpdate(push_id, layer_index);
    imgui.PushId(push_id);
    DEFER { imgui.PopId(); };

    // Any frequency parameter defines the same X axis.
    auto const& x_axis_info =
        ParamDescriptorAt(ParamIndexFromLayerParamIndex(layer_index, LayerParamIndex::FilterCutoff));

    filter_graph_draw::DrawBackground(imgui, viewport_r, x_axis_info);
    DoFilterGraphAreaTooltip(
        g,
        viewport_r,
        "What the Resonator lets through, shown for the A below middle C. The peaks follow the keys you play."_s);

    enum class Values : u8 { Set, MacroAdjusted };
    auto const resonator_params = [&](Values values) {
        auto const value_01 = [&](LayerParamIndex index) {
            auto const param = params.DescribedValue(layer_index, index);
            switch (values) {
                case Values::Set: return param.ProjectedValue();
                case Values::MacroAdjusted:
                    return param.info.ProjectValue(AdjustedLinearValue(params.values,
                                                                       macro_dests,
                                                                       param.LinearValue(),
                                                                       param.info.index));
            }
            return 0.0f;
        };
        return resonator::Params {
            .on = true,
            .mix_01 = value_01(LayerParamIndex::ResonatorMix),
            .focus_01 = value_01(LayerParamIndex::ResonatorFocus),
            .harmonics_01 = value_01(LayerParamIndex::ResonatorHarmonics),
        };
    };

    constexpr f32 k_example_midi_note = 57;
    auto const midi_note =
        k_example_midi_note + (f32)params.IntValue<int>(layer_index, LayerParamIndex::ResonatorInterval);
    auto const set_params = resonator_params(Values::Set);
    auto const adjusted_params = resonator_params(Values::MacroAdjusted);

    auto const response_db = [&](resonator::Params const& resonator_params, f32 hz) {
        // The real gain depends on the sound: next to nothing for a note that's already at the pitch, far
        // more than this for noise.
        constexpr f32 k_typical_makeup_gain_db = 18;
        resonator::ResponseArgs const args {
            .params = resonator_params,
            .midi_note = midi_note,
            .sample_rate = filter_graph_draw::k_sample_rate,
            .makeup_gain_db = k_typical_makeup_gain_db,
        };
        auto db = resonator::ResponseDb(args, hz);

        // The peaks can be far narrower than the gap between the points the curve is drawn from, so each
        // point also takes in any peak that falls within its share of the X axis.
        auto const x_01 = x_axis_info.LineariseValue(hz, true);
        if (!x_01) return db;
        constexpr f32 k_half_point_gap = 0.5f / (f32)(filter_graph_draw::k_curve_points - 1);
        auto const low_hz = x_axis_info.ProjectValue(Max(*x_01 - k_half_point_gap, 0.0f));
        auto const high_hz = x_axis_info.ProjectValue(Min(*x_01 + k_half_point_gap, 1.0f));
        auto const fundamental_hz = SemitonesToHz(midi_note);
        for (auto const harmonic_number : Range(1u, resonator::k_num_harmonics + 1)) {
            auto const peak_hz = fundamental_hz * (f32)harmonic_number;
            if (peak_hz >= low_hz && peak_hz < high_hz) db = Max(db, resonator::ResponseDb(args, peak_hz));
        }
        return db;
    };

    filter_graph_draw::DrawResponseCurve(
        imgui,
        viewport_r,
        [&](f32 hz) { return response_db(adjusted_params, hz); },
        [&](f32 hz) { return response_db(set_params, hz); },
        x_axis_info,
        greyed_out);
}

// =============================================================================
// Effect filter visualiser.

static void DoEffectFilterTypeRightClickMenu(GuiState& g, Rect window_r, imgui::Id interaction_id) {
    auto const right_click_id = (imgui::Id)SourceLocationHash();

    auto const param = g.engine.processor.main_params.DescribedValue(ParamIndex::FilterType);
    auto const current_type = param.IntValue<param_values::EffectFilterType>();

    DoRightClickMenu(
        g,
        {
            .button_id = interaction_id,
            .popup_id = right_click_id,
            .interaction_r = window_r,
            .do_menu_items =
                [current_type, &g](Box root) {
                    for (auto const i : Range(ToInt(param_values::EffectFilterType::Count))) {
                        auto const type_val = (param_values::EffectFilterType)i;
                        auto const item = MenuItem(g.builder,
                                                   root,
                                                   {
                                                       .text = param_values::k_effect_filter_type_strings[i],
                                                       .is_selected = type_val == current_type,
                                                   },
                                                   (u64)i);
                        if (item.button_fired && type_val != current_type)
                            SetParameterValue(g.engine.processor, ParamIndex::FilterType, (f32)i, {});
                    }

                    MenuDivider(g.builder, root);

                    if (MenuItem(g.builder, root, {.text = "Reset Value to Default"}).button_fired) {
                        BeginUndoableStep(g.engine, "Reset filter"_s);
                        DEFER { EndUndoableStep(g.engine); };
                        SetParameterValue(
                            g.engine.processor,
                            ParamIndex::FilterCutoff,
                            k_param_descriptors[ToInt(ParamIndex::FilterCutoff)].default_linear_value,
                            {});
                        SetParameterValue(
                            g.engine.processor,
                            ParamIndex::FilterResonance,
                            k_param_descriptors[ToInt(ParamIndex::FilterResonance)].default_linear_value,
                            {});
                        SetParameterValue(
                            g.engine.processor,
                            ParamIndex::FilterGain,
                            k_param_descriptors[ToInt(ParamIndex::FilterGain)].default_linear_value,
                            {});
                    }

                    if (auto const pinned = PinnedPresetState(g.engine)) {
                        if (MenuItem(g.builder,
                                     root,
                                     {.text = Format(g.scratch_arena,
                                                     "Reset Value to \"{}\" state",
                                                     pinned->extras.display_name)})
                                .button_fired) {
                            BeginUndoableStep(g.engine, "Reset filter"_s);
                            DEFER { EndUndoableStep(g.engine); };
                            SetParameterValue(g.engine.processor,
                                              ParamIndex::FilterCutoff,
                                              pinned->LinearParam(ParamIndex::FilterCutoff),
                                              {});
                            SetParameterValue(g.engine.processor,
                                              ParamIndex::FilterResonance,
                                              pinned->LinearParam(ParamIndex::FilterResonance),
                                              {});
                            SetParameterValue(g.engine.processor,
                                              ParamIndex::FilterGain,
                                              pinned->LinearParam(ParamIndex::FilterGain),
                                              {});
                        }
                    }
                },
        });
}

void DoEffectFilterGraph(GuiState& g, Rect viewport_r, bool greyed_out) {
    auto& imgui = g.imgui;
    auto& engine = g.engine;
    auto& params = engine.processor.main_params;

    auto const handle_radius = WwToPixels(k_graph_handle_radius);
    auto const grabber_radius = WwToPixels(k_grabber_radius_ww);

    imgui.PushId(SourceLocationHash());
    DEFER { imgui.PopId(); };

    auto const cutoff_param = params.DescribedValue(ParamIndex::FilterCutoff);
    auto const reso_param = params.DescribedValue(ParamIndex::FilterResonance);
    auto const gain_param = params.DescribedValue(ParamIndex::FilterGain);
    auto const type_param = params.DescribedValue(ParamIndex::FilterType);

    filter_graph_draw::DrawBackground(imgui, viewport_r, cutoff_param.info);
    DoFilterGraphAreaTooltip(g, viewport_r, "The Filter effect's response."_s);

    auto const uses_gain =
        param_values::EffectFilterTypeUsesGain(type_param.IntValue<param_values::EffectFilterType>());
    auto const stages = EffectFilterStageCount(type_param.IntValue<param_values::EffectFilterType>());

    auto const node_pos = [&](NodeValues values = NodeValues::Set) {
        return f32x2 {
            viewport_r.x + (NodeLinearValue(g, cutoff_param, values) * viewport_r.w),
            uses_gain ? filter_graph_draw::DbToY(
                            Clamp(gain_param.info.ProjectValue(NodeLinearValue(g, gain_param, values)),
                                  filter_graph_draw::k_min_db,
                                  filter_graph_draw::k_max_db),
                            viewport_r)
                      : filter_graph_draw::DbToY(0.0f, viewport_r),
        };
    };

    auto const interaction_id = imgui.MakeId(SourceLocationHash());
    auto const grabber_window_r = MakeGrabberWindowRect(imgui, node_pos(), grabber_radius);

    ParamIndex const moving_with_gain[] = {ParamIndex::FilterCutoff, ParamIndex::FilterGain};
    ParamIndex const moving_no_gain[] = {ParamIndex::FilterCutoff, ParamIndex::FilterResonance};
    RunGrabberDrag(
        g,
        {
            .viewport_r = viewport_r,
            .grabber_window_r = grabber_window_r,
            .interaction_id = interaction_id,
            .node_pos_viewport = node_pos(),
            .moving_params = uses_gain ? Span<ParamIndex const> {moving_with_gain}
                                       : Span<ParamIndex const> {moving_no_gain},
            .double_click_target = ParamIndex::FilterCutoff,
            .y_drag = uses_gain ? GrabberYDrag::Node : GrabberYDrag::Offset,
            .y_offset_base = reso_param.LinearValue(),
            .on_drag =
                [&](f32 x_t, f32 y_t) {
                    SetParameterValue(engine.processor, ParamIndex::FilterCutoff, x_t, {});
                    if (uses_gain) {
                        auto const new_gain_db =
                            MapFrom01(y_t, filter_graph_draw::k_min_db, filter_graph_draw::k_max_db);
                        auto const gain_linear =
                            gain_param.info.LineariseValue(new_gain_db, true).ValueOr(0.0f);
                        SetParameterValue(engine.processor, ParamIndex::FilterGain, gain_linear, {});
                    } else {
                        SetParameterValue(engine.processor, ParamIndex::FilterResonance, y_t, {});
                    }
                },
            .drag_name = "Filter node"_s,
            .on_param = ParamIndex::FilterOn,
        });

    DoScrollResonance(g,
                      interaction_id,
                      grabber_window_r,
                      ParamIndex::FilterResonance,
                      reso_param.LinearValue());

    DoEffectFilterTypeRightClickMenu(g, grabber_window_r, interaction_id);

    auto const& macro_dests = engine.processor.main_macro_destinations;

    auto const cutoff_adj_linear =
        AdjustedLinearValue(params.values, macro_dests, cutoff_param.LinearValue(), cutoff_param.info.index);
    auto const reso_adj_linear =
        AdjustedLinearValue(params.values, macro_dests, reso_param.LinearValue(), reso_param.info.index);
    auto const gain_adj_linear =
        AdjustedLinearValue(params.values, macro_dests, gain_param.LinearValue(), gain_param.info.index);

    auto const coeffs_for = [&](f32 cutoff_linear, f32 reso_linear, f32 gain_linear) {
        return rbj_filter::Coefficients({
            .type = EffectFilterTypeToRbjType(type_param.IntValue<param_values::EffectFilterType>()),
            .fs = filter_graph_draw::k_sample_rate,
            .fc = Clamp(cutoff_param.info.ProjectValue(cutoff_linear),
                        15.0f,
                        filter_graph_draw::k_sample_rate * 0.49f),
            .q = rbj_filter::EffectFilterResonanceToQ(Clamp01(reso_linear)),
            // FilterGain stores the audible gain; DSP uses half per pass so two passes → audible =
            // FilterGain.
            .peak_gain = uses_gain ? gain_param.info.ProjectValue(gain_linear) / 2 : 0.0f,
        });
    };
    auto const coeffs = coeffs_for(cutoff_adj_linear, reso_adj_linear, gain_adj_linear);
    auto const base_coeffs =
        coeffs_for(cutoff_param.LinearValue(), reso_param.LinearValue(), gain_param.LinearValue());

    filter_graph_draw::DrawResponseCurve(
        imgui,
        viewport_r,
        [&](f32 hz) {
            return (f32)stages * rbj_filter::MagnitudeDb(coeffs, hz, filter_graph_draw::k_sample_rate);
        },
        [&](f32 hz) {
            return (f32)stages * rbj_filter::MagnitudeDb(base_coeffs, hz, filter_graph_draw::k_sample_rate);
        },
        cutoff_param.info,
        greyed_out);

    DescribedParamValue const* all_popup_params[] = {&cutoff_param, &reso_param, &gain_param};
    auto const popup_params =
        Span<DescribedParamValue const*> {all_popup_params}.SubSpan(0, uses_gain ? 3 : 2);
    DrawGrabberHandleAndPopup(
        g,
        {
            .node_pos_viewport = node_pos(),
            .macro_adjusted_node_pos_viewport = node_pos(NodeValues::MacroAdjusted),
            .handle_radius = handle_radius,
            .interaction_id = interaction_id,
            .grabber_window_r = grabber_window_r,
            .graph_viewport_r = viewport_r,
            .popup_params = popup_params,
            .interactions = {.horizontal_drag = cutoff_param,
                             .vertical_drag = uses_gain ? &gain_param : &reso_param,
                             .scroll = &reso_param},
            .greyed_out = greyed_out,
            .active_cursor = CursorType::AllArrows,
            .tooltip =
                "Click and drag to control the filter. Movement here is just another way to move the knobs beside it."_s,
        });

    ParamIndex const editor_indices[] = {
        ParamIndex::FilterCutoff,
        ParamIndex::FilterResonance,
        ParamIndex::FilterGain,
        ParamIndex::FilterType,
    };
    DoParamTextEditorOverlay(g, viewport_r, editor_indices);
}

// =============================================================================
// Reverb pre-filter and post-shelf visualisers.
//
// We draw idealised symmetric curves rather than the exact one-pole difference topology used by
// the DSP — that real shape is gentle and asymmetric and reads poorly. The user-facing model is
// "LP cascaded with HP" for the pre-filter and "low-shelf cascaded with high-shelf" for the post,
// each with a 24 dB/octave (4th order) rolloff so handle movement is clearly visible.
//
// X-axis uses ParamIndex::FilterCutoff's descriptor (Hz, log-ish) because the reverb cutoffs are
// stored in MIDI semitones and don't carry an Hz projection.

constexpr s32 k_reverb_filter_order = 2;

static f32 ButterworthMagDb(f32 ratio) {
    auto const r2 = ratio * ratio;
    auto const r2n = Pow(r2, (f32)k_reverb_filter_order);
    return -10.0f * Log10(1.0f + r2n);
}

static f32 LpMagDb(f32 freq_hz, f32 fc_hz) { return ButterworthMagDb(freq_hz / fc_hz); }
static f32 HpMagDb(f32 freq_hz, f32 fc_hz) { return ButterworthMagDb(fc_hz / freq_hz); }

// Shelf with attenuation only: at the shelf-side limit it sits at gain_db, at the other limit at 0 dB.
static f32 LowShelfMagDb(f32 freq_hz, f32 fc_hz, f32 gain_db) {
    auto const r = freq_hz / fc_hz;
    auto const r2 = r * r;
    auto const r2n = Pow(r2, (f32)k_reverb_filter_order);
    return gain_db / (1.0f + r2n);
}

static f32 HighShelfMagDb(f32 freq_hz, f32 fc_hz, f32 gain_db) {
    auto const r = fc_hz / freq_hz;
    auto const r2 = r * r;
    auto const r2n = Pow(r2, (f32)k_reverb_filter_order);
    return gain_db / (1.0f + r2n);
}

void DoReverbPreFilterGraph(GuiState& g, Rect viewport_r, bool greyed_out) {
    auto& imgui = g.imgui;
    auto& engine = g.engine;
    auto& params = engine.processor.main_params;
    auto const& macro_dests = engine.processor.main_macro_destinations;

    auto const handle_radius = WwToPixels(k_graph_handle_radius);
    auto const grabber_radius = WwToPixels(k_grabber_radius_ww);

    imgui.PushId(SourceLocationHash());
    DEFER { imgui.PopId(); };

    auto const& freq_info = k_param_descriptors[ToInt(ParamIndex::FilterCutoff)];
    filter_graph_draw::DrawBackground(imgui, viewport_r, freq_info);
    DoFilterGraphAreaTooltip(
        g,
        viewport_r,
        "The reverb's pre-filter, shaping the signal entering the reverb. The dry signal keeps its full range."_s);

    auto const lp_param = params.DescribedValue(ParamIndex::ReverbPreLowPassCutoff);
    auto const hp_param = params.DescribedValue(ParamIndex::ReverbPreHighPassCutoff);

    auto const handle_y = filter_graph_draw::DbToY(0.0f, viewport_r);

    struct Grabber {
        ParamIndex index;
        DescribedParamValue const& param;
        u64 seed;
        imgui::Id interaction_id;
        Rect window_r;
    };
    auto const node_pos_for = [&](Grabber const& gr, NodeValues values = NodeValues::Set) {
        return f32x2 {SemitoneCutoffXViewport(viewport_r, freq_info, NodeLinearValue(g, gr.param, values)),
                      handle_y};
    };
    Grabber grabbers[] = {
        {.index = ParamIndex::ReverbPreLowPassCutoff, .param = lp_param, .seed = 0},
        {.index = ParamIndex::ReverbPreHighPassCutoff, .param = hp_param, .seed = 1},
    };
    for (auto& gr : grabbers) {
        gr.interaction_id = imgui.MakeId(SourceLocationHash() ^ gr.seed);
        gr.window_r = MakeGrabberWindowRect(imgui, node_pos_for(gr), grabber_radius);
    }

    for (auto const& gr : grabbers) {
        ParamIndex const moving[] = {gr.index};
        RunGrabberDrag(g,
                       {
                           .viewport_r = viewport_r,
                           .grabber_window_r = gr.window_r,
                           .interaction_id = gr.interaction_id,
                           .node_pos_viewport = node_pos_for(gr),
                           .moving_params = moving,
                           .double_click_target = gr.index,
                           .y_drag = GrabberYDrag::None,
                           .on_drag =
                               [&](f32 x_t, f32) {
                                   SetParameterValue(engine.processor,
                                                     gr.index,
                                                     SemitonesFromXt(x_t, freq_info, gr.param.info),
                                                     {});
                               },
                           .drag_name = "Filter node"_s,
                       });
    }

    auto const lp_fc_hz = SemitonesToHz(lp_param.info.ProjectValue(
        AdjustedLinearValue(params.values, macro_dests, lp_param.LinearValue(), lp_param.info.index)));
    auto const hp_fc_hz = SemitonesToHz(hp_param.info.ProjectValue(
        AdjustedLinearValue(params.values, macro_dests, hp_param.LinearValue(), hp_param.info.index)));
    auto const lp_base_fc_hz = SemitonesToHz(lp_param.ProjectedValue());
    auto const hp_base_fc_hz = SemitonesToHz(hp_param.ProjectedValue());

    filter_graph_draw::DrawResponseCurve(
        imgui,
        viewport_r,
        [&](f32 hz) { return LpMagDb(hz, lp_fc_hz) + HpMagDb(hz, hp_fc_hz); },
        [&](f32 hz) { return LpMagDb(hz, lp_base_fc_hz) + HpMagDb(hz, hp_base_fc_hz); },
        freq_info,
        greyed_out);

    for (auto const& gr : grabbers) {
        DescribedParamValue const* popup_params[] = {&gr.param};
        DrawGrabberHandleAndPopup(
            g,
            {
                .node_pos_viewport = node_pos_for(gr),
                .macro_adjusted_node_pos_viewport = node_pos_for(gr, NodeValues::MacroAdjusted),
                .handle_radius = handle_radius,
                .interaction_id = gr.interaction_id,
                .grabber_window_r = gr.window_r,
                .graph_viewport_r = viewport_r,
                .popup_params = popup_params,
                .interactions = {.horizontal_drag = gr.param},
                .greyed_out = greyed_out,
                .active_cursor = CursorType::HorizontalArrows,
            });
        DoResetParamsRightClickMenu(g, gr.window_r, gr.interaction_id, Array {gr.index});
    }

    ParamIndex const editor_indices[] = {
        ParamIndex::ReverbPreLowPassCutoff,
        ParamIndex::ReverbPreHighPassCutoff,
    };
    DoParamTextEditorOverlay(g, viewport_r, editor_indices);
}

void DoReverbPostShelfGraph(GuiState& g, Rect viewport_r, bool greyed_out) {
    auto& imgui = g.imgui;
    auto& engine = g.engine;
    auto& params = engine.processor.main_params;
    auto const& macro_dests = engine.processor.main_macro_destinations;

    auto const handle_radius = WwToPixels(k_graph_handle_radius);
    auto const grabber_radius = WwToPixels(k_grabber_radius_ww);

    imgui.PushId(SourceLocationHash());
    DEFER { imgui.PopId(); };

    auto const& freq_info = k_param_descriptors[ToInt(ParamIndex::FilterCutoff)];
    filter_graph_draw::DrawBackground(imgui, viewport_r, freq_info);
    DoFilterGraphAreaTooltip(
        g,
        viewport_r,
        "The reverb's shelves, shaping the tail as it decays. The dry signal keeps its full range."_s);

    auto const lo_cut_param = params.DescribedValue(ParamIndex::ReverbLowShelfCutoff);
    auto const lo_gain_param = params.DescribedValue(ParamIndex::ReverbLowShelfGain);
    auto const hi_cut_param = params.DescribedValue(ParamIndex::ReverbHighShelfCutoff);
    auto const hi_gain_param = params.DescribedValue(ParamIndex::ReverbHighShelfGain);

    struct Shelf {
        ParamIndex cutoff_idx;
        ParamIndex gain_idx;
        DescribedParamValue const& cutoff_param;
        DescribedParamValue const& gain_param;
        u64 seed;
        imgui::Id interaction_id;
        Rect window_r;
    };
    auto const node_pos_for = [&](Shelf const& sh, NodeValues values = NodeValues::Set) {
        return f32x2 {
            SemitoneCutoffXViewport(viewport_r, freq_info, NodeLinearValue(g, sh.cutoff_param, values)),
            filter_graph_draw::DbToY(
                Clamp(sh.gain_param.info.ProjectValue(NodeLinearValue(g, sh.gain_param, values)),
                      filter_graph_draw::k_min_db,
                      filter_graph_draw::k_max_db),
                viewport_r),
        };
    };
    Shelf shelves[] = {
        {.cutoff_idx = ParamIndex::ReverbLowShelfCutoff,
         .gain_idx = ParamIndex::ReverbLowShelfGain,
         .cutoff_param = lo_cut_param,
         .gain_param = lo_gain_param,
         .seed = 0},
        {.cutoff_idx = ParamIndex::ReverbHighShelfCutoff,
         .gain_idx = ParamIndex::ReverbHighShelfGain,
         .cutoff_param = hi_cut_param,
         .gain_param = hi_gain_param,
         .seed = 1},
    };
    for (auto& sh : shelves) {
        sh.interaction_id = imgui.MakeId(SourceLocationHash() ^ sh.seed);
        sh.window_r = MakeGrabberWindowRect(imgui, node_pos_for(sh), grabber_radius);
    }

    for (auto const& sh : shelves) {
        ParamIndex const moving[] = {sh.cutoff_idx, sh.gain_idx};
        RunGrabberDrag(
            g,
            {
                .viewport_r = viewport_r,
                .grabber_window_r = sh.window_r,
                .interaction_id = sh.interaction_id,
                .node_pos_viewport = node_pos_for(sh),
                .moving_params = moving,
                .double_click_target = sh.cutoff_idx,
                .y_drag = GrabberYDrag::Node,
                .on_drag =
                    [&](f32 x_t, f32 y_t) {
                        SetParameterValue(engine.processor,
                                          sh.cutoff_idx,
                                          SemitonesFromXt(x_t, freq_info, sh.cutoff_param.info),
                                          {});
                        auto const new_gain_db =
                            Clamp(MapFrom01(y_t, filter_graph_draw::k_min_db, filter_graph_draw::k_max_db),
                                  -24.0f,
                                  0.0f);
                        auto const gain_lin =
                            sh.gain_param.info.LineariseValue(new_gain_db, true).ValueOr(0.0f);
                        SetParameterValue(engine.processor, sh.gain_idx, gain_lin, {});
                    },
                .drag_name = "Filter node"_s,
            });
    }

    auto const projected_adj = [&](DescribedParamValue const& p) {
        return p.info.ProjectValue(
            AdjustedLinearValue(params.values, macro_dests, p.LinearValue(), p.info.index));
    };
    auto const lo_fc_hz = SemitonesToHz(projected_adj(lo_cut_param));
    auto const hi_fc_hz = SemitonesToHz(projected_adj(hi_cut_param));
    auto const lo_gain_db = projected_adj(lo_gain_param);
    auto const hi_gain_db = projected_adj(hi_gain_param);
    auto const lo_base_fc_hz = SemitonesToHz(lo_cut_param.ProjectedValue());
    auto const hi_base_fc_hz = SemitonesToHz(hi_cut_param.ProjectedValue());
    auto const lo_base_gain_db = lo_gain_param.ProjectedValue();
    auto const hi_base_gain_db = hi_gain_param.ProjectedValue();

    filter_graph_draw::DrawResponseCurve(
        imgui,
        viewport_r,
        [&](f32 hz) {
            return LowShelfMagDb(hz, lo_fc_hz, lo_gain_db) + HighShelfMagDb(hz, hi_fc_hz, hi_gain_db);
        },
        [&](f32 hz) {
            return LowShelfMagDb(hz, lo_base_fc_hz, lo_base_gain_db) +
                   HighShelfMagDb(hz, hi_base_fc_hz, hi_base_gain_db);
        },
        freq_info,
        greyed_out);

    for (auto const& sh : shelves) {
        DescribedParamValue const* popup_params[] = {&sh.cutoff_param, &sh.gain_param};
        DrawGrabberHandleAndPopup(
            g,
            {
                .node_pos_viewport = node_pos_for(sh),
                .macro_adjusted_node_pos_viewport = node_pos_for(sh, NodeValues::MacroAdjusted),
                .handle_radius = handle_radius,
                .interaction_id = sh.interaction_id,
                .grabber_window_r = sh.window_r,
                .graph_viewport_r = viewport_r,
                .popup_params = popup_params,
                .interactions = {.horizontal_drag = sh.cutoff_param, .vertical_drag = &sh.gain_param},
                .greyed_out = greyed_out,
                .active_cursor = CursorType::AllArrows,
            });
        DoResetParamsRightClickMenu(g, sh.window_r, sh.interaction_id, Array {sh.cutoff_idx, sh.gain_idx});
    }

    ParamIndex const editor_indices[] = {
        ParamIndex::ReverbLowShelfCutoff,
        ParamIndex::ReverbLowShelfGain,
        ParamIndex::ReverbHighShelfCutoff,
        ParamIndex::ReverbHighShelfGain,
    };
    DoParamTextEditorOverlay(g, viewport_r, editor_indices);
}

// =============================================================================
// Single-cutoff high-pass visualiser, shared by the effects whose only filter control is one
// high-pass cutoff.

static void DoSingleHighpassGraph(GuiState& g,
                                  ParamIndex cutoff_index,
                                  String area_tooltip,
                                  Rect viewport_r,
                                  bool greyed_out) {
    auto& imgui = g.imgui;
    auto& engine = g.engine;
    auto& params = engine.processor.main_params;
    auto const& macro_dests = engine.processor.main_macro_destinations;

    auto const handle_radius = WwToPixels(k_graph_handle_radius);
    auto const grabber_radius = WwToPixels(k_grabber_radius_ww);

    auto push_id = HashInit();
    HashUpdate(push_id, SourceLocationHash());
    HashUpdate(push_id, ToInt(cutoff_index));
    imgui.PushId(push_id);
    DEFER { imgui.PopId(); };

    auto const cutoff_param = params.DescribedValue(cutoff_index);

    filter_graph_draw::DrawBackground(imgui, viewport_r, cutoff_param.info);
    DoFilterGraphAreaTooltip(g, viewport_r, area_tooltip);

    auto const node_pos = [&](NodeValues values = NodeValues::Set) {
        return f32x2 {viewport_r.x + (NodeLinearValue(g, cutoff_param, values) * viewport_r.w),
                      filter_graph_draw::DbToY(0.0f, viewport_r)};
    };

    auto const interaction_id = imgui.MakeId(SourceLocationHash());
    auto const grabber_window_r = MakeGrabberWindowRect(imgui, node_pos(), grabber_radius);

    ParamIndex const moving[] = {cutoff_index};
    RunGrabberDrag(
        g,
        {
            .viewport_r = viewport_r,
            .grabber_window_r = grabber_window_r,
            .interaction_id = interaction_id,
            .node_pos_viewport = node_pos(),
            .moving_params = moving,
            .double_click_target = cutoff_index,
            .y_drag = GrabberYDrag::None,
            .on_drag = [&](f32 x_t, f32) { SetParameterValue(engine.processor, cutoff_index, x_t, {}); },
            .drag_name = "High-pass node"_s,
        });

    auto const cutoff_adj_linear =
        AdjustedLinearValue(params.values, macro_dests, cutoff_param.LinearValue(), cutoff_param.info.index);
    auto const coeffs_for = [&](f32 cutoff_linear) {
        return rbj_filter::Coefficients({
            .type = rbj_filter::Type::HighPass,
            .fs = filter_graph_draw::k_sample_rate,
            .fc = Clamp(cutoff_param.info.ProjectValue(cutoff_linear),
                        15.0f,
                        filter_graph_draw::k_sample_rate * 0.49f),
            .q = 1.0f,
            .peak_gain = 0.0f,
        });
    };
    auto const coeffs = coeffs_for(cutoff_adj_linear);
    auto const base_coeffs = coeffs_for(cutoff_param.LinearValue());

    filter_graph_draw::DrawResponseCurve(
        imgui,
        viewport_r,
        [&](f32 hz) { return rbj_filter::MagnitudeDb(coeffs, hz, filter_graph_draw::k_sample_rate); },
        [&](f32 hz) { return rbj_filter::MagnitudeDb(base_coeffs, hz, filter_graph_draw::k_sample_rate); },
        cutoff_param.info,
        greyed_out);

    DescribedParamValue const* popup_params[] = {&cutoff_param};
    DrawGrabberHandleAndPopup(g,
                              {
                                  .node_pos_viewport = node_pos(),
                                  .macro_adjusted_node_pos_viewport = node_pos(NodeValues::MacroAdjusted),
                                  .handle_radius = handle_radius,
                                  .interaction_id = interaction_id,
                                  .grabber_window_r = grabber_window_r,
                                  .graph_viewport_r = viewport_r,
                                  .popup_params = popup_params,
                                  .interactions = {.horizontal_drag = cutoff_param},
                                  .greyed_out = greyed_out,
                                  .active_cursor = CursorType::HorizontalArrows,
                              });
    DoResetParamsRightClickMenu(g, grabber_window_r, interaction_id, Array {cutoff_index});

    ParamIndex const editor_indices[] = {cutoff_index};
    DoParamTextEditorOverlay(g, viewport_r, editor_indices);
}

void DoConvolutionReverbHighpassGraph(GuiState& g, Rect viewport_r, bool greyed_out) {
    DoSingleHighpassGraph(g,
                          ParamIndex::ConvolutionReverbHighpass,
                          "The high-pass filter applied to the reverb signal."_s,
                          viewport_r,
                          greyed_out);
}

void DoChorusHighpassGraph(GuiState& g, Rect viewport_r, bool greyed_out) {
    DoSingleHighpassGraph(
        g,
        ParamIndex::ChorusHighpass,
        "The high-pass filter applied to the chorused copies. The dry signal is unaffected."_s,
        viewport_r,
        greyed_out);
}

// =============================================================================
// Delay filter visualiser.
//
// The delay's filter is a bandpass: LP at midiToHz(cutoff + radius), HP at midiToHz(cutoff -
// radius), where radius = spread * 8 octaves. We draw the same idealised 4th-order shape used by
// the reverb pre-filter and let the user drag a single centre handle for cutoff plus scroll for
// spread.

void DoDelayFilterGraph(GuiState& g, Rect viewport_r, bool greyed_out) {
    auto& imgui = g.imgui;
    auto& engine = g.engine;
    auto& params = engine.processor.main_params;
    auto const& macro_dests = engine.processor.main_macro_destinations;

    auto const handle_radius = WwToPixels(k_graph_handle_radius);
    auto const grabber_radius = WwToPixels(k_grabber_radius_ww);

    imgui.PushId(SourceLocationHash());
    DEFER { imgui.PopId(); };

    auto const& freq_info = k_param_descriptors[ToInt(ParamIndex::FilterCutoff)];
    filter_graph_draw::DrawBackground(imgui, viewport_r, freq_info);
    DoFilterGraphAreaTooltip(
        g,
        viewport_r,
        "The delay's filter, applied to the repeats each time round the feedback loop."_s);

    auto const cutoff_param = params.DescribedValue(ParamIndex::DelayFilterCutoffSemitones);
    auto const spread_param = params.DescribedValue(ParamIndex::DelayFilterSpread);

    auto const node_pos = [&](NodeValues values = NodeValues::Set) {
        return f32x2 {
            SemitoneCutoffXViewport(viewport_r, freq_info, NodeLinearValue(g, cutoff_param, values)),
            viewport_r.Bottom() - (NodeLinearValue(g, spread_param, values) * viewport_r.h),
        };
    };

    auto const interaction_id = imgui.MakeId(SourceLocationHash());
    auto const grabber_window_r = MakeGrabberWindowRect(imgui, node_pos(), grabber_radius);

    ParamIndex const moving[] = {ParamIndex::DelayFilterCutoffSemitones, ParamIndex::DelayFilterSpread};
    RunGrabberDrag(g,
                   {
                       .viewport_r = viewport_r,
                       .grabber_window_r = grabber_window_r,
                       .interaction_id = interaction_id,
                       .node_pos_viewport = node_pos(),
                       .moving_params = moving,
                       .double_click_target = ParamIndex::DelayFilterCutoffSemitones,
                       .y_drag = GrabberYDrag::Node,
                       .on_drag =
                           [&](f32 x_t, f32 y_t) {
                               SetParameterValue(engine.processor,
                                                 ParamIndex::DelayFilterCutoffSemitones,
                                                 SemitonesFromXt(x_t, freq_info, cutoff_param.info),
                                                 {});
                               SetParameterValue(engine.processor, ParamIndex::DelayFilterSpread, y_t, {});
                           },
                       .drag_name = "Delay filter node"_s,
                   });

    auto const cutoff_adj_sem = cutoff_param.info.ProjectValue(
        AdjustedLinearValue(params.values, macro_dests, cutoff_param.LinearValue(), cutoff_param.info.index));
    auto const spread_adj = spread_param.info.ProjectValue(
        AdjustedLinearValue(params.values, macro_dests, spread_param.LinearValue(), spread_param.info.index));

    auto const magnitude_db = [&](f32 cutoff_sem, f32 spread, f32 hz) {
        constexpr f32 k_spread_octaves = 8;
        auto const radius_sem = spread * k_spread_octaves * 12.0f;
        return LpMagDb(hz, SemitonesToHz(cutoff_sem + radius_sem)) +
               HpMagDb(hz, SemitonesToHz(cutoff_sem - radius_sem));
    };

    filter_graph_draw::DrawResponseCurve(
        imgui,
        viewport_r,
        [&](f32 hz) { return magnitude_db(cutoff_adj_sem, spread_adj, hz); },
        [&](f32 hz) {
            return magnitude_db(cutoff_param.ProjectedValue(), spread_param.ProjectedValue(), hz);
        },
        freq_info,
        greyed_out);

    DescribedParamValue const* popup_params[] = {&cutoff_param, &spread_param};
    DrawGrabberHandleAndPopup(
        g,
        {
            .node_pos_viewport = node_pos(),
            .macro_adjusted_node_pos_viewport = node_pos(NodeValues::MacroAdjusted),
            .handle_radius = handle_radius,
            .interaction_id = interaction_id,
            .grabber_window_r = grabber_window_r,
            .graph_viewport_r = viewport_r,
            .popup_params = popup_params,
            .interactions = {.horizontal_drag = cutoff_param, .vertical_drag = &spread_param},
            .greyed_out = greyed_out,
            .active_cursor = CursorType::AllArrows,
            .tooltip =
                "Click and drag to control the filter. Movement here is just another way to move the knobs beside it."_s,
        });
    DoResetParamsRightClickMenu(
        g,
        grabber_window_r,
        interaction_id,
        Array {ParamIndex::DelayFilterCutoffSemitones, ParamIndex::DelayFilterSpread});

    ParamIndex const editor_indices[] = {
        ParamIndex::DelayFilterCutoffSemitones,
        ParamIndex::DelayFilterSpread,
    };
    DoParamTextEditorOverlay(g, viewport_r, editor_indices);
}

// =============================================================================
// Per-layer EQ graph: 3 bands, one draggable handle per band, summed response.

struct EqBandParams {
    ParamIndex type;
    ParamIndex freq;
    ParamIndex reso;
    ParamIndex gain;
};

static EqBandParams LayerEqBandParams(u8 layer_index, u32 band_idx) {
    auto const lp = [&](LayerParamIndex p) { return ParamIndexFromLayerParamIndex(layer_index, p); };
    switch (band_idx) {
        case 0:
            return {lp(LayerParamIndex::EqType1),
                    lp(LayerParamIndex::EqFreq1),
                    lp(LayerParamIndex::EqResonance1),
                    lp(LayerParamIndex::EqGain1)};
        case 1:
            return {lp(LayerParamIndex::EqType2),
                    lp(LayerParamIndex::EqFreq2),
                    lp(LayerParamIndex::EqResonance2),
                    lp(LayerParamIndex::EqGain2)};
        case 2:
            return {lp(LayerParamIndex::EqType3),
                    lp(LayerParamIndex::EqFreq3),
                    lp(LayerParamIndex::EqResonance3),
                    lp(LayerParamIndex::EqGain3)};
    }
    PanicIfReached();
    return {};
}

static constexpr Array<EqBandParams, k_num_eq_bands> k_effect_eq_band_params = {{
    {ParamIndex::EqType1, ParamIndex::EqFreq1, ParamIndex::EqResonance1, ParamIndex::EqGain1},
    {ParamIndex::EqType2, ParamIndex::EqFreq2, ParamIndex::EqResonance2, ParamIndex::EqGain2},
    {ParamIndex::EqType3, ParamIndex::EqFreq3, ParamIndex::EqResonance3, ParamIndex::EqGain3},
}};

static void
DoEqBandRightClickMenu(GuiState& g, Rect window_r, imgui::Id interaction_id, EqBandParams const& bp) {
    auto const right_click_id = (imgui::Id)(SourceLocationHash() ^ ((u64)ToInt(bp.type) << 8));

    auto const param = g.engine.processor.main_params.DescribedValue(bp.type);
    auto const current_type = param.IntValue<param_values::EqType>();
    auto const type_index = bp.type;
    auto const freq_index = bp.freq;
    auto const reso_index = bp.reso;
    auto const gain_index = bp.gain;

    DoRightClickMenu(
        g,
        {
            .button_id = interaction_id,
            .popup_id = right_click_id,
            .interaction_r = window_r,
            .do_menu_items =
                [current_type, type_index, freq_index, reso_index, gain_index, &g](Box root) {
                    for (auto const i : Range(ToInt(param_values::EqType::Count))) {
                        auto const type_val = (param_values::EqType)i;
                        auto const item = MenuItem(g.builder,
                                                   root,
                                                   {
                                                       .text = param_values::k_eq_type_strings[i],
                                                       .is_selected = type_val == current_type,
                                                   },
                                                   (u64)i);
                        if (item.button_fired && type_val != current_type)
                            SetParameterValue(g.engine.processor, type_index, (f32)i, {});
                    }

                    MenuDivider(g.builder, root);

                    auto const band_modules = k_param_descriptors[ToInt(freq_index)].module_parts;
                    StateSnapshotSection const band_section {EqBandSection {
                        .scope = band_modules[0],
                        .band = (u8)(ToInt(band_modules[2]) - ToInt(ParameterModule::Band1)),
                    }};

                    if (MenuItem(g.builder,
                                 root,
                                 {.text = "Copy Band"_s, .tooltip = "Copy this EQ band's settings"_s})
                            .button_fired) {
                        CopySectionToClipboard(g, band_section);
                    }

                    auto const can_paste_band =
                        g.snapshot_clipboard.HasValue() &&
                        g.snapshot_clipboard->section.tag == StateSnapshotSectionKind::EqBand;

                    if (MenuItem(g.builder,
                                 root,
                                 {.text = "Paste Band"_s,
                                  .tooltip = "Overwrite this EQ band with the previously copied band"_s,
                                  .mode = can_paste_band ? MenuItemOptions::Mode::Active
                                                         : MenuItemOptions::Mode::Disabled})
                            .button_fired &&
                        can_paste_band) {
                        ApplySectionOfState(g.engine,
                                            g.snapshot_clipboard->snapshot,
                                            g.snapshot_clipboard->section,
                                            band_section);
                    }

                    MenuDivider(g.builder, root);

                    if (MenuItem(g.builder, root, {.text = "Reset Value to Default"}).button_fired) {
                        BeginUndoableStep(g.engine, "Reset EQ band"_s);
                        DEFER { EndUndoableStep(g.engine); };
                        SetParameterValue(g.engine.processor,
                                          freq_index,
                                          k_param_descriptors[ToInt(freq_index)].default_linear_value,
                                          {});
                        SetParameterValue(g.engine.processor,
                                          reso_index,
                                          k_param_descriptors[ToInt(reso_index)].default_linear_value,
                                          {});
                        SetParameterValue(g.engine.processor,
                                          gain_index,
                                          k_param_descriptors[ToInt(gain_index)].default_linear_value,
                                          {});
                    }

                    if (auto const pinned = PinnedPresetState(g.engine)) {
                        if (MenuItem(g.builder,
                                     root,
                                     {.text = Format(g.scratch_arena,
                                                     "Reset Value to \"{}\" state",
                                                     pinned->extras.display_name)})
                                .button_fired) {
                            BeginUndoableStep(g.engine, "Reset EQ band"_s);
                            DEFER { EndUndoableStep(g.engine); };
                            SetParameterValue(g.engine.processor,
                                              freq_index,
                                              pinned->LinearParam(freq_index),
                                              {});
                            SetParameterValue(g.engine.processor,
                                              reso_index,
                                              pinned->LinearParam(reso_index),
                                              {});
                            SetParameterValue(g.engine.processor,
                                              gain_index,
                                              pinned->LinearParam(gain_index),
                                              {});
                        }
                    }
                },
        });
}

static void DrawEqBandNumber(GuiState& g,
                             f32x2 node_pos_viewport,
                             Rect graph_viewport_r,
                             f32 handle_radius,
                             u32 band_number,
                             bool greyed_out) {
    g.fonts.Push(ToInt(FontType::Heading3));
    DEFER { g.fonts.Pop(); };

    auto const size = WwToPixels(k_font_heading3_size);
    // Clears the halo that's drawn around a hovered handle.
    auto const distance_from_node = handle_radius * 1.8f;

    auto const above_y = node_pos_viewport.y - distance_from_node - size;
    auto const fits_above = above_y >= graph_viewport_r.y;

    g.imgui.draw_list->AddTextInRect(
        g.imgui.ViewportRectToWindowRect({
            .x = Clamp(node_pos_viewport.x - (size / 2), graph_viewport_r.x, graph_viewport_r.Right() - size),
            .y = fits_above ? above_y : node_pos_viewport.y + distance_from_node,
            .w = size,
            .h = size,
        }),
        ToU32(greyed_out ? k_graph_highlight_greyed_out_col : k_glass_text_col),
        Format(g.scratch_arena, "{}", band_number),
        {.justification = TextJustification::Centred});
}

static void DoEqGraphImpl(GuiState& g,
                          ParamIndex on_param,
                          Span<EqBandParams const> band_params,
                          EqSpectrumDisplayState& spectrum,
                          EqSpectrumTaps& spectrum_taps,
                          Rect viewport_r,
                          bool greyed_out,
                          String description) {
    auto& imgui = g.imgui;
    auto& engine = g.engine;
    auto& params = engine.processor.main_params;
    auto const& macro_dests = engine.processor.main_macro_destinations;

    auto const handle_radius = WwToPixels(k_graph_handle_radius);
    auto const grabber_radius = WwToPixels(k_grabber_radius_ww);

    auto push_id = HashInit();
    HashUpdate(push_id, SourceLocationHash());
    HashUpdate(push_id, ToInt(band_params[0].freq));
    imgui.PushId(push_id);
    DEFER { imgui.PopId(); };

    auto const& freq_info = k_param_descriptors[ToInt(band_params[0].freq)];

    filter_graph_draw::DrawBackground(imgui, viewport_r, freq_info);
    DoEqSpectrum(g, spectrum, spectrum_taps, viewport_r, freq_info, greyed_out);
    DoFilterGraphAreaTooltip(g, viewport_r, description);

    struct Band {
        EqBandParams params;
        rbj_filter::Coeffs coeffs;
        rbj_filter::Coeffs base_coeffs;
        u32 num_stages;
        bool uses_gain;
        imgui::Id interaction_id;
        Rect window_r;
    };
    Array<Band, k_num_eq_bands> bands {};

    // Handle Y reflects the *base* (user-set) gain so it doesn't drift while macros modulate the curve.
    auto const node_pos_for = [&](Band const& b, NodeValues values = NodeValues::Set) {
        auto const freq_param = params.DescribedValue(b.params.freq);
        auto const gain_param = params.DescribedValue(b.params.gain);
        return f32x2 {
            viewport_r.x + (NodeLinearValue(g, freq_param, values) * viewport_r.w),
            b.uses_gain ? filter_graph_draw::DbToY(
                              gain_param.info.ProjectValue(NodeLinearValue(g, gain_param, values)),
                              viewport_r)
                        : filter_graph_draw::DbToY(0.0f, viewport_r),
        };
    };

    for (auto const band_idx : Range(k_num_eq_bands)) {
        auto& b = bands[band_idx];
        b.params = band_params[band_idx];

        auto const freq_param = params.DescribedValue(b.params.freq);
        auto const reso_param = params.DescribedValue(b.params.reso);
        auto const gain_param = params.DescribedValue(b.params.gain);
        auto const type_param = params.DescribedValue(b.params.type);

        auto const eq_type = type_param.IntValue<param_values::EqType>();
        b.uses_gain = param_values::EqTypeUsesGain(eq_type);
        b.num_stages = EqTypeStageCount(eq_type);

        auto const coeffs_for = [&](f32 freq_linear, f32 reso_linear, f32 gain_linear) {
            return rbj_filter::Coefficients({
                .type = EqTypeToRbjType(eq_type),
                .fs = filter_graph_draw::k_sample_rate,
                .fc = Clamp(freq_param.info.ProjectValue(freq_linear),
                            15.0f,
                            filter_graph_draw::k_sample_rate * 0.49f),
                .q = rbj_filter::EqResonanceToQ(reso_linear),
                .peak_gain = gain_param.info.ProjectValue(gain_linear),
            });
        };
        b.coeffs = coeffs_for(
            AdjustedLinearValue(params.values, macro_dests, freq_param.LinearValue(), freq_param.info.index),
            AdjustedLinearValue(params.values, macro_dests, reso_param.LinearValue(), reso_param.info.index),
            AdjustedLinearValue(params.values, macro_dests, gain_param.LinearValue(), gain_param.info.index));
        b.base_coeffs =
            coeffs_for(freq_param.LinearValue(), reso_param.LinearValue(), gain_param.LinearValue());

        b.interaction_id = imgui.MakeId(SourceLocationHash() + band_idx);
        b.window_r = MakeGrabberWindowRect(imgui, node_pos_for(b), grabber_radius);
    }

    for (auto const band_idx : Range(k_num_eq_bands)) {
        auto const& b = bands[band_idx];
        auto const reso_param = params.DescribedValue(b.params.reso);
        auto const gain_param = params.DescribedValue(b.params.gain);

        ParamIndex const moving_with_gain[] = {b.params.freq, b.params.gain};
        ParamIndex const moving_no_gain[] = {b.params.freq, b.params.reso};
        RunGrabberDrag(g,
                       {
                           .viewport_r = viewport_r,
                           .grabber_window_r = b.window_r,
                           .interaction_id = b.interaction_id,
                           .node_pos_viewport = node_pos_for(b),
                           .moving_params = b.uses_gain ? Span<ParamIndex const> {moving_with_gain}
                                                        : Span<ParamIndex const> {moving_no_gain},
                           .double_click_target = b.params.freq,
                           .y_drag = b.uses_gain ? GrabberYDrag::Node : GrabberYDrag::Offset,
                           .y_offset_base = reso_param.LinearValue(),
                           .on_drag =
                               [&](f32 x_t, f32 y_t) {
                                   SetParameterValue(engine.processor, b.params.freq, x_t, {});
                                   if (b.uses_gain) {
                                       auto const new_gain_db = MapFrom01(y_t,
                                                                          filter_graph_draw::k_min_db,
                                                                          filter_graph_draw::k_max_db);
                                       auto const gain_linear =
                                           gain_param.info.LineariseValue(new_gain_db, true).ValueOr(0.0f);
                                       SetParameterValue(engine.processor, b.params.gain, gain_linear, {});
                                   } else {
                                       SetParameterValue(engine.processor, b.params.reso, y_t, {});
                                   }
                               },
                           .drag_name = "EQ band node"_s,
                           .on_param = on_param,
                       });

        DoScrollResonance(g, b.interaction_id, b.window_r, b.params.reso, reso_param.LinearValue());

        DoEqBandRightClickMenu(g, b.window_r, b.interaction_id, b.params);
    }

    auto const summed_magnitude_db = [&](f32 hz, bool use_base_values) {
        f32 db = 0;
        for (auto const& b : bands)
            db += (f32)b.num_stages * rbj_filter::MagnitudeDb(use_base_values ? b.base_coeffs : b.coeffs,
                                                              hz,
                                                              filter_graph_draw::k_sample_rate);
        return db;
    };

    filter_graph_draw::DrawResponseCurve(
        imgui,
        viewport_r,
        [&](f32 hz) { return summed_magnitude_db(hz, false); },
        [&](f32 hz) { return summed_magnitude_db(hz, true); },
        freq_info,
        greyed_out);

    for (auto const [band_idx, b] : Enumerate<u32>(bands)) {
        auto const freq_param = params.DescribedValue(b.params.freq);
        auto const gain_param = params.DescribedValue(b.params.gain);
        auto const reso_param = params.DescribedValue(b.params.reso);
        DescribedParamValue const* popup_params_with_gain[] = {&freq_param, &gain_param, &reso_param};
        DescribedParamValue const* popup_params_without_gain[] = {&freq_param, &reso_param};
        auto const popup_params = b.uses_gain ? Span<DescribedParamValue const*> {popup_params_with_gain}
                                              : Span<DescribedParamValue const*> {popup_params_without_gain};
        DrawGrabberHandleAndPopup(
            g,
            {
                .node_pos_viewport = node_pos_for(b),
                .macro_adjusted_node_pos_viewport = node_pos_for(b, NodeValues::MacroAdjusted),
                .handle_radius = handle_radius,
                .interaction_id = b.interaction_id,
                .grabber_window_r = b.window_r,
                .graph_viewport_r = viewport_r,
                .popup_params = popup_params,
                .interactions = {.horizontal_drag = freq_param,
                                 .vertical_drag = b.uses_gain ? &gain_param : &reso_param,
                                 .scroll = &reso_param},
                .greyed_out = greyed_out,
                .active_cursor = CursorType::AllArrows,
                .value_popup_heading = Format(g.scratch_arena, "Band {}", band_idx + 1),
                .tooltip =
                    "Click and drag to control the EQ band. Movement here is just another way to move the band's knobs."_s,
            });
        OverlayMacroDestinationRegion(g, b.window_r, b.params.freq);
    }

    // Drawn after all of the handles so that a nearby handle doesn't cover a number.
    for (auto const [band_idx, b] : Enumerate<u32>(bands))
        DrawEqBandNumber(g, node_pos_for(b), viewport_r, handle_radius, band_idx + 1, greyed_out);

    Array<ParamIndex, k_num_eq_bands * 4> editor_indices;
    {
        usize idx = 0;
        for (auto const& b : bands) {
            editor_indices[idx++] = b.params.freq;
            editor_indices[idx++] = b.params.reso;
            editor_indices[idx++] = b.params.gain;
            editor_indices[idx++] = b.params.type;
        }
    }
    DoParamTextEditorOverlay(g, viewport_r, editor_indices);
}

void DoEqGraph(GuiState& g, u8 layer_index, Rect viewport_r, bool greyed_out) {
    Array<EqBandParams, k_num_eq_bands> bands {};
    for (auto const i : Range(k_num_eq_bands))
        bands[i] = LayerEqBandParams(layer_index, i);
    DoEqGraphImpl(
        g,
        ParamIndexFromLayerParamIndex(layer_index, LayerParamIndex::EqOn),
        bands,
        g.layer_eq_spectrums[layer_index],
        g.engine.processor.layer_processors[layer_index].eq_spectrum_taps,
        viewport_r,
        greyed_out,
        "The combined response of this layer's three EQ bands. Behind it is the live sound: the filled shape is after the EQ, the faint line is before it. Drag a band's handle to move it, scroll over it to change its Resonance, or right-click it to change its type or copy and paste the whole band."_s);
}

void DoEffectEqGraph(GuiState& g, Rect viewport_r, bool greyed_out) {
    DoEqGraphImpl(
        g,
        ParamIndex::EqOn,
        k_effect_eq_band_params,
        g.effect_eq_spectrum,
        g.engine.processor.eq.spectrum_taps,
        viewport_r,
        greyed_out,
        "The combined response of the EQ's three bands. Behind it is the live sound: the filled shape is after the EQ, the faint line is before it. Drag a band's handle to move it, scroll over it to change its Resonance, or right-click it to change its type or copy and paste the whole band."_s);
}
