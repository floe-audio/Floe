// Copyright 2012-2023 David Robillard <d@drobilla.net>
// Copyright 2026 Sam Windell
// SPDX-License-Identifier: ISC

// Derived from pugl (https://github.com/lv2/pugl).

#include <stdlib.h>
#include <string.h>

#include "windowing_internal.hpp"

namespace windowing {

// A position of k_s16_min is the sentinel for 'unset', and k_s16_max is impossible with a non-zero size.
constexpr s16 k_s16_min = SmallestRepresentableValue<s16>();
constexpr s16 k_s16_max = LargestRepresentableValue<s16>();

World* NewWorld(WorldType type, WorldFlags flags) {
    auto world = (World*)calloc(1, sizeof(World));
    if (!world || !(world->impl = InitWorldInternals(type, flags))) {
        free(world);
        return nullptr;
    }

    world->start_time = GetTime(world);
    world->type = type;

    SetString(&world->strings[ToInt(StringHint::ClassName)], "Floe");

    return world;
}

void FreeWorld(World* world) {
    FreeWorldInternals(world);

    for (auto const string : world->strings)
        free(string);

    free(world->views);
    free(world);
}

Status SetWorldString(World* world, StringHint key, char const* value) {
    if (ToInt(key) >= ToInt(StringHint::Count)) return Status::BadParameter;

    SetString(&world->strings[ToInt(key)], value);
    return Status::Success;
}

static void SetDefaultHints(View* view) {
    view->hints[ToInt(ViewHint::ContextApi)] = k_hint_opengl_api;
    view->hints[ToInt(ViewHint::ContextVersionMajor)] = 2;
    view->hints[ToInt(ViewHint::ContextVersionMinor)] = 0;
    view->hints[ToInt(ViewHint::ContextProfile)] = k_hint_opengl_core_profile;
    view->hints[ToInt(ViewHint::ContextDebug)] = k_hint_false;
    view->hints[ToInt(ViewHint::RedBits)] = 8;
    view->hints[ToInt(ViewHint::GreenBits)] = 8;
    view->hints[ToInt(ViewHint::BlueBits)] = 8;
    view->hints[ToInt(ViewHint::AlphaBits)] = 8;
    view->hints[ToInt(ViewHint::DepthBits)] = 0;
    view->hints[ToInt(ViewHint::StencilBits)] = 0;
    view->hints[ToInt(ViewHint::SampleBuffers)] = k_hint_dont_care;
    view->hints[ToInt(ViewHint::Samples)] = 0;
    view->hints[ToInt(ViewHint::DoubleBuffer)] = k_hint_true;
    view->hints[ToInt(ViewHint::SwapInterval)] = k_hint_dont_care;
    view->hints[ToInt(ViewHint::Resizable)] = k_hint_false;

    for (auto& position : view->position_hints)
        position = {.x = k_s16_min, .y = k_s16_min};

    for (auto& size : view->size_hints)
        size = {.width = 0, .height = 0};
}

View* NewView(World* world) {
    auto view = (View*)calloc(1, sizeof(View));
    if (!view || !(view->impl = InitViewInternals(world))) {
        free(view);
        return nullptr;
    }

    view->world = world;
    SetDefaultHints(view);

    auto const new_num_views = world->num_views + 1;
    auto const views = (View**)realloc(world->views, new_num_views * sizeof(View*));
    if (!views) {
        FreeViewInternals(view);
        free(view);
        return nullptr;
    }

    world->views = views;
    world->views[world->num_views] = view;
    world->num_views = new_num_views;

    return view;
}

void FreeView(View* view) {
    auto world = view->world;
    for (usize view_index = 0; view_index < world->num_views; ++view_index) {
        if (world->views[view_index] != view) continue;

        if (view_index == world->num_views - 1) {
            world->views[view_index] = nullptr;
        } else {
            memmove(world->views + view_index,
                    world->views + view_index + 1,
                    sizeof(View*) * (world->num_views - view_index - 1));
            world->views[world->num_views - 1] = nullptr;
        }
        --world->num_views;
    }

    for (auto const string : view->strings)
        free(string);

    FreeViewInternals(view);
    free(view);
}

World* GetWorld(View* view) { return view->world; }

void SetHandle(View* view, void* handle) { view->handle = handle; }

void* GetHandle(View* view) { return view->handle; }

Status SetBackend(View* view, Backend const* backend) {
    view->backend = backend;
    return Status::Success;
}

Status SetEventFunc(View* view, EventFunc event_func) {
    view->event_func = event_func;
    return Status::Success;
}

Status SetViewHint(View* view, ViewHint hint, int value) {
    if (value == k_hint_dont_care) {
        switch (hint) {
            case ViewHint::ContextApi:
            case ViewHint::ContextVersionMajor:
            case ViewHint::ContextVersionMinor:
            case ViewHint::ContextProfile:
            case ViewHint::ContextDebug:
            case ViewHint::SwapInterval: return Status::BadParameter;
            case ViewHint::RedBits:
            case ViewHint::GreenBits:
            case ViewHint::BlueBits:
            case ViewHint::AlphaBits:
            case ViewHint::DepthBits:
            case ViewHint::StencilBits:
            case ViewHint::SampleBuffers:
            case ViewHint::Samples:
            case ViewHint::DoubleBuffer:
            case ViewHint::Resizable:
            case ViewHint::Count: break;
        }
    }

    if (ToInt(hint) >= ToInt(ViewHint::Count)) return Status::BadParameter;

    view->hints[ToInt(hint)] = value;
    return Status::Success;
}

Status SetViewString(View* view, StringHint key, char const* value) {
    if (ToInt(key) >= ToInt(StringHint::Count)) return Status::BadParameter;

    SetString(&view->strings[ToInt(key)], value);
    return ViewStringChanged(view, key, view->strings[ToInt(key)]);
}

Status SetParent(View* view, NativeView parent) {
    view->parent = parent;
    return Status::Success;
}

NativeView GetParent(View const* view) { return view->parent; }

bool GetVisible(View const* view) {
    return (view->last_configure.style & k_view_style_mapped) &&
           !(view->last_configure.style & k_view_style_hidden);
}

bool IsValidPosition(int x, int y) {
    return x > k_s16_min && x < k_s16_max && y > k_s16_min && y < k_s16_max;
}

bool IsValidSize(u32 width, u32 height) {
    return width && height && width <= (u32)k_s16_max && height <= (u32)k_s16_max;
}

bool IsValidArea(Area size) { return size.width && size.height; }

Area GetInitialSize(View const* view) {
    if (view->last_configure.type == EventType::Configure)
        return {.width = view->last_configure.width, .height = view->last_configure.height};

    return view->size_hints[ToInt(SizeHint::Default)];
}

Point GetInitialPosition(View const* view, Area size) {
    if (view->last_configure.type == EventType::Configure)
        return {.x = view->last_configure.x, .y = view->last_configure.y};

    auto const default_position = view->position_hints[ToInt(PositionHint::Default)];
    if (IsValidPosition(default_position.x, default_position.y)) return default_position;

    // Default to the top/left origin of the parent.
    if (view->parent) return {.x = 0, .y = 0};

    // Center the frame on a transient ancestor, or failing that, the screen.
    auto const center = GetAncestorCenter(view);
    return {
        .x = (s16)(center.x - (size.width / 2)),
        .y = (s16)(center.y - (size.height / 2)),
    };
}

Status SetBlob(Blob* dest, void const* data, usize len) {
    if (!data) {
        free(dest->data);
        dest->len = 0;
        dest->data = nullptr;
        return Status::Success;
    }

    auto const new_data = realloc(dest->data, len + 1);
    if (!new_data) {
        free(dest->data);
        dest->data = nullptr;
        dest->len = 0;
        return Status::NoMemory;
    }

    memcpy(new_data, data, len);
    ((char*)new_data)[len] = 0;

    dest->len = len;
    dest->data = new_data;
    return Status::Success;
}

void SetString(char** dest, char const* string) {
    if (*dest == string) return;

    auto const len = string ? strlen(string) : 0;
    if (!len) {
        free(*dest);
        *dest = nullptr;
        return;
    }

    auto const new_string = (char*)realloc(*dest, len + 1);
    if (!new_string) return;

    *dest = new_string;
    strncpy(*dest, string, len + 1);
}

Status StoreSizeHint(View* view, SizeHint hint, u32 width, u32 height) {
    if (!IsValidSize(width, height)) return Status::BadParameter;

    view->size_hints[ToInt(hint)] = {.width = (u16)width, .height = (u16)height};
    return Status::Success;
}

u32 DecodeUtf8(u8 const* buf) {
    constexpr u32 k_replacement_character = 0xFFFD;
    auto const is_continuation_byte = [](u8 byte) { return (byte & 0xC0u) == 0x80; };

    if (buf[0] < 0x80) return buf[0];

    if (buf[0] < 0xC2) return k_replacement_character;

    if (buf[0] < 0xE0) {
        if (!is_continuation_byte(buf[1])) return k_replacement_character;
        return ((u32)buf[0] << 6u) + buf[1] - 0x3080u;
    }

    if (buf[0] < 0xF0) {
        if (!is_continuation_byte(buf[1])) return k_replacement_character;
        if (buf[0] == 0xE0 && buf[1] < 0xA0) return k_replacement_character;
        if (!is_continuation_byte(buf[2])) return k_replacement_character;
        return ((u32)buf[0] << 12u) + ((u32)buf[1] << 6u) + ((u32)buf[2] - 0xE2080u);
    }

    if (buf[0] < 0xF5) {
        if (!is_continuation_byte(buf[1])) return k_replacement_character;
        if (buf[0] == 0xF0 && buf[1] < 0x90) return k_replacement_character;
        if (buf[0] == 0xF4 && buf[1] >= 0x90) return k_replacement_character;
        if (!is_continuation_byte(buf[2])) return k_replacement_character;
        if (!is_continuation_byte(buf[3])) return k_replacement_character;
        return ((u32)buf[0] << 18u) + ((u32)buf[1] << 12u) + ((u32)buf[2] << 6u) + ((u32)buf[3] - 0x3C82080u);
    }

    return k_replacement_character;
}

Mods FilterMods(Mods state, Key key) {
    switch (key) {
        case k_key_shift_l:
        case k_key_shift_r: return state & ~k_mod_shift;
        case k_key_ctrl_l:
        case k_key_ctrl_r: return state & ~k_mod_ctrl;
        case k_key_alt_l:
        case k_key_alt_r: return state & ~k_mod_alt;
        case k_key_super_l:
        case k_key_super_r: return state & ~k_mod_super;
        case k_key_num_lock: return state & ~k_mod_num_lock;
        case k_key_scroll_lock: return state & ~k_mod_scroll_lock;
        case k_key_caps_lock: return state & ~k_mod_caps_lock;
        default: return state;
    }
}

Status PreRealize(View* view) {
    if (!view->backend || !view->backend->configure) return Status::BadBackend;
    if (!view->event_func) return Status::BadConfiguration;
    if (!IsValidArea(view->size_hints[ToInt(SizeHint::Default)])) return Status::BadConfiguration;
    return Status::Success;
}

Status DispatchSimpleEvent(View* view, EventType type) {
    ASSERT(type == EventType::Realize || type == EventType::Unrealize || type == EventType::Update ||
           type == EventType::Close || type == EventType::LoopEnter || type == EventType::LoopLeave);

    Event const event {.any = {.type = type, .flags = 0}};
    return DispatchEvent(view, &event);
}

static bool MustConfigure(View* view, ConfigureEvent const* configure) {
    return memcmp(configure, &view->last_configure, sizeof(ConfigureEvent)) != 0;
}

Status Configure(View* view, Event const* event) {
    ASSERT(event->type == EventType::Configure);
    if (!MustConfigure(view, &event->configure)) return Status::Success;

    auto const status = view->event_func(view, event);
    view->last_configure = event->configure;
    return status;
}

// The stage checks are for development only: this is called from OS callbacks, which a panic mustn't
// unwind through.
Status DispatchEvent(View* view, Event const* event) {
    auto event_status = Status::Success;
    auto leave_status = Status::Success;

    switch (event->type) {
        case EventType::Nothing: break;

        case EventType::Realize:
            ASSERT_HOT(view->stage == ViewStage::Allocated);
            if ((event_status = view->backend->enter(view, nullptr)) == Status::Success) {
                event_status = view->event_func(view, event);
                leave_status = view->backend->leave(view, nullptr);
            }
            view->stage = ViewStage::Realized;
            break;

        case EventType::Unrealize:
            ASSERT_HOT(view->stage >= ViewStage::Realized);
            if ((event_status = view->backend->enter(view, nullptr)) == Status::Success) {
                event_status = view->event_func(view, event);
                leave_status = view->backend->leave(view, nullptr);
            }
            view->stage = ViewStage::Allocated;
            break;

        case EventType::Configure:
            if (MustConfigure(view, &event->configure)) {
                if ((event_status = view->backend->enter(view, nullptr)) == Status::Success) {
                    event_status = Configure(view, event);
                    leave_status = view->backend->leave(view, nullptr);
                }
            }
            if (view->stage == ViewStage::Realized) view->stage = ViewStage::Configured;
            break;

        case EventType::Expose:
            ASSERT_HOT(view->stage == ViewStage::Configured);
            if ((event_status = view->backend->enter(view, &event->expose)) == Status::Success) {
                event_status = view->event_func(view, event);
                leave_status = view->backend->leave(view, &event->expose);
            }
            break;

        case EventType::Update:
        case EventType::Close:
        case EventType::FocusIn:
        case EventType::FocusOut:
        case EventType::KeyPress:
        case EventType::KeyRelease:
        case EventType::Text:
        case EventType::PointerIn:
        case EventType::PointerOut:
        case EventType::ButtonPress:
        case EventType::ButtonRelease:
        case EventType::Motion:
        case EventType::Scroll:
        case EventType::Client:
        case EventType::Timer:
        case EventType::LoopEnter:
        case EventType::LoopLeave:
        case EventType::DataOffer:
        case EventType::Data: event_status = view->event_func(view, event); break;
    }

    return event_status != Status::Success ? event_status : leave_status;
}

} // namespace windowing
