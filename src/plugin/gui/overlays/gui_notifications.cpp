// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "gui_notifications.hpp"

#include <IconsFontAwesome6.h>

#include "gui/elements/gui_constants.hpp"
#include "gui/elements/gui_modal.hpp"
#include "gui/framework/gui_builder.hpp"

Notification& Notifications::AddOrUpdate(u64 id) {
    auto const existing = Find(id);
    auto& notification = existing ? *existing : *Super::AppendUninitalisedOverwrite();
    notification = {
        .id = id,
        .time_added = existing ? existing->time_added : GuiIo().in.current_time,
    };
    return notification;
}

void NotificationsPanel(GuiBuilder& builder, Notifications& notifications) {
    constexpr f64 k_dismiss_seconds = 10;

    auto const root = DoBox(builder,
                            {
                                .size = {k_fill, k_hug},
                                .gap = k_default_spacing,
                                .direction = Direction::Column,
                            });

    for (auto it = notifications.begin(); it != notifications.end();) {
        auto& n = *it;
        auto next = it;
        ++next;
        DEFER { it = next; };

        auto const seconds_since_added = GuiIo().in.current_time - n.time_added;

        if (n.dismissable && !n.button_text.size && seconds_since_added > k_dismiss_seconds) {
            next = notifications.Remove(it);
            continue;
        }

        builder.imgui.PushId(n.id);
        DEFER { builder.imgui.PopId(); };

        auto const notification = DoBox(builder,
                                        root,
                                        {
                                            .size = {k_fill, k_hug},
                                            .padding = {.lrtb = k_default_spacing},
                                            .gap = k_default_spacing,
                                            .direction = Direction::Column,
                                            .cross_align = CrossAlign::Start,
                                            .fill = Col {.c = Col::Background0},
                                            .radius = k_corner_rounding,
                                            .drop_shadow = true,
                                        });
        auto const title_container = DoBox(builder,
                                           notification,
                                           {
                                               .size = {k_fill, k_hug},
                                               .direction = Direction::Row,
                                               .align = Align::Justify,
                                           });

        auto const lhs_container = DoBox(builder,
                                         title_container,
                                         {
                                             .gap = 8,
                                             .direction = Direction::Row,
                                         });

        if (n.icon == Notification::IconType::Busy) {
            // A slowly turning arc, so it's clear the GUI hasn't frozen during long operations.
            auto const spinner = DoBox(builder,
                                       lhs_container,
                                       {
                                           .size = k_font_icons_size,
                                       });
            if (auto const r = BoxRect(builder, spinner)) {
                auto const window_rect = builder.imgui.ViewportRectToWindowRect(*r);
                auto const angle = (f32)seconds_since_added * k_pi<f32>;
                auto* dl = builder.imgui.draw_list;
                dl->PathArcTo(window_rect.Centre(), window_rect.w * 0.4f, angle, angle + (k_pi<f32> * 1.5f));
                dl->PathStroke(ToU32(Col {.c = Col::Subtext1}), false, 2.0f);
            }
            GuiIo().out.IncreaseUpdateInterval(GuiFrameOutput::UpdateInterval::Animate);
        } else if (n.icon != Notification::IconType::None) {
            DoBox(builder,
                  lhs_container,
                  {
                      .text = ({
                          String str {};
                          switch (n.icon) {
                              case Notification::IconType::None:
                              case Notification::IconType::Busy: PanicIfReached();
                              case Notification::IconType::Info: str = ICON_FA_INFO; break;
                              case Notification::IconType::Success: str = ICON_FA_CHECK; break;
                              case Notification::IconType::Error: str = ICON_FA_TRIANGLE_EXCLAMATION; break;
                          }
                          str;
                      }),
                      .font = FontType::Icons,
                      .text_colour = {({
                          Col::Id c {};
                          switch (n.icon) {
                              case Notification::IconType::None:
                              case Notification::IconType::Busy: PanicIfReached();
                              case Notification::IconType::Info: c = Col::Subtext1; break;
                              case Notification::IconType::Success: c = Col::Green; break;
                              case Notification::IconType::Error: c = Col::Red; break;
                          }
                          Col {.c = c};
                      })},
                  });
        }

        DoBox(builder,
              lhs_container,
              {
                  .text = n.title,
                  .font = FontType::Body,
              });

        bool dismiss_clicked = false;
        if (n.dismissable) {
            if (DoBox(builder,
                      title_container,
                      {
                          .text = ICON_FA_XMARK,
                          .font = FontType::Icons,
                          .radius = k_corner_rounding,
                          .button = true,
                          .hit_margin = 8,
                          .highlight = true,
                      })
                    .button_fired) {
                dismiss_clicked = true;
            }
        }

        if (n.message.size) {
            DoBox(builder,
                  notification,
                  {
                      .text = n.message,
                      .font = FontType::Body,
                      .text_overflow = TextOverflow::Wrap,
                      .size = {k_fill, k_hug},
                  });
        }

        if (n.button_text.size) {
            if (TextButton(builder, notification, {.text = n.button_text, .is_default = true}))
                n.button_clicked = true;
        }

        // The boxes reference the notification's text, so remove only after we're done with it.
        if (dismiss_clicked) next = notifications.Remove(it);
    }
}

void DoNotifications(GuiBuilder& builder, Notifications& notifications) {
    if (!notifications.Empty()) {
        auto const width_px = WwToPixels(400.0f);
        auto const spacing = PixelsToWw(k_default_spacing);

        DoBoxViewport(builder,
                      {
                          .run = [&notifications](GuiBuilder& b) { NotificationsPanel(b, notifications); },
                          .bounds =
                              Rect {
                                  .x = builder.imgui.CurrentVpWidth() - width_px - spacing,
                                  .y = spacing,
                                  .w = width_px,
                                  .h = 4,
                              },
                          .imgui_id = builder.imgui.MakeId("notifications"),
                          .viewport_config = ({
                              auto cfg = k_default_modal_viewport;
                              cfg.mode = imgui::ViewportMode::Floating;
                              cfg.auto_size = {false, true};
                              cfg.exclusive_focus = false;
                              cfg.ignore_exclusive_focus = true;
                              cfg.close_on_click_outside = false;
                              cfg.close_on_escape = false;
                              cfg.draw_background = {};
                              cfg.z_order = ToInt(ViewportLayer::Notifications);
                              cfg;
                          }),
                          .debug_name = "notifications",
                      });

        GuiIo().WakeupAtTimedInterval(notifications.dismiss_check_counter, 1, SourceLocationHash());
    }
}
