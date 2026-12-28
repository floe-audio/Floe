// Copyright 2025-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "base/threading/async_operation.hpp"

#include "gui/framework/gui_imgui.hpp"
#include "gui/framework/image.hpp"
#include "servers/sample_library_server.hpp"

// Images for a particular sample library.
struct LibraryImages {
    enum class LoadFailure : u8 {
        Missing, // The library doesn't have this image. Not retried.
        // The library isn't installed. Slowly retried because a newly added library sends no change
        // notification.
        LibraryNotFound,
        Unavailable, // The library couldn't be found mid-scan, or couldn't be read. Retried soon.
    };

    struct LoadState {
        bool in_progress {};
        Optional<LoadFailure> failure {};
        TimePoint retry_time {};
    };

    enum class ImageType : u8 { Icon, Background, BlurredBackground, Count };

    Optional<ImageID> icon {};
    Optional<ImageID> background {};
    Optional<ImageID> blurred_background {};
    LoadState icon_load {};
    LoadState backgrounds_load {};

    // Incremented on invalidation. Results from loads that were requested before it are discarded.
    u32 generation {};

    // Per-frame state.
    Bitset<ToInt(ImageType::Count)> needs_reload {};
};

struct LibraryIconLoad {
    sample_lib::LibraryId library_id {};
    u32 generation {};
    sample_lib_server::Server* server {};
    bool log_failure {};
    u16 desired_width {};
};

struct LoadedLibraryIcon {
    OwnedImageBytes icon {};
    Optional<LibraryImages::LoadFailure> failure {};
};

struct LibraryBackgroundsLoad {
    sample_lib::LibraryId library_id {};
    u32 generation {};
    sample_lib_server::Server* server {};
    bool log_failure {};
    bool load_background {};
    bool load_blurred_background {};
    u16 window_width {};
};

struct LoadedLibraryBackgrounds {
    OwnedImageBytes background {};
    OwnedImageBytes blurred_background {};
    Optional<LibraryImages::LoadFailure> failure {};
};

LoadedLibraryIcon LoadLibraryIcon(LibraryIconLoad const& request);
LoadedLibraryBackgrounds LoadLibraryBackgrounds(LibraryBackgroundsLoad const& request);

struct LibraryImagesTable {
    ThreadPool& thread_pool;
    AsyncOperation<LibraryIconLoad, LoadedLibraryIcon> icon_loads;
    AsyncOperation<LibraryBackgroundsLoad, LoadedLibraryBackgrounds> backgrounds_loads;

    // Entries are never removed until Shutdown: they are small and very infrequently changing. We do free
    // the pixel data and GPU resources.
    Arena arena {PageAllocator::Instance()}; // Never reset.
    HashTable<sample_lib::LibraryId, LibraryImages, NoHash> table {};
};

enum class LibraryImagesTypes : u8 {
    Icon = 1 << 0,
    Backgrounds = 1 << 1,
    All = Icon | Backgrounds,
};
BITWISE_OPERATORS(LibraryImagesTypes)

// Very efficiently retrieves library images for a given library - starting any asynchronous loading if
// needed. Use needed_types to trigger loading only for the images you need.
LibraryImages GetLibraryImages(LibraryImagesTable& table,
                               imgui::Context& imgui,
                               sample_lib::LibraryId library_id,
                               sample_lib_server::Server& server,
                               LibraryImagesTypes needed_types = LibraryImagesTypes::All);

// True when no load is in progress or pending a quick retry. Libraries that aren't installed count as
// settled.
bool IsSettled(LibraryImages const& imgs);

void BeginFrame(LibraryImagesTable& table);
void Shutdown(LibraryImagesTable& table);
void InvalidateLibraryImages(LibraryImagesTable& table, sample_lib::LibraryId library_id, Renderer& renderer);
void InvalidateAllLibraryImages(LibraryImagesTable& table, Renderer& renderer);
