// Copyright 2025-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "gui/elements/gui_popup_menu.hpp"

#include "gui/core/gui_state.hpp"
#include "gui/elements/gui_constants.hpp"
#include "gui/elements/gui_modal.hpp"
#include "gui/framework/font_type.hpp"

Box MenuOpenButton(GuiBuilder& builder, Box parent, MenuOpenButtonOptions const& options, u64 id_extra) {
    auto const background_colours = [&]() -> Colours {
        switch (options.surface) {
            case GuiSurface::Light: return Col {.c = Col::White};
            case GuiSurface::Dark: return Col {.c = Col::Background2, .dark_mode = true};
            case GuiSurface::Glass: return k_glass_control_back_col;
        }
        PanicIfReached();
    }();

    auto const text_colours = [&]() -> Colours {
        switch (options.surface) {
            case GuiSurface::Light: return Col {.c = Col::Text};
            case GuiSurface::Dark: return k_dark_text_col;
            case GuiSurface::Glass:
                return ColSet {
                    .base = k_glass_text_col,
                    .hot = k_glass_text_hot_col,
                };
        }
        PanicIfReached();
    }();

    auto const button = DoBox(builder,
                              parent,
                              {
                                  .id_extra = id_extra,
                                  .size = {options.width, k_hug},
                                  .padding = {.lr = k_button_padding_x, .tb = k_button_padding_y},
                                  .gap = 4,
                                  .align = Align::Justify,
                                  .fill = background_colours,
                                  .radius = k_corner_rounding,
                                  .control_surface = ControlSurface::Normal,
                                  .button = true,
                                  .highlight = true,
                                  .tooltip = options.tooltip,
                              });

    DoBox(builder,
          button,
          {
              .text = options.text,
              .font = FontType::Body,
              .text_colour = text_colours,
              .text_overflow = TextOverflow::DotsOnRight,
              .size = {k_fill, k_font_body_size},
          });

    DoBox(builder,
          button,
          {
              .text = ICON_FA_CARET_DOWN,
              .font = FontType::Icons,
              .text_colour =
                  options.surface == GuiSurface::Light ? Colours {Col {.c = Col::Subtext0}} : text_colours,
          });

    return button;
}

Box MenuItem(GuiBuilder& builder, Box parent, MenuItemOptions const& options, u64 id_extra) {
    bool const disabled = options.mode == MenuItemOptions::Mode::Disabled;
    auto const item = DoBox(builder,
                            parent,
                            {
                                .id_extra = id_extra,
                                .size = {k_fill, k_hug},
                                .direction = Direction::Row,
                                .align = Align::Middle,
                                .fill = disabled ? Colours {Col {}} : Colours {k_menu_item_fill},
                                .radius = k_corner_rounding,
                                .button = !disabled,
                                .tooltip = options.tooltip,
                                .tooltip_placement {
                                    .side = TooltipPlacement::RightThenBelow,
                                    .avoid_viewport_id = builder.imgui.curr_viewport->id,
                                },
                            });

    if (item.button_fired && options.close_on_click) builder.imgui.CloseTopMenu();

    if (!options.no_icon_gap)
        DoBox(builder,
              item,
              {
                  .text = options.is_selected ? String(ICON_FA_CHECK) : "",
                  .font = FontType::Icons,
                  .text_colour = Col {.c = disabled ? Col::Surface2 : Col::Text},
                  .size = k_icon_button_size,
                  .margins {.l = k_menu_item_padding_x},
              });

    auto const text_container =
        DoBox(builder,
              item,
              {
                  .size = {k_fill, k_hug},
                  .padding = {.lr = k_menu_item_padding_x, .tb = k_menu_item_padding_y},
                  .direction = Direction::Column,
                  .cross_align = CrossAlign::Start,
              });
    DoBox(builder,
          text_container,
          {
              .text = options.text,
              .font = FontType::Body,
              .text_colour = ({
                  Col c {};
                  switch (options.mode) {
                      case MenuItemOptions::Mode::Active: c.c = Col::Text; break;
                      case MenuItemOptions::Mode::Dimmed: c.c = Col::Overlay1; break;
                      case MenuItemOptions::Mode::Disabled: c.c = Col::Surface2; break;
                  }
                  c;
              }),
          });
    if (options.subtext && options.subtext->size) {
        DoBox(builder,
              text_container,
              {
                  .text = *options.subtext,
                  .text_colour = Col {.c = Col::Subtext0},
              });
    }

    return item;
}

Box MenuSubmenuItem(GuiBuilder& builder, Box parent, MenuSubmenuItemOptions const& options, u64 id_extra) {
    auto const submenu_popup_id = builder.imgui.MakeId(id_extra ^ SourceLocationHash());
    auto const submenu_is_open = builder.imgui.IsPopupMenuOpen(submenu_popup_id);

    auto const item = DoBox(builder,
                            parent,
                            {
                                .id_extra = id_extra,
                                .size = {k_fill, k_hug},
                                .direction = Direction::Row,
                                .align = Align::Middle,
                                .fill = k_menu_item_fill,
                                .radius = k_corner_rounding,
                                .button = true,
                                .show_as_hot = submenu_is_open,
                            });

    // The submenu is 'selected' when it contains the currently-active item. This is a different meaning to a
    // MenuItem's checkmark, so we mark the category with a subtle dot rather than a tick.
    if (!options.no_icon_gap)
        DoBox(builder,
              item,
              {
                  .text = options.is_selected ? String(ICON_FA_CIRCLE) : "",
                  .font = FontType::Icons,
                  .font_size = k_font_body_size * 0.3f,
                  .text_colour = Col {.c = Col::Subtext0},
                  .text_justify = TextJustification::Centred,
                  .size = k_icon_button_size,
                  .margins {.l = k_menu_item_padding_x},
              });

    auto const label_row = DoBox(builder,
                                 item,
                                 {
                                     .size = {k_fill, k_hug},
                                     .padding = {.lr = k_menu_item_padding_x, .tb = k_menu_item_padding_y},
                                     .direction = Direction::Row,
                                     .align = Align::Justify,
                                 });

    DoBox(builder,
          label_row,
          {
              .text = options.text,
              .font = FontType::Body,
          });

    DoBox(builder,
          label_row,
          {
              .text = ICON_FA_CARET_RIGHT,
              .font = FontType::Icons,
              .font_size = k_font_body_size * 0.7f,
              .text_colour = Col {.c = Col::Subtext0},
              .margins = {.l = 20},
          });

    if (auto const item_r = BoxRect(builder, item)) {
        auto const window_r = builder.imgui.RegisterAndConvertRect(*item_r);
        builder.imgui.PopupMenuButtonBehaviour(window_r,
                                               item.imgui_id,
                                               submenu_popup_id,
                                               imgui::ButtonConfig {.dont_set_hot = true});
    }

    if (submenu_is_open) {
        DoBoxViewport(builder,
                      {
                          .run =
                              [do_submenu_items = options.do_submenu_items.CloneObject(builder.arena)](
                                  GuiBuilder& viewport_builder) {
                                  auto const submenu_root = DoBox(viewport_builder,
                                                                  {
                                                                      .direction = Direction::Column,
                                                                  });
                                  do_submenu_items(submenu_root);
                              },
                          .bounds = item,
                          .imgui_id = submenu_popup_id,
                          .viewport_config = k_default_popup_menu_viewport,
                      });
    }

    return item;
}

Box MenuDivider(GuiBuilder& builder, Box parent, u64 id_extra) {
    return DoModalDivider(builder, parent, {.margin = 4, .horizontal = true, .subtle = true}, id_extra);
}

void DoRightClickMenu(GuiState& g, RightClickMenuOptions const& options) {
    if (g.imgui.ButtonBehaviour(options.interaction_r,
                                options.button_id,
                                {
                                    .mouse_button = MouseButton::Right,
                                    .event = MouseButtonEvent::Up,
                                })) {
        g.imgui.OpenPopupMenu(options.popup_id, options.button_id);
    }

    if (!g.imgui.IsPopupMenuOpen(options.popup_id)) return;

    DoBoxViewport(g.builder,
                  {
                      .run =
                          [&g, do_menu_items = options.do_menu_items](GuiBuilder&) {
                              auto const root = DoBox(g.builder,
                                                      {
                                                          .direction = Direction::Column,
                                                      });
                              do_menu_items(root);
                          },
                      .bounds = options.popup_anchor_r.ValueOr(options.interaction_r),
                      .imgui_id = options.popup_id,
                      .viewport_config = k_default_popup_menu_viewport,
                  });
}

void DoRightClickMenu(GuiState& g,
                      Box const& box,
                      imgui::Id popup_id,
                      TrivialFunctionRef<void(Box root)> do_menu_items,
                      Optional<Rect> popup_anchor_r) {
    auto const r = BoxRect(g.builder, box);
    if (!r) return;
    auto const window_r = g.imgui.ViewportRectToWindowRect(*r);
    DoRightClickMenu(g,
                     {
                         .button_id = box.imgui_id,
                         .popup_id = popup_id,
                         .interaction_r = window_r,
                         .popup_anchor_r = popup_anchor_r,
                         .do_menu_items = do_menu_items,
                     });
}
