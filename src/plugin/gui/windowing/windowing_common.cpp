// Copyright 2011-2026 David Robillard <d@drobilla.net>
// Copyright 2026 Sam Windell
// SPDX-License-Identifier: ISC

// Derived from pugl (https://github.com/lv2/pugl).

#include "windowing_internal.hpp"

namespace windowing {

// A position of k_s16_min is the sentinel for 'unset', and k_s16_max is impossible with a non-zero size.
constexpr s16 k_s16_min = SmallestRepresentableValue<s16>();
constexpr s16 k_s16_max = LargestRepresentableValue<s16>();

char const* EventTypeName(EventType type) {
    switch (type) {
        case EventType::Nothing: return "Nothing";
        case EventType::Realize: return "Realize";
        case EventType::Unrealize: return "Unrealize";
        case EventType::Configure: return "Configure";
        case EventType::Update: return "Update";
        case EventType::Expose: return "Expose";
        case EventType::Close: return "Close";
        case EventType::FocusIn: return "FocusIn";
        case EventType::FocusOut: return "FocusOut";
        case EventType::KeyPress: return "KeyPress";
        case EventType::KeyRelease: return "KeyRelease";
        case EventType::Text: return "Text";
        case EventType::PointerIn: return "PointerIn";
        case EventType::PointerOut: return "PointerOut";
        case EventType::ButtonPress: return "ButtonPress";
        case EventType::ButtonRelease: return "ButtonRelease";
        case EventType::Motion: return "Motion";
        case EventType::Scroll: return "Scroll";
        case EventType::Client: return "Client";
        case EventType::Timer: return "Timer";
        case EventType::LoopEnter: return "LoopEnter";
        case EventType::LoopLeave: return "LoopLeave";
        case EventType::DataOffer: return "DataOffer";
        case EventType::Data: return "Data";
    }
    return "";
}

static void SetDefaultHints(View& view) {
    view.hints[ToInt(ViewHint::ContextApi)] = k_hint_opengl_api;
    view.hints[ToInt(ViewHint::ContextVersionMajor)] = 2;
    view.hints[ToInt(ViewHint::ContextVersionMinor)] = 0;
    view.hints[ToInt(ViewHint::ContextProfile)] = k_hint_opengl_core_profile;
    view.hints[ToInt(ViewHint::ContextDebug)] = k_hint_false;
    view.hints[ToInt(ViewHint::RedBits)] = 8;
    view.hints[ToInt(ViewHint::GreenBits)] = 8;
    view.hints[ToInt(ViewHint::BlueBits)] = 8;
    // The window is opaque. With alpha, compositors can let what's behind show through where we've blended.
    view.hints[ToInt(ViewHint::AlphaBits)] = 0;
    view.hints[ToInt(ViewHint::DepthBits)] = 0;
    view.hints[ToInt(ViewHint::StencilBits)] = 0;
    view.hints[ToInt(ViewHint::SampleBuffers)] = k_hint_dont_care;
    view.hints[ToInt(ViewHint::Samples)] = 0;
    view.hints[ToInt(ViewHint::DoubleBuffer)] = k_hint_true;
    view.hints[ToInt(ViewHint::SwapInterval)] = k_hint_dont_care;
    view.hints[ToInt(ViewHint::Resizable)] = k_hint_false;

    for (auto& position : view.position_hints)
        position = {.x = k_s16_min, .y = k_s16_min};

    for (auto& size : view.size_hints)
        size = {.width = 0, .height = 0};
}

View* NewView() {
    auto const impl = InitViewInternals();
    if (!impl) return nullptr;

    auto const view = Malloc::Instance().New<View>();
    view->impl = impl;
    SetDefaultHints(*view);
    Assign(view->strings[ToInt(StringHint::ClassName)], "Floe"_s);

    return view;
}

void FreeView(View& view) {
    FreeViewInternals(view);
    Malloc::Instance().Delete(&view);
}

void SetHandle(View& view, void* handle) { view.handle = handle; }

void* GetHandle(View const& view) { return view.handle; }

void SetBackend(View& view, Backend const& backend) { view.backend = &backend; }

void SetEventFunc(View& view, EventFunc event_func) { view.event_func = event_func; }

Status SetViewHint(View& view, ViewHint hint, int value) {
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

    view.hints[ToInt(hint)] = value;
    return Status::Success;
}

Status SetViewString(View& view, StringHint key, String value) {
    if (ToInt(key) >= ToInt(StringHint::Count) || !IsValidUtf8(value)) return Status::BadParameter;
    if (!TryAssign(view.strings[ToInt(key)], value)) return Status::BadParameter;

    return key == StringHint::WindowTitle ? UpdateWindowTitle(view) : Status::Success;
}

void SetParent(View& view, NativeView parent) { view.parent = parent; }

NativeView GetParent(View const& view) { return view.parent; }

bool GetVisible(View const& view) {
    return (view.last_configure.style & k_view_style_mapped) &&
           !(view.last_configure.style & k_view_style_hidden);
}

bool IsValidPosition(int x, int y) {
    return x > k_s16_min && x < k_s16_max && y > k_s16_min && y < k_s16_max;
}

bool IsValidSize(u32 width, u32 height) {
    return width && height && width <= (u32)k_s16_max && height <= (u32)k_s16_max;
}

bool IsValidArea(Area size) { return size.width && size.height; }

Area GetInitialSize(View const& view) {
    if (view.last_configure.type == EventType::Configure)
        return {.width = view.last_configure.width, .height = view.last_configure.height};

    return view.size_hints[ToInt(SizeHint::Default)];
}

Point GetInitialPosition(View const& view, Area size) {
    if (view.last_configure.type == EventType::Configure)
        return {.x = view.last_configure.x, .y = view.last_configure.y};

    auto const default_position = view.position_hints[ToInt(PositionHint::Default)];
    if (IsValidPosition(default_position.x, default_position.y)) return default_position;

    // Default to the top/left origin of the parent.
    if (view.parent) return {.x = 0, .y = 0};

    // Center the frame on a transient ancestor, or failing that, the screen.
    auto const center = GetAncestorCenter(view);
    return {
        .x = (s16)(center.x - (size.width / 2)),
        .y = (s16)(center.y - (size.height / 2)),
    };
}

Status SetPositionHint(View& view, PositionHint hint, int x, int y) {
    if (x <= k_s16_min || x > k_s16_max || y <= k_s16_min || y > k_s16_max) return Status::BadParameter;

    view.position_hints[ToInt(hint)] = {.x = (s16)x, .y = (s16)y};
    return Status::Success;
}

Status StoreSizeHint(View& view, SizeHint hint, u32 width, u32 height) {
    if (!IsValidSize(width, height)) return Status::BadParameter;

    view.size_hints[ToInt(hint)] = {.width = (u16)width, .height = (u16)height};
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

Status PreRealize(View const& view) {
    if (!view.backend || !view.backend->configure) return Status::BadBackend;
    if (!view.event_func) return Status::BadConfiguration;
    if (!IsValidArea(view.size_hints[ToInt(SizeHint::Default)])) return Status::BadConfiguration;
    return Status::Success;
}

Status DispatchSimpleEvent(View& view, EventType type) {
    ASSERT(type == EventType::Realize || type == EventType::Unrealize || type == EventType::Update ||
           type == EventType::Close || type == EventType::LoopEnter || type == EventType::LoopLeave);

    Event const event {.any = {.type = type, .flags = 0}};
    return DispatchEvent(view, event);
}

// The stage checks are for development only: this is called from OS callbacks, which a panic mustn't
// unwind through.
Status DispatchEvent(View& view, Event const& event) {
    auto event_status = Status::Success;
    auto leave_status = Status::Success;

    switch (event.type) {
        case EventType::Nothing: break;

        case EventType::Realize:
            ASSERT_HOT(view.stage == ViewStage::Allocated);
            if ((event_status = view.backend->enter(view, nullptr)) == Status::Success) {
                event_status = view.event_func(view, event);
                leave_status = view.backend->leave(view, nullptr);
            }
            view.stage = ViewStage::Realized;
            break;

        case EventType::Unrealize:
            ASSERT_HOT(view.stage >= ViewStage::Realized);
            // Sent even if there's no context to enter, because the handler has other things to free.
            if (view.backend->enter(view, nullptr) == Status::Success) {
                event_status = view.event_func(view, event);
                leave_status = view.backend->leave(view, nullptr);
            } else {
                event_status = view.event_func(view, event);
            }
            view.stage = ViewStage::Allocated;
            break;

        case EventType::Configure:
            if (event.configure != view.last_configure) {
                event_status = view.event_func(view, event);
                view.last_configure = event.configure;
            }
            if (view.stage == ViewStage::Realized) view.stage = ViewStage::Configured;
            break;

        case EventType::Expose:
            ASSERT_HOT(view.stage == ViewStage::Configured);
            if ((event_status = view.backend->enter(view, &event.expose)) == Status::Success) {
                event_status = view.event_func(view, event);
                leave_status = view.backend->leave(view, &event.expose);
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
        case EventType::Data: event_status = view.event_func(view, event); break;
    }

    return event_status != Status::Success ? event_status : leave_status;
}

} // namespace windowing
