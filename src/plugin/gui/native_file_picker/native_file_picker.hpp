// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once
#include "base/foundation/foundation.hpp"

// The operating system's dialogs for choosing files and folders. All functions are main-thread only.

struct FilePickerDialogOptions {
    enum class Type : u8 { SaveFile, OpenFile, SelectFolder };

    struct FileFilter {
        FileFilter Clone(Allocator& a) const;
        String description;
        Span<String const> wildcard_filters;
    };

    FilePickerDialogOptions Clone(Allocator& a) const;

    Type type {Type::OpenFile};
    String title {"Select File"};
    Optional<String> default_folder {};
    Optional<String> default_filename {};
    Span<FileFilter const> filters {};
    bool allow_multiple_selection {};
    // Windows only. If true, default_folder overrides Windows' per-app MRU; otherwise it's only a hint
    // used when no MRU exists for the dialog.
    bool force_default_folder {};
};

struct NativeFilePicker;

NativeFilePicker* NewNativeFilePicker();
void FreeNativeFilePicker(NativeFilePicker& picker); // Closes it if it's open.

// Does nothing if it's already open. parent_view is the window that the dialog belongs to: a HWND or NSView*.
// Linux: this blocks until the dialog is closed, and parent_view isn't used.
ErrorCodeOr<void>
OpenNativeFilePicker(NativeFilePicker& picker, FilePickerDialogOptions const& options, void* parent_view);

void CloseNativeFilePicker(NativeFilePicker& picker);

// Call this regularly. Once the user has chosen, returns the absolute paths a single time. They're valid
// until the picker is next opened or is freed. Returns an empty span if there's nothing new, or the user
// cancelled.
Span<String const> TakeNativeFilePickerResults(NativeFilePicker& picker);
