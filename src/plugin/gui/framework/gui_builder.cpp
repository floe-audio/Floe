// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "gui_builder.hpp"

#include "base/diagnostics/tracy_wrapped.hpp"

#include "gui/framework/fonts.hpp"
#include "image.hpp"

constexpr u32 k_auto_hot_white_overlay = Hsla(k_highlight_hue, 35, 70, 20);
constexpr u32 k_auto_active_white_overlay = Hsla(k_highlight_hue, 35, 70, 38);

static f32 HeightOfWrappedText(GuiBuilder& builder, layout::Id id, f32 width) {
    if (auto const t_ptr = builder.state->word_wrapped_texts.Find(id)) {
        auto const& t = *t_ptr;
        return t.font->CalcTextSize(t.text,
                                    {
                                        .font_size = t.font_size,
                                        .max_width = FLT_MAX,
                                        .wrap_width = width,
                                    })[1];
    }
    return 0;
}

static imgui::ViewportConfig ConvertViewportConfigWwToPixels(imgui::ViewportConfig c) {
    c.padding = {.lrtb = WwToPixels(c.padding.lrtb)};
    // Whole pixels so the content edge (rounded by the layout) and the scrollbar strip (ceiled) agree.
    c.scrollbar_width = Round(WwToPixels(c.scrollbar_width));
    c.scrollbar_padding = c.scrollbar_padding > 0 ? Max(2.0f, Round(WwToPixels(c.scrollbar_padding))) : 0;
    c.scroll_line_size = WwToPixels(c.scroll_line_size);
    c.scroll_button_size = WwToPixels(c.scroll_button_size);
    return c;
}

static void Run(GuiBuilder& builder, GuiBuilder::CurrentViewportState* state) {
    if (!state) return;

    ZoneScoped;
    // If the panel is the first panel of this current builder, we can just use the
    // given rectangle if there is one.
    auto const rect = state->rect.OrElse([&]() { return state->cfg.bounds.Get<Rect>(); });

    builder.imgui.BeginViewport(ConvertViewportConfigWwToPixels(state->cfg.viewport_config),
                                state->cfg.imgui_id,
                                rect,
                                state->cfg.debug_name);

    if (state->cfg.viewport_config.positioning != imgui::ViewportPositioning::AutoPosition)
        builder.imgui.SetViewportMinimumAutoSize(rect.size);

    {
        auto const initial_state = builder.state;
        builder.state = state;
        DEFER { builder.state = initial_state; };

        state->viewport_cache = {
            .is_auto_sized = Any(builder.imgui.curr_viewport->cfg.auto_size),
            .draw_list = builder.imgui.draw_list,
            .pixels_per_ww = GuiIo().in.pixels_per_ww,
        };

        // Load/save the box count from last frame to reduce chances of needing reallocations.
        if (auto prev = builder.prev_box_counts.Find(state->cfg.imgui_id)) {
            state->boxes.Reserve(builder.arena, *prev);
            layout::ReserveItemsCapacity(state->layout, builder.arena, *prev);
        }
        DEFER {
            builder.prev_box_counts.FindOrInsert(state->cfg.imgui_id, 0).element.data =
                (u32)state->boxes.size;
        };

        {
            ZoneNamedN(prof1, "Builder: create layout", true);
            state->cfg.run(builder);
        }

        state->layout.item_height_from_width_calculation = [&builder](layout::Id id, f32 width) {
            return HeightOfWrappedText(builder, id, width);
        };

        {
            ZoneNamedN(prof2, "Builder: calculate layout", true);
            layout::RunContext(state->layout);
        }

        {
            ZoneNamedN(prof3, "Builder: handle input and render", true);
            state->pass = GuiBuilderPass::HandleInputAndRender;
            state->cfg.run(builder);
        }
    }

    // Fill in the rect of new panels. New panels can be identified because they have no rect.
    for (auto p = state->first_child; p != nullptr; p = p->next) {
        if (p->rect) continue;

        p->rect = ({
            Rect r {};
            switch (p->cfg.bounds.tag) {
                case BoxViewportConfig::BoundsType::Box: {
                    r = layout::GetRect(state->layout, p->cfg.bounds.Get<Box>().layout_id);
                    switch (p->cfg.viewport_config.positioning) {
                        case imgui::ViewportPositioning::ParentRelative: break;
                        case imgui::ViewportPositioning::WindowAbsolute:
                        case imgui::ViewportPositioning::AutoPosition:
                        case imgui::ViewportPositioning::WindowCentred:
                            r.pos = builder.imgui.ViewportPosToWindowPos(r.pos);
                            break;
                    }
                    break;
                }
                case BoxViewportConfig::BoundsType::Rect: r = p->cfg.bounds.Get<Rect>(); break;
            }
            if (p->cfg.viewport_config.positioning != imgui::ViewportPositioning::WindowCentred)
                ASSERT(All(r.size > 0));
            r;
        });
    }

    for (auto p = state->first_child; p != nullptr; p = p->next)
        Run(builder, p);

    builder.imgui.EndViewport();
}

void BeginFrame(GuiBuilder& builder, GuiBuilder::Config const& config) { builder.config = config; }

void DoBoxViewport(GuiBuilder& builder, BoxViewportConfig const& config) {
    if (builder.state) {
        if (builder.IsInputAndRenderPass()) {
            auto s = builder.arena.New<GuiBuilder::CurrentViewportState>(
                GuiBuilder::CurrentViewportState {.cfg = config});
            if (config.bounds.tag == BoxViewportConfig::BoundsType::Box) {
                s->cfg.run = config.run.CloneObject(builder.arena);
                s->cfg.viewport_config = s->cfg.viewport_config.Clone(builder.arena);
                if (builder.state->first_child) {
                    for (auto q = builder.state->first_child; q; q = q->next)
                        if (!q->next) {
                            q->next = s;
                            break;
                        }
                } else
                    builder.state->first_child = s;
            } else {
                if (auto r = s->cfg.bounds.TryGetMut<Rect>()) r->Integerise();
                Run(builder, s);
            }
        }
    } else {
        auto s = builder.arena.New<GuiBuilder::CurrentViewportState>(
            GuiBuilder::CurrentViewportState {.cfg = config});
        if (auto r = s->cfg.bounds.TryGetMut<Rect>()) r->Integerise();
        Run(builder, s);
    }
}

static f32x2 AlignWithin(Rect container, f32x2 size, TextJustification justification) {
    f32x2 result = container.Min();
    if (justification & TextJustification::HorizontallyCentred)
        result.x += (container.w - size.x) / 2;
    else if (justification & TextJustification::Right)
        result.x += container.w - size.x;

    if (justification & TextJustification::VerticallyCentred)
        result.y += (container.h - size.y) / 2;
    else if (justification & TextJustification::Bottom)
        result.y += container.h - size.y;

    return result;
}

static String ResolveTooltipString(TooltipString const& tooltip_str) {
    switch (tooltip_str.tag) {
        case TooltipStringType::None: PanicIfReached();
        case TooltipStringType::Function: return tooltip_str.Get<FunctionRef<String()>>()();
        case TooltipStringType::String: return tooltip_str.Get<String>();
    }
    return {};
}

bool Tooltip(GuiBuilder& builder, imgui::Id id, Rect rect_in_window_coords, TooltipArgs const& args) {
    ZoneScoped;
    if (auto const element = builder.imgui.FindInteractiveElement(id)) {
        auto& arena = builder.imgui.interactive_elements_arena;
        if (args.tooltip.tag != TooltipStringType::None && !element->tooltip.size)
            element->tooltip = arena.Clone(ResolveTooltipString(args.tooltip));
        if (args.value_popup.tag != TooltipStringType::None && !element->value.size)
            element->value = arena.Clone(ResolveTooltipString(args.value_popup));
    }

    auto const has_value_popup = args.value_popup.tag != TooltipStringType::None;
    auto const has_tooltip = builder.config.show_tooltips && args.tooltip.tag != TooltipStringType::None;
    if (!has_value_popup && !has_tooltip) return false;

    auto const opacities =
        builder.imgui.TooltipBehaviour(rect_in_window_coords, id, args.value_popup_delay_secs);
    auto const value_popup_opacity = ({
        f32 o = opacities.immediate;
        if (!builder.config.instant_value_popups && !builder.imgui.IsActive(id) &&
            !builder.imgui.WasJustDeactivated(id))
            o = opacities.delayed;
        o;
    });
    auto const value_popup =
        has_value_popup && value_popup_opacity > 0 ? ResolveTooltipString(args.value_popup) : String {};
    auto const tooltip =
        has_tooltip && opacities.delayed > 0 ? ResolveTooltipString(args.tooltip) : String {};
    if (!value_popup.size && !tooltip.size) return false;

    builder.config.draw_tooltip(builder.imgui,
                                builder.fonts,
                                {
                                    .r = rect_in_window_coords,
                                    .avoid_r = args.avoid_r.ValueOr(rect_in_window_coords),
                                    .placement = args.placement,
                                    .value_popup = value_popup,
                                    .value_popup_opacity = value_popup.size ? value_popup_opacity : 0,
                                    .value_popup_fixed_width = args.value_popup_fixed_width,
                                    .tooltip = tooltip,
                                    .tooltip_footer = tooltip.size ? args.tooltip_footer : String {},
                                    .tooltip_opacity = tooltip.size ? opacities.delayed : 0,
                                });

    return true;
}

Optional<Rect> BoxRect(GuiBuilder& builder, Box const& box) {
    if (!builder.IsInputAndRenderPass()) return {};
    if (box.layout_id == layout::k_invalid_id) return {};
    return layout::GetRect(builder.state->layout, box.layout_id);
}

NO_UBSAN Box DoBox(GuiBuilder& builder, BoxConfig const& config, u64 loc_hash) {
    auto const id =
        builder.imgui.MakeId(loc_hash ^ config.id_extra ^ (config.parent ? config.parent->imgui_id : 0));
    ASSERT_HOT(config.parent || builder.state->pass != GuiBuilderPass::LayoutBoxes ||
                   builder.state->layout.num_items == 0,
               "DoBox requires a parent unless it's the first item (root)");
    ASSERT_HOT(!(config.button_behaviour && config.parent_dictates_hot_and_active),
               "button_behaviour conflicts with parent_dictates_hot_and_active: "
               "tooltip/child hot tracking would diverge from the button's own id");
    ASSERT_HOT(!config.layout.parent, "use BoxConfig::parent instead of layout.parent");
    auto const& cache = builder.state->viewport_cache;
    auto const font = builder.fonts.atlas[ToInt(config.font)];
    auto const font_size = config.font_size != 0 ? config.font_size * cache.pixels_per_ww : font->font_size;
    ASSERT_HOT(font_size > 0);
    ASSERT_HOT(font_size < 10000);

    // IMPORTANT: if the string is very long, it needs to be word-wrapped manually by including newlines in
    // the text. This is necessary because our text rendering system is bad at doing huge amounts of
    // word-wrapping. It still renders text that isn't visible unless there's no word-wrapping, in which case
    // it's does skip rendering off-screen text.
    auto const text_sizing = (config.text_sizing == TextSizing::WrapToParent && config.text.size >= 10000)
                                 ? TextSizing::Hug
                                 : config.text_sizing;

    switch (builder.state->pass) {
        case GuiBuilderPass::LayoutBoxes: {
            auto const culled_size =
                config.cull_contents_when_offscreen ? builder.culled_box_sizes.Find(id) : nullptr;

            auto const box = Box {
                .layout_id = layout::CreateItem(builder.state->layout, builder.arena, ({
                                                    layout::ItemOptions layout = config.layout;

                                                    if (config.parent) [[likely]]
                                                        layout.parent = config.parent->layout_id;

                                                    // If the size is a pixel size (not one of the special
                                                    // values), convert it to pixels.
                                                    if (layout.size[0] > 0)
                                                        layout.size[0] *= cache.pixels_per_ww;
                                                    if (layout.size[1] > 0)
                                                        layout.size[1] *= cache.pixels_per_ww;

                                                    if (culled_size) {
                                                        for (auto const axis : Range(2))
                                                            if (layout.size[axis] == layout::k_hug_contents)
                                                                layout.size[axis] = (*culled_size)[axis] *
                                                                                    cache.pixels_per_ww;
                                                    }

                                                    layout.margins.lrtb *= cache.pixels_per_ww;
                                                    layout.contents_gap *= cache.pixels_per_ww;
                                                    layout.contents_padding.lrtb *= cache.pixels_per_ww;

                                                    // Root items need a real size.
                                                    if (builder.state->layout.num_items == 0) {
                                                        if (layout.size.x == layout::k_fill_parent)
                                                            layout.size.x = builder.imgui.CurrentVpWidth();
                                                        if (layout.size.y == layout::k_fill_parent)
                                                            layout.size.y = builder.imgui.CurrentVpHeight();
                                                    }

                                                    switch (text_sizing) {
                                                        case TextSizing::None: break;
                                                        case TextSizing::Hug:
                                                        case TextSizing::HugWidth: {
                                                            auto const text_size =
                                                                font->CalcTextSize(config.text,
                                                                                   {
                                                                                       .font_size = font_size,
                                                                                       .max_width = FLT_MAX,
                                                                                   });
                                                            ASSERT(text_size[1] > 0);
                                                            layout.size.x = text_size.x;
                                                            if (text_sizing == TextSizing::Hug)
                                                                layout.size.y = text_size.y;
                                                            break;
                                                        }
                                                        case TextSizing::WrapToParent: {
                                                            // We can't know the text size until we know the
                                                            // parent width.
                                                            layout.size = {layout::k_fill_parent, 1};
                                                            layout.set_item_height_after_width_calculated =
                                                                true;
                                                            break;
                                                        }
                                                    }

                                                    layout;
                                                })),
                .imgui_id = id,
                .contents_culled = culled_size != nullptr,
            };

            if (text_sizing == TextSizing::WrapToParent) {
                builder.state->word_wrapped_texts.InsertGrowIfNeeded(
                    builder.arena,
                    box.layout_id,
                    {
                        .id = box.layout_id,
                        .text = builder.arena.Clone(config.text),
                        .font = font,
                        .font_size = font_size,
                    });
            }

            auto const inserted = builder.state->boxes.InsertGrowIfNeeded(builder.arena, id, box);
            ASSERT(inserted, "duplicate ID detected, change id_extra");

            return box;
        }
        case GuiBuilderPass::HandleInputAndRender: {
            auto box_ptr = builder.state->boxes.Find(id, id);

            if (!box_ptr) {
                // A box was added in the input-and-render pass.
                GuiIo().out.IncreaseUpdateInterval(GuiFrameOutput::UpdateInterval::ImmediatelyUpdate);
                return {
                    .layout_id = layout::k_invalid_id,
                    .imgui_id = id,
                };
            }

            auto& box = *box_ptr;

            auto const rect =
                builder.imgui.RegisterAndConvertRect(layout::GetRect(builder.state->layout, box.layout_id));

            if (config.name.size) builder.imgui.RegisterNamedRect(config.name, rect);

            // We want to let our IMGUI system know our margins when it's doing an auto-size otherwise the
            // bottom or rightmost elements might not have the requested spacing around it. A parent already
            // holds its children's margins, so they reach no further than its rect: the layout snapped the
            // rects to whole pixels but the margins are unsnapped, and re-adding them would leave a sub-pixel
            // sliver past the parent, making the viewport a fraction too big for a space it exactly fits.
            if (cache.is_auto_sized) {
                auto const margins = layout::GetMargins(builder.state->layout, box.layout_id);
                auto bb = layout::GetRect(builder.state->layout, box.layout_id);
                auto far_edge = bb.pos + bb.size + margins.lrtb.yw;
                if (config.parent) {
                    auto const parent_rect = layout::GetRect(builder.state->layout, config.parent->layout_id);
                    far_edge = Max(Min(far_edge, parent_rect.pos + parent_rect.size), bb.pos + bb.size);
                }
                bb.size = far_edge - bb.pos;
                auto _ = builder.imgui.RegisterAndConvertRect(bb);
            }

            if (config.cull_contents_when_offscreen) {
                auto const near_visible =
                    builder.imgui.IsRectVisible(rect.Expanded(100.0f * cache.pixels_per_ww));
                if (box.contents_culled && near_visible) {
                    builder.culled_box_sizes.Delete(id);
                    GuiIo().out.IncreaseUpdateInterval(GuiFrameOutput::UpdateInterval::ImmediatelyUpdate);
                } else if (!box.contents_culled && !near_visible) {
                    builder.culled_box_sizes.Insert(id, rect.size / cache.pixels_per_ww);
                }
            }

            if (!builder.imgui.IsRectVisible(rect)) return box;

            builder.fonts.Push(font);
            DEFER { builder.fonts.Pop(); };

            auto const mouse_rect = rect.Expanded(config.extra_margin_for_mouse_events);

            if (config.button_behaviour) {
                box.button_fired =
                    builder.imgui.ButtonBehaviour(mouse_rect, box.imgui_id, *config.button_behaviour);
                box.is_active = builder.imgui.IsActive(box.imgui_id, config.button_behaviour->mouse_button);
                box.is_hot = builder.imgui.IsHot(box.imgui_id);
            } else if (config.parent_dictates_hot_and_active) {
                // Mirror the parent's state onto our persistent fields so descendants that also opt in
                // see the originating button's state through us, not a default-false value.
                box.is_active = config.parent->is_active;
                box.is_hot = config.parent->is_hot;
            }

            if (builder.imgui.record_interactive_elements) {
                auto& arena = builder.imgui.interactive_elements_arena;
                auto const own_element = builder.imgui.FindInteractiveElement(box.imgui_id);
                if (own_element && config.name.size) own_element->name = arena.Clone(config.name);

                // Text labels the element itself, or failing that the button this box sits inside. Icon
                // glyphs aren't meaningful as labels.
                if (config.text.size && config.font != FontType::Icons) {
                    auto const text_element =
                        own_element     ? own_element
                        : config.parent ? builder.imgui.FindInteractiveElement(config.parent->imgui_id)
                                        : nullptr;
                    if (text_element && !text_element->text.size)
                        text_element->text = arena.Clone(config.text);
                }
            }

            //
            // Drawing
            //

            bool32 const is_active =
                config.parent_dictates_hot_and_active ? config.parent->is_active : box.is_active;
            bool32 const is_hot =
                config.show_as_hot ||
                (config.parent_dictates_hot_and_active ? config.parent->is_hot : box.is_hot);

            if (auto const background_fill = ({
                    Col c {};
                    if (config.background_fill_auto_hot_active_overlay)
                        c = config.background_fill_colours.s.base;
                    else if (is_active)
                        c = config.background_fill_colours.s.active;
                    else if (is_hot)
                        c = config.background_fill_colours.s.hot;
                    else
                        c = config.background_fill_colours.s.base;
                    c;
                });
                background_fill.c != Col::None || config.background_fill_auto_hot_active_overlay) {

                auto r = rect;
                // If we normally don't show a background, then we can assume that hot/active colours are
                // exclusively for the mouse so we should use the mouse rectangle.
                if (config.background_fill_colours.s.base.c == Col::None) r = mouse_rect;

                auto const rounding = Min(cache.WwToPixels(config.corner_rounding), Min(r.w, r.h) / 2);

                u32 col_u32 = ToU32(background_fill);
                if (config.background_fill_auto_hot_active_overlay) {
                    if (is_hot)
                        col_u32 = col_u32 ? BlendColours(col_u32, k_auto_hot_white_overlay)
                                          : k_auto_hot_white_overlay;
                    else if (is_active)
                        col_u32 = col_u32 ? BlendColours(col_u32, k_auto_active_white_overlay)
                                          : k_auto_active_white_overlay;
                }

                if (config.drop_shadow)
                    builder.config.draw_drop_shadow(builder.imgui, r, {.rounding = rounding});

                switch (config.background_shape) {
                    case BackgroundShape::Rectangle:
                        cache.draw_list->AddRectFilled(r, col_u32, rounding, config.rounded_corners);
                        break;
                    case BackgroundShape::Circle: {
                        auto const centre = r.Centre();
                        auto const radius = Min(r.w, r.h) / 2;
                        cache.draw_list->AddCircleFilled(centre, radius, col_u32);
                        break;
                    }
                    case BackgroundShape::Count: PanicIfReached();
                }
            }

            if (config.background_tex) {
                auto const col =
                    ((u32)config.background_tex_alpha << 24) | 0x00FFFFFF; // Alpha in high bits, RGB as white

                f32x2 uv0 {0, 0};
                f32x2 uv1 {1, 1};

                switch (config.background_tex_fill_mode) {
                    case BackgroundTexFillMode::Stretch: {
                        // Default behaviour - stretch image to fill entire box
                        uv0 = {0, 0};
                        uv1 = {1, 1};
                        break;
                    }
                    case BackgroundTexFillMode::Cover: {
                        // Use GetMaxUVToMaintainAspectRatio to crop the image while maintaining aspect ratio
                        auto const container_size = f32x2 {rect.w, rect.h};
                        auto const max_uv =
                            GetMaxUVToMaintainAspectRatio(*config.background_tex, container_size);

                        uv0 = {0, 0};
                        uv1 = max_uv;
                        break;
                    }
                    case BackgroundTexFillMode::Count: PanicIfReached();
                }

                // Convert ImageID to TextureHandle for rendering
                if (auto const texture = GuiIo().in.renderer->GetTextureFromImage(*config.background_tex)) {
                    auto const rounding =
                        Min(cache.WwToPixels(config.corner_rounding), Min(rect.w, rect.h) / 2);
                    cache.draw_list->AddImageRounded(*texture,
                                                     rect.Min(),
                                                     rect.Max(),
                                                     uv0,
                                                     uv1,
                                                     col,
                                                     rounding,
                                                     config.rounded_corners);
                }
            }

            if (auto const border = ({
                    Col c {};
                    if (config.border_auto_hot_active_overlay)
                        c = config.border_colours.s.base;
                    else if (is_active)
                        c = config.border_colours.s.active;
                    else if (is_hot)
                        c = config.border_colours.s.hot;
                    else
                        c = config.border_colours.s.base;
                    c;
                });
                border.c != Col::None || config.border_auto_hot_active_overlay) {

                auto r = rect;
                if (config.border_colours.s.base.c == Col::None) r = mouse_rect;

                u32 col_u32 = ToU32(border);
                if (config.border_auto_hot_active_overlay) {
                    if (is_hot)
                        col_u32 = col_u32 ? BlendColours(col_u32, k_auto_hot_white_overlay)
                                          : k_auto_hot_white_overlay;
                    else if (is_active)
                        col_u32 = col_u32 ? BlendColours(col_u32, k_auto_active_white_overlay)
                                          : k_auto_active_white_overlay;
                }

                if (config.border_edges == 0b1111)
                    cache.draw_list->AddRect(r,
                                             col_u32,
                                             cache.WwToPixels(config.corner_rounding),
                                             config.rounded_corners);
                else
                    cache.draw_list->AddBorderEdges(r, col_u32, config.border_edges);
            }

            if (config.text.size) {
                auto const effective_wrap_width = text_sizing == TextSizing::WrapToParent ? rect.w : 0;
                auto text_pos = rect.pos;
                Optional<f32x2> text_size;
                if (config.text_justification != TextJustification::TopLeft) {
                    text_size = builder.fonts.CalcTextSize(
                        config.text,
                        {.font_size = font_size, .wrap_width = effective_wrap_width});
                    text_pos = AlignWithin(rect, *text_size, config.text_justification);
                }

                String text = config.text;
                if (config.text_overflow != TextOverflowType::AllowOverflow) {
                    text = OverflowText({
                        .font = font,
                        .font_size = font_size,
                        .r = rect,
                        .str = config.text,
                        .overflow_type = config.text_overflow,
                        .font_scaling = 1,
                        .text_size = text_size,
                        .allocator = builder.arena,
                        .text_pos = text_pos,
                    });
                }

                cache.draw_list->AddText(text_pos,
                                         ToU32(is_hot      ? config.text_colours.s.hot
                                               : is_active ? config.text_colours.s.active
                                                           : config.text_colours.s.base),
                                         text,
                                         {
                                             .wrap_width = effective_wrap_width,
                                             .font_size = font_size,
                                             .multiline_alignment = config.multiline_alignment,
                                             .multiline_alignment_width = rect.w,
                                         });
            }

            if (config.tooltip.tag != TooltipStringType::None ||
                config.value_popup.tag != TooltipStringType::None) {
                auto avoid_r = rect;
                if (config.tooltip_avoid_viewport_id != 0) {
                    if (auto w = builder.imgui.FindViewport(config.tooltip_avoid_viewport_id))
                        avoid_r = Rect::MakeRectThatEnclosesRects(avoid_r, w->visible_bounds);
                }
                if (config.tooltip_avoid_box) {
                    if (auto const avoid_box_r = BoxRect(builder, *config.tooltip_avoid_box)) {
                        auto visible_avoid_box_r = builder.imgui.ViewportRectToWindowRect(*avoid_box_r);
                        if (Rect::Intersection(visible_avoid_box_r,
                                               builder.imgui.curr_viewport->visible_bounds))
                            avoid_r = Rect::MakeRectThatEnclosesRects(avoid_r, visible_avoid_box_r);
                    }
                }
                Tooltip(builder,
                        config.parent_dictates_hot_and_active ? config.parent->imgui_id : box.imgui_id,
                        rect,
                        {
                            .value_popup = config.value_popup,
                            .value_popup_delay_secs = config.value_popup_delay_secs,
                            .tooltip = config.tooltip,
                            .tooltip_footer = config.tooltip_footer,
                            .avoid_r = avoid_r,
                            .placement = config.tooltip_placement,
                        });
            }

            return box;
        }
    }

    return {};
}
