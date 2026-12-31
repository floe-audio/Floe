// Copyright 2011-2026 David Robillard <d@drobilla.net>
// Copyright 2026 Sam Windell
// SPDX-License-Identifier: ISC

// Derived from pugl (https://github.com/lv2/pugl).

#include <stdlib.h>

#include "base/testing/test_framework.hpp"

#include "windowing_internal.hpp"

namespace windowing {

// A position of k_s16_min is the sentinel for 'unset', and k_s16_max is impossible with a non-zero size.
constexpr s16 k_s16_min = SmallestRepresentableValue<s16>();
constexpr s16 k_s16_max = LargestRepresentableValue<s16>();

static void SetDefaultHints(View& view) {
    view.hints[ToInt(ViewHint::ContextApi)] = k_hint_opengl_api;
    view.hints[ToInt(ViewHint::ContextVersionMajor)] = 2;
    view.hints[ToInt(ViewHint::ContextVersionMinor)] = 0;
    view.hints[ToInt(ViewHint::ContextProfile)] = k_hint_opengl_core_profile;
    view.hints[ToInt(ViewHint::ContextDebug)] = k_hint_false;
    view.hints[ToInt(ViewHint::RedBits)] = 8;
    view.hints[ToInt(ViewHint::GreenBits)] = 8;
    view.hints[ToInt(ViewHint::BlueBits)] = 8;
    view.hints[ToInt(ViewHint::AlphaBits)] = 8;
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
    auto view = (View*)calloc(1, sizeof(View));
    if (!view || !(view->impl = InitViewInternals())) {
        free(view);
        return nullptr;
    }

    SetDefaultHints(*view);
    SetString(view->strings[ToInt(StringHint::ClassName)], "Floe");

    return view;
}

void FreeView(View& view) {
    FreeViewInternals(view);

    for (auto const string : view.strings)
        free(string);

    free(&view);
}

void SetHandle(View& view, void* handle) { view.handle = handle; }

void* GetHandle(View const& view) { return view.handle; }

Status SetBackend(View& view, Backend const& backend) {
    view.backend = &backend;
    return Status::Success;
}

Status SetEventFunc(View& view, EventFunc event_func) {
    view.event_func = event_func;
    return Status::Success;
}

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

Status SetViewString(View& view, StringHint key, char const* value) {
    if (ToInt(key) >= ToInt(StringHint::Count)) return Status::BadParameter;

    SetString(view.strings[ToInt(key)], value);
    return ViewStringChanged(view, key, view.strings[ToInt(key)]);
}

Status SetParent(View& view, NativeView parent) {
    view.parent = parent;
    return Status::Success;
}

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

Status SetBlob(Span<u8>& dest, Span<u8 const> data) {
    if (!data.data) {
        free(dest.data);
        dest = {};
        return Status::Success;
    }

    auto const new_data = (u8*)realloc(dest.data, data.size + 1);
    if (!new_data) {
        free(dest.data);
        dest = {};
        return Status::NoMemory;
    }

    CopyMemory(new_data, data.data, data.size);
    new_data[data.size] = 0;

    dest = {new_data, data.size};
    return Status::Success;
}

void SetString(char*& dest, char const* string) {
    if (dest == string) return;

    auto const len = string ? NullTerminatedSize(string) : 0;
    if (!len) {
        free(dest);
        dest = nullptr;
        return;
    }

    auto const new_string = (char*)realloc(dest, len + 1);
    if (!new_string) return;

    dest = new_string;
    CopyMemory(dest, string, len + 1);
}

Status StoreSizeHint(View& view, SizeHint hint, u32 width, u32 height) {
    if (!IsValidSize(width, height)) return Status::BadParameter;

    view.size_hints[ToInt(hint)] = {.width = (u16)width, .height = (u16)height};
    return Status::Success;
}

void AppendFileUri(MallocArrayList<char>& uri_list, String path, path::Format format) {
    // A Windows network path (\\server\share) already starts with the separators for the URI's host.
    auto const has_host = format == path::Format::Windows && StartsWithSpan(path, "\\\\"_s);
    AppendSpan(uri_list, has_host ? "file:"_s : "file://"_s);
    if (!has_host && !path::StartsWithDirectorySeparator(path, format)) Append(uri_list, '/');

    for (auto const c : path) {
        if (path::IsDirectorySeparator(c, format)) {
            Append(uri_list, '/');
        } else if (IsAlphanum(c) || Contains("-._~:"_s, c)) {
            Append(uri_list, c);
        } else {
            constexpr auto k_hex_digits = "0123456789ABCDEF"_s;
            Append(uri_list, '%');
            Append(uri_list, k_hex_digits[(u8)c >> 4]);
            Append(uri_list, k_hex_digits[(u8)c & 0xF]);
        }
    }

    AppendSpan(uri_list, "\r\n"_s);
}

static Optional<String> FilePathFromUri(String uri, Arena& arena, path::Format format) {
    constexpr auto k_scheme = "file:"_s;
    if (!StartsWithCaseInsensitiveAscii(uri, k_scheme)) return k_nullopt;
    auto encoded_path = uri.SubSpan(k_scheme.size);

    String host {};
    if (StartsWithSpan(encoded_path, "//"_s)) {
        encoded_path = encoded_path.SubSpan(2);
        auto const path_start = Find(encoded_path, '/');
        if (!path_start) return k_nullopt;
        host = encoded_path.SubSpan(0, *path_start);
        encoded_path = encoded_path.SubSpan(*path_start);
    }
    if (!StartsWith(encoded_path, '/')) return k_nullopt;

    // On X11 the host is the name of the computer that the file is on: we assume that it's this one.
    auto const is_network_path =
        format == path::Format::Windows && host.size && !IsEqualToCaseInsensitiveAscii(host, "localhost"_s);
    if (format == path::Format::Windows && !is_network_path) encoded_path = encoded_path.SubSpan(1);

    auto const result = arena.Alloc<char>(host.size + 2 + encoded_path.size);
    usize size = 0;
    if (is_network_path) {
        result[size++] = '\\';
        result[size++] = '\\';
        for (auto const c : host)
            result[size++] = c;
    }

    for (usize char_index = 0; char_index < encoded_path.size; ++char_index) {
        auto c = encoded_path[char_index];
        if (c == '%' && char_index + 2 < encoded_path.size && IsHexDigit(encoded_path[char_index + 1]) &&
            IsHexDigit(encoded_path[char_index + 2])) {
            c = (char)*ParseInt(encoded_path.SubSpan(char_index + 1, 2), ParseIntBase::Hexadecimal);
            char_index += 2;
        } else if (c == '/' && format == path::Format::Windows) {
            c = '\\';
        }
        if (c == '\0') return k_nullopt;
        result[size++] = c;
    }

    if (!size) return k_nullopt;
    return String {result.data, size};
}

Span<String> FilePathsFromUriList(String uri_list, Arena& arena, path::Format format) {
    ArrayList<String> paths {};
    for (auto const line : SplitIterator {uri_list, '\n'}) {
        // Lines that start with # are comments, which have no scheme so they're skipped too.
        if (auto const path = FilePathFromUri(WhitespaceStripped(line), arena, format))
            Append(paths, arena, *path);
    }
    return ToOwnedSpan(paths, arena);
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

static bool MustConfigure(View const& view, ConfigureEvent const& configure) {
    return !MemoryIsEqual(&configure, &view.last_configure, sizeof(ConfigureEvent));
}

Status Configure(View& view, Event const& event) {
    ASSERT(event.type == EventType::Configure);
    if (!MustConfigure(view, event.configure)) return Status::Success;

    auto const status = view.event_func(view, event);
    view.last_configure = event.configure;
    return status;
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
            if ((event_status = view.backend->enter(view, nullptr)) == Status::Success) {
                event_status = view.event_func(view, event);
                leave_status = view.backend->leave(view, nullptr);
            }
            view.stage = ViewStage::Allocated;
            break;

        case EventType::Configure:
            if (MustConfigure(view, event.configure)) {
                if ((event_status = view.backend->enter(view, nullptr)) == Status::Success) {
                    event_status = Configure(view, event);
                    leave_status = view.backend->leave(view, nullptr);
                }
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

TEST_CASE(TestFileUris) {
    using namespace windowing;
    auto& arena = tester.scratch_arena;

    SUBCASE("decoding") {
        auto const posix = [&](String list) {
            return FilePathsFromUriList(list, arena, path::Format::Posix);
        };
        auto const windows = [&](String list) {
            return FilePathsFromUriList(list, arena, path::Format::Windows);
        };

        auto const paths = posix("# comment\r\nfile:///a/b%20c.txt\r\nhttp://x.com/y\r\n"
                                 "file://hostname/caf%C3%A9\r\nfile:/minimal\r\n"_s);
        REQUIRE_EQ(paths.size, 3u);
        CHECK_EQ(paths[0], "/a/b c.txt"_s);
        CHECK_EQ(paths[1], "/caf\xC3\xA9"_s);
        CHECK_EQ(paths[2], "/minimal"_s);

        // Only newlines, and no newline at the end.
        CHECK_EQ(posix("file:///a\nfile:///b"_s).size, 2u);

        // Malformed escapes are kept as they are.
        CHECK_EQ(posix("file:///100%"_s)[0], "/100%"_s);
        CHECK_EQ(posix("file:///a%2"_s)[0], "/a%2"_s);
        CHECK_EQ(posix("file:///a%zz"_s)[0], "/a%zz"_s);

        for (auto const invalid : Array {""_s,
                                         "\r\n"_s,
                                         "file:"_s,
                                         "file://"_s,
                                         "file://host"_s,
                                         "/a"_s,
                                         "file:relative"_s,
                                         "file:///a%00b"_s})
            CHECK_EQ(posix(invalid).size, 0u);

        CHECK_EQ(windows("file:///C:/My%20Files/a.zip"_s)[0], "C:\\My Files\\a.zip"_s);
        CHECK_EQ(windows("file://localhost/C:/a"_s)[0], "C:\\a"_s);
        CHECK_EQ(windows("file://server/share/a"_s)[0], "\\\\server\\share\\a"_s);
        CHECK_EQ(windows("file:///"_s).size, 0u);
    }

    SUBCASE("encoding") {
        MallocArrayList<char> list {};
        AppendFileUri(list, "C:\\a b\\#1 100%.zip"_s, path::Format::Windows);
        AppendFileUri(list, "\\\\server\\share\\caf\xC3\xA9"_s, path::Format::Windows);
        CHECK_EQ(list.Items(), "file:///C:/a%20b/%231%20100%25.zip\r\nfile://server/share/caf%C3%A9\r\n"_s);

        auto const paths = FilePathsFromUriList(list, arena, path::Format::Windows);
        REQUIRE_EQ(paths.size, 2u);
        CHECK_EQ(paths[0], "C:\\a b\\#1 100%.zip"_s);
        CHECK_EQ(paths[1], "\\\\server\\share\\caf\xC3\xA9"_s);

        Clear(list);
        AppendFileUri(list, "/a/b\\c"_s, path::Format::Posix);
        CHECK_EQ(list.Items(), "file:///a/b%5Cc\r\n"_s);
    }

    return k_success;
}

TEST_REGISTRATION(RegisterWindowingTests) { REGISTER_TEST(TestFileUris); }
