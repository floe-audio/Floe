// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "gui/debug/gui_developer_panel.hpp"

#include "foundation/foundation.hpp"

#include "common_infrastructure/final_binary_type.hpp"

#include "engine/engine.hpp"
#include "gui/debug/gui_developer_panel.hpp"
#include "gui_framework/colours.hpp"
#include "gui_framework/fonts.hpp"
#include "gui_framework/gui_imgui.hpp"

// This code works, but should not be the model for new code. It has some messy design:
// - Inflexible incrementing y-position layout rather than something more comprehensive such as the
//   GuiBuilder.
// - Inconsistent hard-coded style.
// - Very little use of scalable window-width sizes, instead using pixels.

bool DoBasicTextButton(imgui::Context& imgui, imgui::ButtonConfig cfg, Rect r, imgui::Id id, String str) {
    r = imgui.RegisterAndConvertRect(r);
    bool const clicked = imgui.ButtonBehaviour(r, id, cfg);

    u32 col = 0xffd5d5d5;
    if (imgui.IsHot(id)) col = 0xfff0f0f0;
    if (imgui.IsActive(id, cfg.mouse_button)) col = 0xff808080;
    imgui.draw_list->AddRectFilled(r.Min(), r.Max(), col);

    auto const font_size = imgui.draw_list->fonts.Current()->font_size;
    auto const pad = (f32)GuiIo().in.window_size.width / 200.0f;
    imgui.draw_list->AddText(f32x2 {r.x + pad, r.y + (r.h / 2 - font_size / 2)}, 0xff000000, str);

    return clicked;
}

f32 DoBasicWhiteText(imgui::Context& imgui, Rect r, String str) {
    r = imgui.RegisterAndConvertRect(r);
    auto const vp_w = imgui.CurrentVpWidth();
    auto const size = imgui.draw_list->fonts.CalcTextSize(str, {.wrap_width = vp_w});
    imgui.draw_list->AddTextInRect(r, 0xffffffff, str, {.wrap_width = vp_w});
    return size.y;
}

f32 const k_item_h = 19;

static void DrawDevGuiTextButton(imgui::Context const& imgui, Rect r, imgui::Id id, String str, bool state) {
    imgui.draw_list->AddRectFilled(r, ({
                                       u32 c = 0xffd5d5d5;
                                       if (imgui.IsHot(id)) c = 0xfff0f0f0;
                                       if (imgui.IsActive(id, MouseButton::Left)) c = 0xff808080;
                                       if (state) c = 0xff808080;
                                       c;
                                   }));

    auto const font_size = imgui.draw_list->fonts.Current()->font_size;
    imgui.draw_list->AddText(f32x2 {r.x + WwToPixels(4.0f), r.y + (r.h / 2 - font_size / 2)},
                             0xff000000,
                             str);
}

static void DevGuiReset(DeveloperPanel& g) { g.y_pos = 0; }

static Rect DevGuiGetFullR(DeveloperPanel& g) {
    return Rect {.x = 0, .y = g.y_pos, .w = g.imgui.CurrentVpWidth(), .h = k_item_h - 1};
}

static Rect DevGuiGetLeftR(DeveloperPanel& g) {
    return Rect {.x = 0, .y = g.y_pos, .w = g.imgui.CurrentVpWidth() / 2, .h = k_item_h - 1};
}

static Rect DevGuiGetRightR(DeveloperPanel& g) {
    auto w = g.imgui.CurrentVpWidth() / 2;
    return Rect {.x = w, .y = g.y_pos, .w = w, .h = k_item_h - 1};
}

static void DevGuiIncrementPos(DeveloperPanel& g, f32 size = 0) { g.y_pos += (size != 0) ? size : k_item_h; }

template <typename... Args>
static void DevGuiText(DeveloperPanel& g, String format, Args const&... args) {
    g.y_pos +=
        DoBasicWhiteText(g.imgui, DevGuiGetFullR(g), fmt::Format(g.imgui.scratch_arena, format, args...));
}

static bool DevGuiButton(DeveloperPanel& g, String button_text, String label) {
    DoBasicWhiteText(g.imgui, DevGuiGetLeftR(g), label);

    auto const r = g.imgui.RegisterAndConvertRect(DevGuiGetRightR(g));
    auto const id = g.imgui.MakeId(button_text);
    auto const clicked = g.imgui.ButtonBehaviour(r, id, imgui::ButtonConfig {});
    DrawDevGuiTextButton(g.imgui, r, id, button_text, false);

    DevGuiIncrementPos(g);

    return clicked;
}

static void DrawDevGuiViewportBackground(imgui::Context const& imgui) {
    auto const r = imgui.curr_viewport->unpadded_bounds;
    imgui.draw_list->AddRectFilled(r, 0xff202020);
}

static void DrawDevGuiScrollbars(imgui::Context const& imgui, imgui::ViewportScrollbars const& bars) {
    for (auto const& b : bars) {
        if (!b) continue;
        imgui.draw_list->AddRectFilled(b->strip, 0xff404040);
        u32 col = 0xffe5e5e5;
        if (imgui.IsHot(b->id))
            col = 0xffffffff;
        else if (imgui.IsActive(b->id, MouseButton::Left))
            col = 0xffb5b5b5;
        imgui.draw_list->AddRectFilled(b->handle, col);
    }
}

static imgui::ViewportConfig DevGuiViewport() {
    return {
        .draw_background = DrawDevGuiViewportBackground,
        .draw_scrollbars = DrawDevGuiScrollbars,
        .padding = {.lrtb = 4},
        .scrollbar_padding = 4,
        .scrollbar_width = 8,
    };
}

static void DoImGuiInspector(DeveloperPanel& g, Rect r) {
    g.imgui.BeginViewport(DevGuiViewport(), r, "text-viewport");
    DEFER { g.imgui.EndViewport(); };

    DevGuiReset(g);

    static bool debug_ids = true;
    static bool debug_popup = true;
    static bool debug_viewports = true;

    if (DevGuiButton(g, "Toggle Registered Widget Overlay", "Toggle Overlay"))
        g.imgui.debug_show_register_widget_overlay = !g.imgui.debug_show_register_widget_overlay;

    static bool debug_general = true;

    if (DevGuiButton(g, debug_general ? "Hide General" : "Show General", "General"))
        debug_general = !debug_general;

    if (debug_general) {
        GuiIo().out.wants.text_input = true;

        auto const& in = GuiIo().in;
        DevGuiText(g, "Update: {}", in.update_count);
        DevGuiText(g, "Key shift: {}", in.modifiers.Get(ModifierKey::Shift));
        DevGuiText(g, "Key ctrl: {}", in.modifiers.Get(ModifierKey::Ctrl));
        DevGuiText(g, "Key modifier: {}", in.modifiers.Get(ModifierKey::Modifier));
        DevGuiText(g, "Key alt: {}", in.modifiers.Get(ModifierKey::Alt));
        DevGuiText(g, "Time: {}", in.current_time.Raw());
        DevGuiText(g, "Window size: {}, {}", in.window_size.width, in.window_size.height);
        DevGuiText(g, "Widgets: {}", GuiIo().out.mouse_tracked_rects.size);

        DevGuiIncrementPos(g, k_item_h);

        DevGuiText(g, "Timers:");
        for (auto [id, time, hash] : GuiIo().out.timed_wakeups)
            DevGuiText(g, "ID: {x}, Time: {}", id, time.Raw());
    }

    if (DevGuiButton(g, debug_ids ? "Hide IDs" : "Show IDs", "IDs")) debug_ids = !debug_ids;

    if (debug_ids) {
        DevGuiText(g, "Active ID: {}", g.imgui.GetActive());
        DevGuiText(g, "Hot ID: {}", g.imgui.GetHot());
        DevGuiText(g, "Hovered ID: {}", g.imgui.GetHovered());
        DevGuiText(g, "TextInput ID: {}", g.imgui.GetTextInput());
    }

    if (DevGuiButton(g, debug_popup ? "Hide Popups" : "Show Popups", "Popups")) debug_popup = !debug_popup;

    if (debug_popup) DevGuiText(g, "Persistent popups: {}", g.imgui.open_popups.size);

    if (DevGuiButton(g, debug_viewports ? "Hide Viewports" : "Show Viewports", "Viewports"))
        debug_viewports = !debug_viewports;

    auto const hov = g.imgui.hovered_viewport;
    if (debug_viewports && hov) {
        DevGuiText(g, "Hovered ID: {}", hov->id);
        DevGuiText(g, "Hovered name: {}", (String)hov->debug_name);
        DevGuiText(g, "Hovered root: {}", hov->root_viewport->id);

        DevGuiText(g, "Hovered padding lr: {}, tb: {}", hov->cfg.padding.lr, hov->cfg.padding.tb);

        DevGuiText(g, "Hovered creator ID: {}", hov->creator_of_this_popup_menu);

        DevGuiText(g,
                   "Hovered size: {.1} {.1} {.1} {.1}",
                   hov->unpadded_bounds.x,
                   hov->unpadded_bounds.y,
                   hov->unpadded_bounds.w,
                   hov->unpadded_bounds.h);
        DevGuiText(g,
                   "Hovered scrollbar padding: {}, width: {}",
                   hov->cfg.scrollbar_padding,
                   hov->cfg.scrollbar_width);

        {
            DynamicArray<char> buf {g.imgui.scratch_arena};
            auto const& f = hov->cfg;

            switch (f.mode) {
                case imgui::ViewportMode::Contained: break;
                case imgui::ViewportMode::Floating: dyn::AppendSpan(buf, "floating "); break;
                case imgui::ViewportMode::Modal: dyn::AppendSpan(buf, "modal "); break;
                case imgui::ViewportMode::PopupMenu: dyn::AppendSpan(buf, "popup "); break;
            }
            switch (f.positioning) {
                case imgui::ViewportPositioning::ParentRelative: break;
                case imgui::ViewportPositioning::WindowAbsolute:
                    dyn::AppendSpan(buf, "window_absolute ");
                    break;
                case imgui::ViewportPositioning::AutoPosition: dyn::AppendSpan(buf, "auto_position "); break;
                case imgui::ViewportPositioning::WindowCentred:
                    dyn::AppendSpan(buf, "window_centred ");
                    break;
            }
            if (f.auto_size[0]) dyn::AppendSpan(buf, "auto_width ");
            if (f.auto_size[1]) dyn::AppendSpan(buf, "auto_height ");
            for (auto const i : Range(2uz)) {
                switch (f.scrollbar_visibility[i]) {
                    case imgui::ViewportScrollbarVisibility::Auto:
                        fmt::Append(buf, "scrollbar[{}]=auto", i);
                        break;
                    case imgui::ViewportScrollbarVisibility::Never:
                        fmt::Append(buf, "scrollbar[{}]=never", i);
                        break;
                    case imgui::ViewportScrollbarVisibility::Always:
                        fmt::Append(buf, "scrollbar[{}]=always", i);
                        break;
                }
            }

            if (f.scrollbar_inside_padding) dyn::AppendSpan(buf, "scrollbar_inside_padding ");

            DevGuiText(g, "Hovered flags: {}", (String)buf);
        }
    }
}

static void DoAudioDebugPanel(DeveloperPanel& g, Rect r) {
    g.imgui.BeginViewport(DevGuiViewport(), r, "inspector-audio");
    DEFER { g.imgui.EndViewport(); };

    DevGuiReset(g);

    DevGuiText(g,
               "Voices: {}",
               g.engine.processor.voice_pool.num_active_voices.Load(LoadMemoryOrder::Relaxed));
    DevGuiText(g, "Master Audio Processing: {}", g.engine.processor.fx_need_another_frame_of_processing);

    DevGuiText(
        g,
        "State diff: {}",
        String {g.engine.state_change_description_buffer.data, g.engine.state_change_description_size});

    // NOTE: not really thread-safe to access engine.processor but it's fine for this debug UI.
    auto const max_ms = (f32)g.engine.processor.audio_processing_context.process_block_size_max /
                        g.engine.processor.audio_processing_context.sample_rate * 1000.0f;
    DevGuiText(g,
               "FS: {} Block: {} Max MS Allowed: {.3}",
               g.engine.processor.audio_processing_context.sample_rate,
               g.engine.processor.audio_processing_context.process_block_size_max,
               max_ms);
}

static bool g_show_dev_gui = false;
static bool g_show_dev_gui_on_left = true;

static void DoCommandPanel(DeveloperPanel& g, Rect r) {
    g.imgui.BeginViewport(DevGuiViewport(), r, "commands");
    DEFER { g.imgui.EndViewport(); };

    DevGuiReset(g);

    if (DevGuiButton(g, "Show Dev GUI", "Show : F1")) {
        g_show_dev_gui = !g_show_dev_gui;
        GuiIo().out.IncreaseUpdateInterval(GuiFrameOutput::UpdateInterval::ImmediatelyUpdate);
    }
    if (DevGuiButton(g, "Dev GUI Left", "Dev GUI position left: F2")) {
        g_show_dev_gui_on_left = !g_show_dev_gui_on_left;
        GuiIo().out.IncreaseUpdateInterval(GuiFrameOutput::UpdateInterval::ImmediatelyUpdate);
    }
    if (DevGuiButton(g, "Take Screenshot", "Save Screenshot: F3")) {
        auto const& in = GuiIo().in;
        GuiIo().out.request_screenshot = GuiFrameOutput::ScreenshotRequest {
            .rect = Rect {.xywh {0, 0, (f32)in.window_size.width, (f32)in.window_size.height}},
        };
    }
}

void DoDeveloperPanel(DeveloperPanel& g) {
    if constexpr (PRODUCTION_BUILD) return;

    GuiIo().out.wants.keyboard_keys.Set(ToInt(KeyCode::F1));
    GuiIo().out.wants.keyboard_keys.Set(ToInt(KeyCode::F2));
    GuiIo().out.wants.keyboard_keys.Set(ToInt(KeyCode::F3));

    if (GuiIo().in.Key(KeyCode::F1).presses.size) {
        g_show_dev_gui = !g_show_dev_gui;
        GuiIo().out.IncreaseUpdateInterval(GuiFrameOutput::UpdateInterval::ImmediatelyUpdate);
    }

    if (g_final_binary_type != FinalBinaryType::Standalone && GuiIo().in.Key(KeyCode::F3).presses.size) {
        auto const& in = GuiIo().in;
        GuiIo().out.request_screenshot = GuiFrameOutput::ScreenshotRequest {
            .rect = Rect {.xywh {0, 0, (f32)in.window_size.width, (f32)in.window_size.height}},
        };
    }

    if (g_show_dev_gui) {
        if (GuiIo().in.Key(KeyCode::F2).presses.size) {
            g_show_dev_gui_on_left = !g_show_dev_gui_on_left;
            GuiIo().out.IncreaseUpdateInterval(GuiFrameOutput::UpdateInterval::ImmediatelyUpdate);
        }

        auto const half_w = (f32)(int)(g.imgui.CurrentVpWidth() / 2);
        g.imgui.BeginViewport(
            {
                .mode = imgui::ViewportMode::Floating,
                .positioning = imgui::ViewportPositioning::WindowAbsolute,
                .scrollbar_visibility = imgui::ViewportScrollbarVisibility::Never,
                .z_order = 200,
            },
            (g_show_dev_gui_on_left) ? Rect {.xywh {half_w + 1, 0, half_w - 1, g.imgui.CurrentVpHeight()}}
                                     : Rect {.xywh {0, 0, half_w - 1, g.imgui.CurrentVpHeight()}},
            "whole-dev-gui");
        DEFER { g.imgui.EndViewport(); };

        static String const tab_text[] = {
            "Commands",
            "Audio",
            "UI Inspect",
        };
        static auto const num_tabs = ArraySize(tab_text);
        static usize selected_tab = 0;
        auto const tab_h = g.imgui.draw_list->fonts.Current()->font_size * 2;
        for (auto const i : Range(num_tabs)) {
            auto const third = g.imgui.CurrentVpWidth() / (f32)num_tabs;
            bool v = i == selected_tab;
            auto const id = g.imgui.MakeId(tab_text[i]);
            if (({
                    auto const r = g.imgui.RegisterAndConvertRect({.xywh {(f32)i * third, 0, third, tab_h}});
                    auto const changed = g.imgui.ToggleButtonBehaviour(r, id, imgui::ButtonConfig {}, v);
                    DrawDevGuiTextButton(g.imgui, r, id, tab_text[i], v);
                    changed;
                })) {
                selected_tab = i;
            }
        }
        Rect const selected_r = {
            .xywh {0, tab_h, g.imgui.CurrentVpWidth(), g.imgui.CurrentVpHeight() - tab_h}};
        switch (selected_tab) {
            case 0: DoCommandPanel(g, selected_r); break;
            case 1: DoAudioDebugPanel(g, selected_r); break;
            case 2: DoImGuiInspector(g, selected_r); break;
            default: PanicIfReached();
        }
    }
}
