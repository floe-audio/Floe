// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#define Rect  MacRect
#define Delay MacDelay
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
#include <AppKit/AppKit.h>
#include <CoreServices/CoreServices.h>
#pragma clang diagnostic pop
#undef Rect
#undef Delay

#include "base/diagnostics/logger.hpp"
#include "base/os/misc.hpp"
#include "base/os/misc_mac.hpp"
#include "base/os/threading.hpp"

#include "native_file_picker.hpp"

#define DIALOG_DELEGATE_CLASS MAKE_UNIQUE_OBJC_NAME(DialogDelegate)

// Owns everything shared with AppKit because AppKit can call into it from another thread, and can keep it
// alive after we've closed the picker. Nothing AppKit calls touches the NativeFilePicker, which polls for
// the response.
@interface DIALOG_DELEGATE_CLASS : NSObject <NSOpenSavePanelDelegate>
@property(copy) NSArray<NSString*>* wildcard_filters; // NOLINT. nil if there are no filters.
@property(atomic, strong) NSNumber* response; // NOLINT. NSModalResponse, nil until the picker completes.
@end

@implementation DIALOG_DELEGATE_CLASS
// [thread-safe]
- (BOOL)panel:(id)sender shouldEnableURL:(NSURL*)url {
    if (!url) return NO;

    if (NSArray<NSString*>* wildcard_filters = self.wildcard_filters) {
        if (NSString* ns_filename = [url lastPathComponent]) {
            auto const filename = NSStringToString(ns_filename);
            for (NSString* w in wildcard_filters)
                if (MatchWildcard(NSStringToString(w), filename)) return YES;
        }

        if ([url isFileURL]) {
            if (auto const p = [url path]) {
                BOOL is_directory {};
                if ([[NSFileManager defaultManager] fileExistsAtPath:p isDirectory:&is_directory])
                    // Accept directories since they allow the user to browse in subfolders, but disable files
                    // since they must have already not matched the filters.
                    return is_directory ? YES : NO;
            }
        }
    }

    // There's either no filters, or there's various strange cases or error branches that could get us to
    // this codepath. We enable the file in any of these cases because it's better to err on the side of
    // giving the user more options.
    return YES;
}
@end

struct NativeFilePicker {
    NSSavePanel* panel = nullptr;
    DIALOG_DELEGATE_CLASS* delegate = nullptr; // Also used by the completion handler for any picker type.
    Arena results_arena {Malloc::Instance()};
};

NativeFilePicker* NewNativeFilePicker() { return new NativeFilePicker {}; }

void FreeNativeFilePicker(NativeFilePicker& picker) {
    CloseNativeFilePicker(picker);
    delete &picker;
}

// [main-thread]
Span<String const> TakeNativeFilePickerResults(NativeFilePicker& picker) {
    ASSERT(g_is_logical_main_thread);

    if (!picker.panel) return {};

    NSNumber* ns_response = picker.delegate.response;
    if (!ns_response) return {};

    ASSERT([NSThread isMainThread]);
    // When presented as a sheet, the panel may still be on-screen when the completion handler runs.
    [picker.panel orderOut:nil];

    ArrayList<String> paths {};

    if ((NSModalResponse)ns_response.integerValue == NSModalResponseOK) {
        auto const append_result = [&](NSURL* url) {
            NSString* path = [[url path] stringByResolvingSymlinksInPath];
            auto utf8 = FromNullTerminated(path.UTF8String);
            ASSERT(path::IsAbsolute(utf8));
            ASSERT(IsValidUtf8(utf8));

            Append(paths, picker.results_arena, utf8.Clone(picker.results_arena));
        };

        if ([picker.panel isKindOfClass:[NSOpenPanel class]]) {
            auto open_panel = (NSOpenPanel*)picker.panel;

            for (auto const i : Range<NSUInteger>(open_panel.URLs.count))
                append_result(open_panel.URLs[i]);
        } else {
            auto save_panel = picker.panel;
            append_result(save_panel.URL);
        }
    }

    picker.panel = nullptr; // release
    picker.delegate = nullptr; // release

    return ToOwnedSpan(paths, picker.results_arena);
}

// [main-thread]
ErrorCodeOr<void>
OpenNativeFilePicker(NativeFilePicker& picker, FilePickerDialogOptions const& options, void* parent_view) {
    ASSERT(parent_view);
    ASSERT(g_is_logical_main_thread);

    if (picker.panel) return k_success;
    picker.results_arena.Reset();

    @try {
        ASSERT([NSThread isMainThread]);

        picker.delegate = [[DIALOG_DELEGATE_CLASS alloc] init];

        switch (options.type) {
            case FilePickerDialogOptions::Type::OpenFile:
            case FilePickerDialogOptions::Type::SelectFolder: {
                NSOpenPanel* open_panel = [NSOpenPanel openPanel];
                ASSERT(!picker.panel);
                picker.panel = (NSSavePanel*)open_panel; // retain

                if (options.filters.size) {
                    NSMutableArray<NSString*>* wildcard_filters = [NSMutableArray array];
                    for (auto const& filter : options.filters)
                        for (auto const& w : filter.wildcard_filters)
                            [wildcard_filters addObject:StringToNSString(w)];
                    picker.delegate.wildcard_filters = wildcard_filters;
                }
                open_panel.delegate = picker.delegate;

                open_panel.canChooseDirectories = options.type == FilePickerDialogOptions::Type::SelectFolder;
                open_panel.canChooseFiles = options.type == FilePickerDialogOptions::Type::OpenFile;
                open_panel.canCreateDirectories = YES;
                open_panel.allowsMultipleSelection = options.allow_multiple_selection;
                break;
            }
            case FilePickerDialogOptions::Type::SaveFile: {
                NSSavePanel* save_panel = [NSSavePanel savePanel];
                ASSERT(!picker.panel);
                picker.panel = (NSSavePanel*)save_panel; // retain

                if (options.default_filename)
                    save_panel.nameFieldStringValue = StringToNSString(*options.default_filename);
                break;
            }
        }

        auto panel = picker.panel;

        panel.title = StringToNSString(options.title);
        panel.showsResizeIndicator = YES;
        panel.showsHiddenFiles = NO;
        panel.canCreateDirectories = YES;
        if (options.default_folder)
            panel.directoryURL = [NSURL fileURLWithPath:StringToNSString(*options.default_folder)];

        // The block retains the delegate, so writing to it is safe even if the picker has been closed and the
        // window destroyed since.
        DIALOG_DELEGATE_CLASS* delegate = picker.delegate;
        // [thread-safe]
        auto const completion_handler = ^(NSModalResponse response) {
          delegate.response = @(response); // NOLINT(readability-redundant-parentheses): boxed expression
        };

        if (NSWindow* parent_window = ((__bridge NSView*)parent_view).window) {
            [panel beginSheetModalForWindow:parent_window completionHandler:completion_handler];
        } else {
            [panel setLevel:NSModalPanelWindowLevel];
            [panel beginWithCompletionHandler:completion_handler];
        }

    } @catch (NSException* e) {
        LogError(ModuleName::Gui, "error opening native file picker: {}", e.description.UTF8String);
        picker.panel = nullptr; // release
        picker.delegate = nullptr; // release
        return ErrorFromNSError([NSError errorWithDomain:@"" code:0 userInfo:nil]);
    }
    return k_success;
}

// [main-thread]
void CloseNativeFilePicker(NativeFilePicker& picker) {
    // On rare ocassions in Logic Pro 11.0.1 (CLAP-as-AUv2), we've actually found it's possible that [NSThread
    // isMainThread] is false here. However, this is still workable so long as it's at least the logical main
    // thread.
    ASSERT(g_is_logical_main_thread);

    if (!picker.panel) return;
    {
        // cancel: rather than close: it ends the sheet session on the parent window.
        if ([NSThread isMainThread]) {
            [picker.panel cancel:nil];
        } else {
            LogInfo(ModuleName::Gui, "Closing native file picker from non-main thread");
            // We assume here that there's a main thread regularly pumping the run loop.
            [picker.panel performSelectorOnMainThread:@selector(cancel:) withObject:nil waitUntilDone:YES];
        }
        picker.panel = nullptr; // release
        picker.delegate = nullptr; // release
    }
}
