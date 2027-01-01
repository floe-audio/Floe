// Copyright 2025-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include <windows.h>
//
#include <shlobj.h>

#include "base/os/undef_windows_macros.h"
//

#include "base/foundation/foundation.hpp"
#include "base/os/misc.hpp"
#include "base/os/misc_windows.hpp"
#include "base/os/threading.hpp"

#include "shared/app/error_reporting.hpp"

#include "native_file_picker.hpp"

struct NativeFilePicker {
    HANDLE thread {}; // Set from when the picker is opened until its results are taken or it's closed.

    // Used by the thread while it's running.
    FilePickerDialogOptions options {};
    HWND parent {};
    Arena arena {Malloc::Instance(), 256};
    Span<String const> results {};
};

#define HRESULT_TRY(windows_call)                                                                            \
    if (auto hr = windows_call; !SUCCEEDED(hr)) {                                                            \
        return Win32ErrorCode(HresultToWin32(hr), #windows_call);                                            \
    }

static void JoinThread(NativeFilePicker& picker) {
    auto const wait_result = WaitForSingleObject(picker.thread, INFINITE);
    ASSERT_NEQ(wait_result, WAIT_FAILED);
    CloseHandle(picker.thread);
    picker.thread = nullptr;
}

NativeFilePicker* NewNativeFilePicker() { return new NativeFilePicker {}; }

void FreeNativeFilePicker(NativeFilePicker& picker) {
    CloseNativeFilePicker(picker);
    delete &picker;
}

void CloseNativeFilePicker(NativeFilePicker& picker) {
    if (!picker.thread) return;
    PostThreadMessageW(GetThreadId(picker.thread), WM_CLOSE, 0, 0);
    JoinThread(picker);
}

Span<String const> TakeNativeFilePickerResults(NativeFilePicker& picker) {
    ASSERT(g_is_logical_main_thread);
    if (!picker.thread || WaitForSingleObject(picker.thread, 0) != WAIT_OBJECT_0) return {};
    JoinThread(picker);
    return Exchange(picker.results, {});
}

static ErrorCodeOr<Span<String const>>
RunFilePicker(FilePickerDialogOptions const& args, Arena& arena, HWND parent) {
    auto const ids = ({
        struct Ids {
            IID rclsid;
            IID riid;
        };
        Ids i;
        switch (args.type) {
            case FilePickerDialogOptions::Type::SaveFile: {
                i.rclsid = CLSID_FileSaveDialog;
                i.riid = IID_IFileSaveDialog;
                break;
            }
            case FilePickerDialogOptions::Type::OpenFile:
            case FilePickerDialogOptions::Type::SelectFolder: {
                i.rclsid = CLSID_FileOpenDialog;
                i.riid = IID_IFileOpenDialog;
                break;
            }
        }
        i;
    });

    ArenaStartingFixed<2000> scratch_arena {Malloc::Instance()};

    IFileDialog* f {};
    HRESULT_TRY(CoCreateInstance(ids.rclsid, nullptr, CLSCTX_ALL, ids.riid, (void**)&f));
    ASSERT(f);
    DEFER { f->Release(); };

    if (args.default_folder) {
        ASSERT(args.default_folder->size);
        ASSERT(IsValidUtf8(*args.default_folder));
        ASSERT(path::IsAbsolute(*args.default_folder));

        auto wide_dir = WidenAllocNullTerm(scratch_arena, *args.default_folder).Value();
        Replace(wide_dir, L'/', L'\\');
        IShellItem* item = nullptr;
        // SHCreateItemFromParsingName can fail with ERROR_FILE_NOT_FOUND. We only set the default folder
        // if it succeeds.
        if (auto const hr = SHCreateItemFromParsingName(wide_dir.data, nullptr, IID_PPV_ARGS(&item));
            SUCCEEDED(hr)) {
            ASSERT(item);
            DEFER { item->Release(); };

            if (args.force_default_folder)
                f->SetFolder(item);
            else
                f->SetDefaultFolder(item);
        }
    }

    if (args.default_filename && args.type == FilePickerDialogOptions::Type::SaveFile) {
        auto wide_filename = WidenAllocNullTerm(scratch_arena, *args.default_filename).Value();
        f->SetFileName(wide_filename.data);
    }

    if (args.filters.size) {
        auto const win32_filters = scratch_arena.Alloc<COMDLG_FILTERSPEC>(args.filters.size);

        // Windows expects semicolon-separated patterns: "*.ext1;*.ext2"
        for (auto const [filter_index, filter] : Enumerate(args.filters)) {
            AllocatingWriter combined_spec {scratch_arena};
            for (auto const [index, w] : Enumerate(filter.wildcard_filters)) {
                if (index) combined_spec.AppendChar(';');
                combined_spec.Append(w);
            }

            win32_filters[filter_index] = COMDLG_FILTERSPEC {
                .pszName = WidenAllocNullTerm(scratch_arena, filter.description).Value().data,
                .pszSpec = WidenAllocNullTerm(scratch_arena, combined_spec.WrittenString()).Value().data,
            };
        }
        f->SetFileTypes((UINT)win32_filters.size, win32_filters.data);
    }

    {
        auto wide_title = WidenAllocNullTerm(scratch_arena, args.title).Value();
        HRESULT_TRY(f->SetTitle(wide_title.data));
    }

    {
        DWORD flags = 0;
        HRESULT_TRY(f->GetOptions(&flags));
        HRESULT_TRY(f->SetOptions(flags | FOS_FORCEFILESYSTEM));
    }

    if (args.type == FilePickerDialogOptions::Type::SelectFolder) {
        DWORD flags = 0;
        HRESULT_TRY(f->GetOptions(&flags));
        HRESULT_TRY(f->SetOptions(flags | FOS_PICKFOLDERS));
    }

    auto const multiple_selection = ids.rclsid == CLSID_FileOpenDialog && args.allow_multiple_selection;
    if (multiple_selection) {
        DWORD flags = 0;
        HRESULT_TRY(f->GetOptions(&flags));
        HRESULT_TRY(f->SetOptions(flags | FOS_ALLOWMULTISELECT));
    }

    if (parent) ASSERT(IsWindow(parent));

    if (auto hr = f->Show(parent); hr != S_OK) {
        if (hr == HRESULT_FROM_WIN32(ERROR_CANCELLED)) return Span<String const> {};
        return Win32ErrorCode(HresultToWin32(hr), "Show()");
    }

    auto utf8_path_from_shell_item = [&](IShellItem* p_item) -> ErrorCodeOr<MutableString> {
        PWSTR wide_path = nullptr;
        HRESULT_TRY(p_item->GetDisplayName(SIGDN_FILESYSPATH, &wide_path));
        DEFER { CoTaskMemFree(wide_path); };

        auto narrow_path = Narrow(arena, FromNullTerminated(wide_path)).Value();
        narrow_path.size = path::TrimDirectorySeparatorsEnd(narrow_path).size;
        ASSERT(path::IsAbsolute(narrow_path));
        return narrow_path;
    };

    if (!multiple_selection) {
        IShellItem* p_item = nullptr;
        HRESULT_TRY(f->GetResult(&p_item));
        DEFER { p_item->Release(); };

        auto span = arena.Alloc<String>(1);
        span[0] = arena.Clone(TRY(utf8_path_from_shell_item(p_item)));
        return span;
    } else {
        IShellItemArray* p_items = nullptr;
        HRESULT_TRY(((IFileOpenDialog*)f)->GetResults(&p_items));
        DEFER { p_items->Release(); };

        DWORD count;
        HRESULT_TRY(p_items->GetCount(&count));
        auto result = arena.Alloc<String>(CheckedCast<usize>(count));
        for (auto const item_index : Range(count)) {
            IShellItem* p_item = nullptr;
            HRESULT_TRY(p_items->GetItemAt(item_index, &p_item));
            DEFER { p_item->Release(); };

            result[item_index] = arena.Clone(TRY(utf8_path_from_shell_item(p_item)));
        }
        return result;
    }
}

// COM initialisation is confusing. To help clear things up:
// - "Apartment" is a term used in COM to describe a threading isolation model.
// - CoInitializeEx sets the apartment model for the calling thread.
// - COINIT_APARTMENTTHREADED (0x2) creates a Single-Threaded Apartment (STA):
//   - Objects can only be accessed by the thread that created them
//   - COM provides message pumping infrastructure
//   - Access from other threads is marshaled through the message queue
// - COINIT_MULTITHREADED (0x0) creates a Multi-Threaded Apartment (MTA):
//   - Objects can be accessed by any thread in the MTA
//   - No automatic message marshaling or pumping
//   - Objects must implement their own thread synchronization
// - UI components like dialogs require a message pump, so they must be used in an STA.
//   Microsoft states:
//     "Note: The multi-threaded apartment is intended for use by non-GUI threads. Threads in
//     multi-threaded apartments should not perform UI actions. This is because UI threads require a
//     message pump, and COM does not pump messages for threads in a multi-threaded apartment."
//   By "multi-threaded apartment" they mean COINIT_MULTITHREADED.
//
// For UI components like IFileDialog, we need COM with COINIT_APARTMENTTHREADED. If the main thread
// thread is already initialised with COINIT_MULTITHREADED, we _cannot_ use UI components because the
// thread does not have a message pump.
//
// As an audio plugin, we can't know for sure the state of COM when we're called. So for robustness, we
// need to create a new thread to handle the file picker where we can guarantee the correct COM.
//
// Some additional information regarding IFileDialog:
// - IFileDialog::Show() will block until the dialog is closed.
// - IFileDialog::Show() will pump it's own messages, but first it _requires_ you to pump messages for the
//   parent HWND that you pass in. You will be sent WM_SHOWWINDOW for example. You must consume this event
//   otherwise IFileDialog::Show() will block forever, and never show its own dialog.

ErrorCodeOr<void>
OpenNativeFilePicker(NativeFilePicker& picker, FilePickerDialogOptions const& options, void* parent_view) {
    ASSERT(g_is_logical_main_thread);

    if (picker.thread) return k_success;

    picker.arena.Reset();
    picker.options = options.Clone(picker.arena);
    picker.parent = (HWND)parent_view;
    picker.results = {};
    picker.thread = CreateThread(
        nullptr,
        0,
        [](void* p) -> DWORD {
            try {
                auto& picker = *(NativeFilePicker*)p;

                auto const hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
                ASSERT(SUCCEEDED(hr), "new thread couldn't initialise COM");
                DEFER { CoUninitialize(); };

                picker.results = TRY_OR(RunFilePicker(picker.options, picker.arena, picker.parent), {
                    ReportError(ErrorLevel::Error, SourceLocationHash(), "file picker failed: {}", error);
                    return 0;
                });
            } catch (PanicException) {
            }
            return 0;
        },
        &picker,
        0,
        nullptr);
    ASSERT(picker.thread);

    return k_success;
}
