// Copyright 2025-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include <errno.h>
#include <stdio.h>

#include "base/diagnostics/logger.hpp"
#include "base/os/filesystem.hpp"
#include "base/os/threading.hpp"

#include "native_file_picker.hpp"

struct NativeFilePicker {
    bool open {};
    Arena results_arena {Malloc::Instance()};
    Span<String const> results {};
};

NativeFilePicker* NewNativeFilePicker() { return new NativeFilePicker {}; }

void FreeNativeFilePicker(NativeFilePicker& picker) { delete &picker; }

// There's nothing to close: opening blocks.
void CloseNativeFilePicker(NativeFilePicker&) {}

Span<String const> TakeNativeFilePickerResults(NativeFilePicker& picker) {
    ASSERT(g_is_logical_main_thread);
    return Exchange(picker.results, {});
}

// Single-quoted so the shell treats everything literally; a ' is written as '\''.
static void AppendShellQuoted(MemoryWriter& command, String str) {
    command.AppendChar('\'');
    for (auto const c : str)
        if (c == '\'')
            command.Append("'\\''"_s);
        else
            command.AppendChar(c);
    command.AppendChar('\'');
}

ErrorCodeOr<void>
OpenNativeFilePicker(NativeFilePicker& picker, FilePickerDialogOptions const& options, void*) {
    ASSERT(g_is_logical_main_thread);

    if (picker.open) return k_success;

    if (options.default_folder) ASSERT(path::IsAbsolute(*options.default_folder));

    // This implementation is blocking, so we only need to check for recursion.
    picker.open = true;
    DEFER { picker.open = false; };

    picker.results = {};
    picker.results_arena.Reset();

    // IMPROVE: use Gtk Dialog directly instead of zenity so that we can associate the dialog with the window
    // so that there is better UX for the dialog appearing on top of the window.

    // IMPROVE: be more considered with buffer size
    Array<char, 3000> command_storage;
    FixedWriter command {command_storage};
    command.Append("zenity --file-selection "_s);
    command.Append("--title="_s);
    AppendShellQuoted(command, options.title);
    command.AppendChar(' ');
    if (options.default_folder) {
        command.Append("--filename="_s);
        AppendShellQuoted(command, *options.default_folder);
        // Trailing slash is necessary for Zenity to set the folder.
        command.Append("/ "_s);
    }
    // Zenity expects: --file-filter='Name|*.ext1 *.ext2'
    for (auto const& f : options.filters) {
        Array<char, 1000> filter_arg_storage;
        FixedWriter filter_arg {filter_arg_storage};
        FormatAppend(filter_arg, "{}|", f.description);
        for (auto const [index, w] : Enumerate(f.wildcard_filters)) {
            if (index) filter_arg.AppendChar(' ');
            filter_arg.Append(w);
        }
        command.Append("--file-filter="_s);
        AppendShellQuoted(command, filter_arg.WrittenString());
        command.AppendChar(' ');
    }

    if (options.allow_multiple_selection) command.Append("--multiple "_s);

    switch (options.type) {
        case FilePickerDialogOptions::Type::SelectFolder: {
            command.Append("--directory "_s);
            break;
        }
        case FilePickerDialogOptions::Type::OpenFile: {
            break;
        }
        case FilePickerDialogOptions::Type::SaveFile: {
            command.Append("--save "_s);
            break;
        }
    }

    // IMPROVE: we don't need to block, we could use a thread.
    // IMPROVE: don't use a fixed size buffer
    // IMPROVE: is fgets safe?

    command.AppendChar('\0');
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

    ArrayList<String> paths {};
    for (auto part : SplitIterator {output, '|'})
        if (path::IsAbsolute(part)) Append(paths, picker.results_arena, picker.results_arena.Clone(part));
    picker.results = ToOwnedSpan(paths, picker.results_arena);
    return k_success;
}
