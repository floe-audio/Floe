// Copyright 2025-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include <errno.h>
#include <pugl/gl.h>
#include <stdio.h>

#include "app_window.hpp"

//
#define KeyCode XKeyCode
#define Font    XFont
#include <X11/Xlib.h>
#undef KeyCode
#undef Font

struct NativeAppWindowState {
    bool picker;
};

namespace native {

void CloseNativeFilePicker(AppWindow&) {}
bool NativeFilePickerOnClientMessage(AppWindow&, uintptr, uintptr) { return false; }
bool PollNativeFilePicker(AppWindow&) { return false; }

f64 DoubleClickTimeMs(AppWindow const&) {
    // IMPROVE: get this somehow from the machine
    return 300.0;
}

UiSize DefaultUiSizeFromDpi(void*) {
    return SizeWithAspectRatio(CheckedCast<u16>(k_default_gui_width_inches * k_default_dpi),
                               k_gui_aspect_ratio);
}

// NOTE: this is the X11 virtual screen, which spans all monitors in a multi-monitor setup. Per-monitor
// bounds would need XRandR.
Optional<UiSize> ScreenSizePhysicalPixels(PuglWorld* world, void*) {
    if (!world) return k_nullopt;
    auto display = (Display*)puglGetNativeWorld(world);
    if (!display) return k_nullopt;

    auto const width = DisplayWidth(display, DefaultScreen(display));
    auto const height = DisplayHeight(display, DefaultScreen(display));
    if (width <= 0 || height <= 0) return k_nullopt;
    if (width > LargestRepresentableValue<u16>() || height > LargestRepresentableValue<u16>())
        return k_nullopt;

    return UiSize {(u16)width, (u16)height};
}

// Single-quoted so the shell treats everything literally; a ' is written as '\''.
static ErrorCodeOr<void> WriteShellQuoted(Writer& command, String str) {
    TRY(command.WriteChar('\''));
    for (auto const c : str)
        if (c == '\'')
            TRY(command.WriteChars("'\\''"_s));
        else
            TRY(command.WriteChar(c));
    TRY(command.WriteChar('\''));
    return k_success;
}

ErrorCodeOr<void> OpenNativeFilePicker(AppWindow& window, FilePickerDialogOptions const& args) {
    ASSERT(g_is_logical_main_thread);
    auto& native = *window.native_state;

    if (native.picker) return k_success;

    if (args.default_folder) ASSERT(path::IsAbsolute(*args.default_folder));

    // This implementation is blocking, so we only need to check for recursion.
    native.picker = true;
    DEFER { native.picker = false; };

    window.frame_state.file_picker_results.Clear();
    window.file_picker_result_arena.ResetCursorAndConsolidateRegions();

    // IMPROVE: use Gtk Dialog directly instead of zenity so that we can associate the dialog with the window
    // so that there is better UX for the dialog appearing on top of the window.

    // IMPROVE: be more considered with buffer size
    Array<char, 3000> command_storage;
    FixedWriter command {command_storage};
    TRY(command.writer.WriteChars("zenity --file-selection "_s));
    TRY(command.writer.WriteChars("--title="_s));
    TRY(WriteShellQuoted(command.writer, args.title));
    TRY(command.writer.WriteChar(' '));
    if (args.default_folder) {
        TRY(command.writer.WriteChars("--filename="_s));
        TRY(WriteShellQuoted(command.writer, *args.default_folder));
        // Trailing slash is necessary for Zenity to set the folder.
        TRY(command.writer.WriteChars("/ "_s));
    }
    // Zenity expects: --file-filter='Name|*.ext1 *.ext2'
    for (auto const& f : args.filters) {
        Array<char, 1000> filter_arg_storage;
        FixedWriter filter_arg {filter_arg_storage};
        TRY(fmt::FormatToWriter(filter_arg.writer, "{}|", f.description));
        for (auto const [index, w] : Enumerate(f.wildcard_filters)) {
            if (index) TRY(filter_arg.writer.WriteChar(' '));
            TRY(filter_arg.writer.WriteChars(w));
        }
        TRY(command.writer.WriteChars("--file-filter="_s));
        TRY(WriteShellQuoted(command.writer, filter_arg.WrittenString()));
        TRY(command.writer.WriteChar(' '));
    }

    if (args.allow_multiple_selection) TRY(command.writer.WriteChars("--multiple "_s));

    switch (args.type) {
        case FilePickerDialogOptions::Type::SelectFolder: {
            TRY(command.writer.WriteChars("--directory "_s));
            break;
        }
        case FilePickerDialogOptions::Type::OpenFile: {
            break;
        }
        case FilePickerDialogOptions::Type::SaveFile: {
            TRY(command.writer.WriteChars("--save "_s));
            break;
        }
    }

    // IMPROVE: we don't need to block, we could use a thread.
    // IMPROVE: don't use a fixed size buffer
    // IMPROVE: is fgets safe?

    TRY(command.writer.WriteChar('\0'));
    if (command.truncated) return FilesystemErrnoErrorCode(E2BIG);

    FILE* f = popen((char const*)command.Written().data, "r");
    if (!f) return FilesystemErrnoErrorCode(errno);

    char filenames[8000];
    auto const read_ok = fgets(filenames, ArraySize(filenames), f) != nullptr;
    pclose(f);

    // Cancelling the dialog produces no output.
    if (!read_ok) return k_success;

    auto output = FromNullTerminated(filenames);
    LogDebug({}, "zenity output: {}", output);

    while (output.size && Last(output) == '\n')
        output.RemoveSuffix(1);

    for (auto part : SplitIterator {output, '|'})
        if (path::IsAbsolute(part))
            window.frame_state.file_picker_results.Append(window.file_picker_result_arena.Clone(part),
                                                          window.file_picker_result_arena);
    return k_success;
}

int FdFromPuglWorld(PuglWorld* world) {
    auto display = (Display*)puglGetNativeWorld(world);
    return ConnectionNumber(display);
}

// The CLAP API says that we need to use XEMBED protocol. Pugl doesn't do that so we need to do it ourselves.
void X11SetParent(PuglView* view, uintptr parent) {
    auto display = (Display*)puglGetNativeWorld(puglGetWorld(view));
    auto window = (Window)puglGetNativeView(view);
    ASSERT(window);

    XReparentWindow(display, window, (Window)parent, 0, 0);
    XFlush(display);

    Atom embed_info_atom = XInternAtom(display, "_XEMBED_INFO", 0);
    constexpr u32 k_xembed_protocol_version = 0;
    constexpr u32 k_xembed_flags = 0;
    u32 embed_info_data[2] = {k_xembed_protocol_version, k_xembed_flags};
    XChangeProperty(display,
                    window,
                    embed_info_atom,
                    embed_info_atom,
                    sizeof(embed_info_data[0]) * 8,
                    PropModeReplace,
                    (u8*)embed_info_data,
                    ArraySize(embed_info_data));
}

void InitNativeState(AppWindow& window) { window.native_state = new NativeAppWindowState {}; }

void DeinitNativeState(AppWindow& window) { delete window.native_state; }

} // namespace native
