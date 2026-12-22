// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "base/foundation/foundation.hpp"
#include "base/os/misc.hpp"

#include "gui/core/gui_fwd.hpp"
#include "gui/framework/gui_frame.hpp"

struct Notification {
    enum class IconType : u8 { None, Info, Success, Error, Busy };

    BoundedString<96> title {};
    BoundedString<512> message {};
    bool dismissable = true;
    IconType icon = IconType::None;

    // These are set automatically when a notification is added.
    u64 id;
    TimePoint time_added;
};

struct Notifications : BoundedList<Notification, 10> {
    using Super = BoundedList<Notification, 10>;

    Notification* Find(u64 id) {
        for (auto& n : *this)
            if (n.id == id) return &n;
        return nullptr;
    }

    // Returns a blank notification for the caller to fill in. If one with this ID already exists it is
    // reused, keeping its age and position. Text that changes over time is done by calling this again.
    Notification& AddOrUpdate(u64 id) {
        auto const existing = Find(id);
        auto& notification = existing ? *existing : *Super::AppendUninitalisedOverwrite();
        notification = {
            .id = id,
            .time_added = existing ? existing->time_added : GuiIo().in.current_time,
        };
        return notification;
    }

    void Remove(u64 id) { Super::Remove(Find(id)); }
    Super::Iterator Remove(Super::Iterator it) { return Super::Remove(it); }

    // We avoid basic appending because we always want to check IDs to enforce that items with the same ID are
    // not added twice.
    void AppendUninitalisedOverwrite() = delete ("use AddOrUpdate");
    void AppendUninitialised() = delete ("use AddOrUpdate");

    TimePoint dismiss_check_counter {};
};

void NotificationsPanel(GuiBuilder& builder, Notifications& notifications);
void DoNotifications(GuiBuilder& builder, Notifications& notifications);
