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
        auto& arena = builder.imgui.scratch_arena;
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

NO_UBSAN static Box
DoBoxWithOptionalParent(GuiBuilder& builder, Box const* parent, BoxConfig const& config, u64 loc_hash) {
    auto const id = builder.imgui.MakeId(loc_hash ^ config.id_extra ^ (parent ? parent->imgui_id : 0));
    auto const& cache = builder.state->viewport_cache;
    auto const font = builder.fonts.atlas[ToInt(config.font)];
    auto const font_size = config.font_size != 0 ? config.font_size * cache.pixels_per_ww : font->font_size;
    ASSERT_HOT(font_size > 0);
    ASSERT_HOT(font_size < 10000);

    auto const has_text = config.text.data != k_no_text.data;

    // IMPORTANT: if the string is very long, it needs to be word-wrapped manually by including newlines in
    // the text. This is necessary because our text rendering system is bad at doing huge amounts of
    // word-wrapping. It still renders text that isn't visible unless there's no word-wrapping, in which case
    // it's does skip rendering off-screen text.
    auto const text_too_long_to_wrap =
        config.text_overflow == TextOverflow::Wrap && config.text.size >= 10000;
    auto const wrap_text = has_text && config.text_overflow == TextOverflow::Wrap && !text_too_long_to_wrap;
    ASSERT_HOT(!wrap_text || config.size.x != k_hug, "wrapped text needs a width to wrap at");

    switch (builder.state->pass) {
        case GuiBuilderPass::LayoutBoxes: {
            ASSERT_HOT((parent != nullptr) != (builder.state->layout.num_items == 0),
                       "only the first box of a viewport is a root, all others need a parent");

            auto const culled_size =
                config.cull_contents_when_offscreen ? builder.culled_box_sizes.Find(id) : nullptr;

            auto const wrapped_text_sets_height = wrap_text && config.size.y == k_hug;

            auto const box = Box {
                .layout_id = layout::CreateItem(builder.state->layout, builder.arena, ({
                                                    layout::ItemOptions layout {
                                                        .size = config.size,
                                                        .margins = config.margins,
                                                        .anchor = config.anchor,
                                                        .line_break = config.line_break,
                                                        .contents_padding = config.padding,
                                                        .contents_gap = config.gap,
                                                        .contents_direction = config.direction,
                                                        .contents_multiline = config.wrap_children,
                                                        .contents_align = config.align,
                                                        .contents_cross_axis_align = config.cross_align,
                                                    };

                                                    if (parent) [[likely]]
                                                        layout.parent = parent->layout_id;

                                                    // If the size is a pixel size (not one of the special
                                                    // values), convert it to pixels.
                                                    if (layout.size[0] > 0)
                                                        layout.size[0] *= cache.pixels_per_ww;
                                                    if (layout.size[1] > 0)
                                                        layout.size[1] *= cache.pixels_per_ww;

                                                    if (culled_size) {
                                                        for (auto const axis : Range(2))
                                                            if (layout.size[axis] == k_hug)
                                                                layout.size[axis] = (*culled_size)[axis] *
                                                                                    cache.pixels_per_ww;
                                                    }

                                                    layout.margins.lrtb *= cache.pixels_per_ww;
                                                    layout.contents_gap *= cache.pixels_per_ww;
                                                    layout.contents_padding.lrtb *= cache.pixels_per_ww;

                                                    // Root items need a real size.
                                                    if (!parent) {
                                                        if (layout.size.x == k_fill)
                                                            layout.size.x = builder.imgui.CurrentVpWidth();
                                                        if (layout.size.y == k_fill)
                                                            layout.size.y = builder.imgui.CurrentVpHeight();
                                                    }

                                                    if (wrapped_text_sets_height) {
                                                        // We can't know the text's height until we know the
                                                        // box's width.
                                                        layout.size.y = 1;
                                                        layout.set_item_height_after_width_calculated = true;
                                                    } else if (has_text && !wrap_text) {
                                                        auto const hug_x =
                                                            config.size.x == k_hug || text_too_long_to_wrap;
                                                        auto const hug_y = config.size.y == k_hug;
                                                        if (hug_x || hug_y) {
                                                            auto const text_size =
                                                                font->CalcTextSize(config.text,
                                                                                   {
                                                                                       .font_size = font_size,
                                                                                       .max_width = FLT_MAX,
                                                                                   });
                                                            ASSERT(text_size[1] > 0);
                                                            if (hug_x) layout.size.x = text_size.x;
                                                            if (hug_y) layout.size.y = text_size.y;
                                                        }
                                                    }

                                                    layout;
                                                })),
                .imgui_id = id,
                .contents_culled = culled_size != nullptr,
            };

            if (wrapped_text_sets_height) {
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
                if (parent) {
                    auto const parent_rect = layout::GetRect(builder.state->layout, parent->layout_id);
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

            auto const mouse_rect = rect.Expanded(config.hit_margin);

            if (auto const button = config.button.config) {
                box.button_fired = builder.imgui.ButtonBehaviour(mouse_rect, box.imgui_id, *button);
                box.is_active = builder.imgui.IsActive(box.imgui_id, button->mouse_button);
                box.is_hot = builder.imgui.IsHot(box.imgui_id);
            } else if (parent) {
                // Stored on the box so that the state passes down through any depth of non-button boxes.
                box.is_active = parent->is_active;
                box.is_hot = parent->is_hot;
            }

            if (builder.imgui.record_interactive_elements) {
                auto& arena = builder.imgui.scratch_arena;
                auto const own_element = builder.imgui.FindInteractiveElement(box.imgui_id);
                if (own_element && config.name.size) own_element->name = arena.Clone(config.name);

                // Text labels the element itself, or failing that the button this box sits inside. Icon
                // glyphs aren't meaningful as labels.
                if (config.text.size && config.font != FontType::Icons) {
                    auto const text_element = own_element ? own_element
                                              : parent
                                                  ? builder.imgui.FindInteractiveElement(parent->imgui_id)
                                                  : nullptr;
                    if (text_element && !text_element->text.size)
                        text_element->text = arena.Clone(config.text);
                }
            }

            //
            // Drawing
            //

            bool32 const is_active = box.is_active;
            bool32 const is_hot = config.show_as_hot || box.is_hot;

            auto const colour_for_state = [&](Colours const& colours) {
                return is_active ? colours.active : is_hot ? colours.hot : colours.base;
            };

            auto const with_highlight = [&](u32 col) {
                if (is_hot)
                    return col ? BlendColours(col, k_auto_hot_white_overlay) : k_auto_hot_white_overlay;
                if (is_active)
                    return col ? BlendColours(col, k_auto_active_white_overlay) : k_auto_active_white_overlay;
                return col;
            };

            if (auto const fill = config.highlight ? config.fill.base : colour_for_state(config.fill);
                fill.c != Col::None || config.highlight) {

                auto r = rect;
                // If we normally don't show a fill, then we can assume that hot/active colours are
                // exclusively for the mouse so we should use the mouse rectangle.
                if (config.fill.base.c == Col::None) r = mouse_rect;

                auto const rounding = Min(cache.WwToPixels(config.radius), Min(r.w, r.h) / 2);

                auto const col_u32 = config.highlight ? with_highlight(ToU32(fill)) : ToU32(fill);

                if (config.drop_shadow)
                    builder.config.draw_drop_shadow(*cache.draw_list, r, {.rounding = rounding});

                if (config.radius == k_round)
                    cache.draw_list->AddCircleFilled(r.Centre(), Min(r.w, r.h) / 2, col_u32);
                else if (config.control_surface != ControlSurface::None)
                    builder.config.draw_control_surface(builder.imgui,
                                                        r,
                                                        col_u32,
                                                        {
                                                            .rounding = rounding,
                                                            .rounded_corners = config.rounded_corners,
                                                            .emphasised = ({
                                                                bool e = false;
                                                                switch (config.control_surface) {
                                                                    case ControlSurface::None: break;
                                                                    case ControlSurface::Normal:
                                                                        e = is_hot || is_active;
                                                                        break;
                                                                    case ControlSurface::Emphasised:
                                                                        e = true;
                                                                        break;
                                                                }
                                                                e;
                                                            }),
                                                        });
                else
                    cache.draw_list->AddRectFilled(r, col_u32, rounding, config.rounded_corners);
            }

            if (config.image.id) {
                auto const col =
                    ((u32)config.image.alpha << 24) | 0x00FFFFFF; // Alpha in high bits, RGB as white

                auto const uv1 = ({
                    f32x2 uv {1, 1};
                    switch (config.image.fill_mode) {
                        case ImageFillMode::Stretch: break;
                        case ImageFillMode::Cover:
                            uv = GetMaxUVToMaintainAspectRatio(*config.image.id, f32x2 {rect.w, rect.h});
                            break;
                    }
                    uv;
                });

                if (auto const texture = GuiIo().in.renderer->GetTextureFromImage(*config.image.id)) {
                    auto const rounding = Min(cache.WwToPixels(config.radius), Min(rect.w, rect.h) / 2);
                    cache.draw_list->AddImageRounded(*texture,
                                                     rect.Min(),
                                                     rect.Max(),
                                                     {0, 0},
                                                     uv1,
                                                     col,
                                                     rounding,
                                                     config.rounded_corners);
                }
            }

            {
                // The highlight only applies to a border that's there to begin with.
                auto const highlight_border = config.highlight && config.border.base.c != Col::None;

                if (auto const border =
                        highlight_border ? config.border.base : colour_for_state(config.border);
                    border.c != Col::None) {

                    auto r = rect;
                    if (config.border.base.c == Col::None) r = mouse_rect;

                    auto const col_u32 = highlight_border ? with_highlight(ToU32(border)) : ToU32(border);

                    if (config.border_edges == 0b1111)
                        cache.draw_list->AddRect(r,
                                                 col_u32,
                                                 cache.WwToPixels(config.radius),
                                                 config.rounded_corners);
                    else
                        cache.draw_list->AddBorderEdges(r, col_u32, config.border_edges);
                }
            }

            if (config.text.size) {
                auto const effective_wrap_width = wrap_text ? rect.w : 0;
                auto text_pos = rect.pos;
                Optional<f32x2> text_size;
                if (config.text_justify != TextJustification::TopLeft) {
                    text_size = builder.fonts.CalcTextSize(
                        config.text,
                        {.font_size = font_size, .wrap_width = effective_wrap_width});
                    text_pos = AlignWithin(rect, *text_size, config.text_justify);
                }

                auto const text = ({
                    String t = config.text;
                    Optional<TextOverflowType> dots {};
                    switch (config.text_overflow) {
                        case TextOverflow::Allow:
                        case TextOverflow::Wrap: break;
                        case TextOverflow::DotsOnRight: dots = TextOverflowType::ShowDotsOnRight; break;
                        case TextOverflow::DotsOnLeft: dots = TextOverflowType::ShowDotsOnLeft; break;
                    }
                    if (dots) {
                        t = OverflowText({
                            .font = font,
                            .font_size = font_size,
                            .r = rect,
                            .str = config.text,
                            .overflow_type = *dots,
                            .font_scaling = 1,
                            .text_size = text_size,
                            .allocator = builder.arena,
                            .text_pos = text_pos,
                        });
                    }
                    t;
                });

                cache.draw_list->AddText(text_pos,
                                         ToU32(colour_for_state(config.text_colour)),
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
                if (config.tooltip_placement.avoid_viewport_id != 0) {
                    if (auto w = builder.imgui.FindViewport(config.tooltip_placement.avoid_viewport_id))
                        avoid_r = Rect::MakeRectThatEnclosesRects(avoid_r, w->visible_bounds);
                }
                if (config.tooltip_placement.avoid_box) {
                    if (auto const avoid_box_r = BoxRect(builder, *config.tooltip_placement.avoid_box)) {
                        auto visible_avoid_box_r = builder.imgui.ViewportRectToWindowRect(*avoid_box_r);
                        if (Rect::Intersection(visible_avoid_box_r,
                                               builder.imgui.curr_viewport->visible_bounds))
                            avoid_r = Rect::MakeRectThatEnclosesRects(avoid_r, visible_avoid_box_r);
                    }
                }
                Tooltip(builder,
                        box.imgui_id,
                        rect,
                        {
                            .value_popup = config.value_popup,
                            .value_popup_delay_secs = config.value_popup_delay_secs,
                            .tooltip = config.tooltip,
                            .tooltip_footer = config.tooltip_footer,
                            .avoid_r = avoid_r,
                            .placement = config.tooltip_placement.side,
                        });
            }

            return box;
        }
    }

    return {};
}

Box DoBox(GuiBuilder& builder, BoxConfig const& config, u64 loc_hash) {
    return DoBoxWithOptionalParent(builder, nullptr, config, loc_hash);
}

Box DoBox(GuiBuilder& builder, Box parent, BoxConfig const& config, u64 loc_hash) {
    return DoBoxWithOptionalParent(builder, &parent, config, loc_hash);
}
