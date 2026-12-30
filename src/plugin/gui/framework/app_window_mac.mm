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

#include "base/os/misc_mac.hpp"

#include "app_window.hpp"

#define DIALOG_DELEGATE_CLASS MAKE_UNIQUE_OBJC_NAME(DialogDelegate)

// Owns everything shared with AppKit because AppKit can call into it from another thread, and can keep it
// alive after we've closed the picker. Nothing AppKit calls touches the AppWindow; the window polls for the
// response.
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
};

struct NativeAppWindowState {
    Optional<NativeFilePicker> picker {};
};

namespace native {

bool NativeFilePickerOnClientMessage(AppWindow&, uintptr, uintptr) { return false; }

// [main-thread]
bool PollNativeFilePicker(AppWindow& window) {
    ASSERT(g_is_logical_main_thread);

    auto& native = *window.native_state;

    if (!native.picker) return false;

    auto& native_file_picker = *native.picker;
    if (!native_file_picker.panel) return false;

    NSNumber* ns_response = native_file_picker.delegate.response;
    if (!ns_response) return false;

    ASSERT([NSThread isMainThread]);
    // When presented as a sheet, the panel may still be on-screen when the completion handler runs.
    [native_file_picker.panel orderOut:nil];
    window.frame_state.file_picker_results = {};
    window.file_picker_result_arena.Reset();

    bool update_gui = false;

    if ((NSModalResponse)ns_response.integerValue == NSModalResponseOK) {
        auto const append_result = [&](NSURL* url) {
            NSString* path = [[url path] stringByResolvingSymlinksInPath];
            auto utf8 = FromNullTerminated(path.UTF8String);
            ASSERT(path::IsAbsolute(utf8));
            ASSERT(IsValidUtf8(utf8));

            window.frame_state.file_picker_results.Append(window.file_picker_result_arena,
                                                          utf8.Clone(window.file_picker_result_arena));
        };

        if ([native_file_picker.panel isKindOfClass:[NSOpenPanel class]]) {
            auto open_panel = (NSOpenPanel*)native_file_picker.panel;

            for (auto const i : Range<NSUInteger>(open_panel.URLs.count))
                append_result(open_panel.URLs[i]);
        } else {
            auto save_panel = native_file_picker.panel;
            append_result(save_panel.URL);
        }
        update_gui = true;
    }

    native_file_picker.panel = nullptr; // release
    native_file_picker.delegate = nullptr; // release
    native.picker.Clear();

    return update_gui;
}

// [main-thread]
ErrorCodeOr<void> OpenNativeFilePicker(AppWindow& window, FilePickerDialogOptions const& options) {
    ASSERT(window.view);
    ASSERT(g_is_logical_main_thread);
    auto& native = *window.native_state;

    if (native.picker) return k_success;
    native.picker.Emplace();
    auto& native_file_picker = *native.picker;

    @try {
        ASSERT([NSThread isMainThread]);

        native_file_picker.delegate = [[DIALOG_DELEGATE_CLASS alloc] init];

        switch (options.type) {
            case FilePickerDialogOptions::Type::OpenFile:
            case FilePickerDialogOptions::Type::SelectFolder: {
                NSOpenPanel* open_panel = [NSOpenPanel openPanel];
                ASSERT(!native_file_picker.panel);
                native_file_picker.panel = (NSSavePanel*)open_panel; // retain

                if (options.filters.size) {
                    NSMutableArray<NSString*>* wildcard_filters = [NSMutableArray array];
                    for (auto const& filter : options.filters)
                        for (auto const& w : filter.wildcard_filters)
                            [wildcard_filters addObject:StringToNSString(w)];
                    native_file_picker.delegate.wildcard_filters = wildcard_filters;
                }
                open_panel.delegate = native_file_picker.delegate;

                open_panel.canChooseDirectories = options.type == FilePickerDialogOptions::Type::SelectFolder;
                open_panel.canChooseFiles = options.type == FilePickerDialogOptions::Type::OpenFile;
                open_panel.canCreateDirectories = YES;
                open_panel.allowsMultipleSelection = options.allow_multiple_selection;
                break;
            }
            case FilePickerDialogOptions::Type::SaveFile: {
                NSSavePanel* save_panel = [NSSavePanel savePanel];
                ASSERT(!native_file_picker.panel);
                native_file_picker.panel = (NSSavePanel*)save_panel; // retain

                if (options.default_filename)
                    save_panel.nameFieldStringValue = StringToNSString(*options.default_filename);
                break;
            }
        }

        auto panel = native_file_picker.panel;

        panel.title = StringToNSString(options.title);
        panel.showsResizeIndicator = YES;
        panel.showsHiddenFiles = NO;
        panel.canCreateDirectories = YES;
        if (options.default_folder)
            panel.directoryURL = [NSURL fileURLWithPath:StringToNSString(*options.default_folder)];

        // The block retains the delegate, so writing to it is safe even if the picker has been closed and the
        // window destroyed since.
        DIALOG_DELEGATE_CLASS* delegate = native_file_picker.delegate;
        // [thread-safe]
        auto const completion_handler = ^(NSModalResponse response) {
          delegate.response = @(response); // NOLINT(readability-redundant-parentheses): boxed expression
        };

        if (NSWindow* parent_window =
                ((__bridge NSView*)(void*)windowing::GetNativeView(window.view)).window) {
            [panel beginSheetModalForWindow:parent_window completionHandler:completion_handler];
        } else {
            [panel setLevel:NSModalPanelWindowLevel];
            [panel beginWithCompletionHandler:completion_handler];
        }

    } @catch (NSException* e) {
        LogError(ModuleName::Gui, "error opening native file picker: {}", e.description.UTF8String);
        return ErrorFromNSError([NSError errorWithDomain:@"" code:0 userInfo:nil]);
    }
    return k_success;
}

// [main-thread]
void CloseNativeFilePicker(AppWindow& window) {
    // On rare ocassions in Logic Pro 11.0.1 (CLAP-as-AUv2), we've actually found it's possible that [NSThread
    // isMainThread] is false here. However, this is still workable so long as it's at least the logical main
    // thread.
    ASSERT(g_is_logical_main_thread);

    auto& native = *window.native_state;

    if (!native.picker) return;
    auto& native_file_picker = *native.picker;
    if (!native_file_picker.panel) return;
    {
        // cancel: rather than close: it ends the sheet session on the parent window.
        if ([NSThread isMainThread]) {
            [native_file_picker.panel cancel:nil];
        } else {
            LogInfo(ModuleName::Gui, "Closing native file picker from non-main thread");
            // We assume here that there's a main thread regularly pumping the run loop.
            [native_file_picker.panel performSelectorOnMainThread:@selector(cancel:)
                                                       withObject:nil
                                                    waitUntilDone:YES];
        }
        native_file_picker.panel = nullptr; // release
        native_file_picker.delegate = nullptr; // release
    }
    native.picker.Clear();
}

f64 DoubleClickTimeMs(AppWindow const&) {
    auto result = [NSEvent doubleClickInterval] * 1000.0;
    if (result <= 0) result = 300;
    return result;
}

static NSScreen* ResolveScreen(void* native_window) {
    NSScreen* s = nil;

    if (native_window) {
        auto const view = (__bridge NSView*)native_window;
        auto const window = [view window];
        if (window) s = [window screen];
    }

    if (!s && NSApp) {
        auto const key_window = [NSApp keyWindow];
        if (key_window) s = [key_window screen];
    }
    if (!s) s = [NSScreen mainScreen];
    if (!s) {
        auto const screens = [NSScreen screens];
        if (screens && screens.count) s = screens[0];
    }

    return s;
}

// The sizes here are in points: on macOS, CLAP pixels are logical.

Optional<UiSize> ScreenSizeClapPixels(windowing::World*, void* native_window) {
    auto const screen = ResolveScreen(native_window);
    if (!screen) return k_nullopt;

    auto const size = [screen frame].size;
    if (size.width <= 0 || size.height <= 0) return k_nullopt;
    if (size.width > LargestRepresentableValue<u16>() || size.height > LargestRepresentableValue<u16>())
        return k_nullopt;

    return UiSize {(u16)size.width, (u16)size.height};
}

UiSize DefaultClapSize(void* native_window) {
    auto const screen = ({
        NSScreen* s = ResolveScreen(native_window);
        if (!s) return SizeWithAspectRatio(600, k_gui_aspect_ratio);
        s;
    });

    auto const points_per_inch = ({
        CGFloat v = 0.0;
        auto const description = [screen deviceDescription];
        NSNumber* const screen_number = description[@"NSScreenNumber"];

        if (screen_number) {
            auto const display_id = (CGDirectDisplayID)[screen_number unsignedIntValue];
            auto const physical_size_mm = CGDisplayScreenSize(display_id);

            if (physical_size_mm.width > 0 && physical_size_mm.height > 0) {
                auto const size_points = [[description objectForKey:NSDeviceSize] sizeValue];
                if (size_points.width > 0) v = size_points.width / (physical_size_mm.width / 25.4);
            }
        }

        if (v <= 2 || v >= 2000) v = 72.0;
        v;
    });

    auto const screen_size = ({
        auto const s = [screen frame].size;
        UiSize {
            (u16)Clamp<CGFloat>(s.width, 0, LargestRepresentableValue<u16>()),
            (u16)Clamp<CGFloat>(s.height, 0, LargestRepresentableValue<u16>()),
        };
    });

    return DefaultUiSizeInternal(screen_size, (f32)points_per_inch);
}

f64 ScaleFactor(AppWindow const& window, void* native_parent_hint) {
    // Once realised we must use the same scale factor as the windowing layer does, because it uses it to
    // convert the physical sizes we give it into the view's frame, and to convert mouse positions.
    if (window.view && windowing::GetNativeView(window.view)) return windowing::GetScaleFactor(window.view);

    auto const parent = native_parent_hint
                            ? native_parent_hint
                            : (window.view ? (void*)windowing::GetParent(window.view) : nullptr);
    auto const screen = ResolveScreen(parent);
    return screen ? [screen backingScaleFactor] : 1.0;
}

void OnSizeApplied(AppWindow& window) {
    auto const wrapper_view = (__bridge NSView*)(void*)windowing::GetNativeView(window.view);
    if (!wrapper_view) return;

    // The windowing layer sizes its wrapper view using the screen's scale factor, but the draw view inside it
    // using the view's own backing scale. When those disagree (the view isn't in a window yet, or its window
    // is between displays) the draw view ends up a different size to the wrapper: the GUI is drawn zoomed-in
    // and cropped, or shrunk into a corner. Autoresizing then preserves the difference. The draw view should
    // always exactly fill the wrapper.
    for (NSView* draw_view in wrapper_view.subviews)
        if (!NSEqualRects(draw_view.frame, wrapper_view.bounds)) [draw_view setFrame:wrapper_view.bounds];
}

void InitNativeState(AppWindow& window) { window.native_state = new NativeAppWindowState {}; }

void DeinitNativeState(AppWindow& window) { delete window.native_state; }

} // namespace native
