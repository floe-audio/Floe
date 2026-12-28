// Copyright 2025-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "gui/core/gui_library_images.hpp"

#include "build_resources/embedded_files.h"
#include "engine/engine.hpp"
#include "gui/elements/gui_constants.hpp"
#include "gui/framework/gui_frame.hpp"
#include "gui/framework/image.hpp"

enum class LibraryImageType : u8 { Icon, Background };

static String FilenameForLibraryImageType(LibraryImageType type) {
    switch (type) {
        case LibraryImageType::Icon: return "icon.png";
        case LibraryImageType::Background: return "background.jpg";
    }
    PanicIfReached();
    return {};
}

static Optional<sample_lib::LibraryPath> LibraryImagePath(sample_lib::Library const& lib,
                                                          LibraryImageType type) {
    switch (type) {
        case LibraryImageType::Icon: return lib.icon_image_path;
        case LibraryImageType::Background: return lib.background_image_path;
    }
    PanicIfReached();
    return {};
}

using ImagePixelsOrFailure = ValueOrError<ImageBytes, LibraryImages::LoadFailure>;

static ImagePixelsOrFailure ImagePixelsFromLibrary(sample_lib::LibraryId lib_id,
                                                   LibraryImageType type,
                                                   sample_lib_server::Server& server,
                                                   Arena& scratch_arena,
                                                   bool log_failure) {
    auto const filename = FilenameForLibraryImageType(type);

    // Must be read before the lookup: if scanning finishes in between, the library might have been added. The
    // lookup can itself start scanning, so request that first.
    sample_lib_server::RequestScanningOfUnscannedFolders(server);
    auto const was_scanning = sample_lib_server::AreLibrariesScanning(server);
    auto lib = sample_lib_server::FindLibraryRetained(server, lib_id);
    DEFER { lib.Release(); };
    if (!lib) {
        if (log_failure)
            Log(ModuleName::Gui,
                LogLevel::Warning,
                "{} not found when loading {}",
                sample_lib::LookupLibraryIdString(lib_id).ValueOr("Unknown library"_s),
                filename);
        return was_scanning ? LibraryImages::LoadFailure::Unavailable
                            : LibraryImages::LoadFailure::LibraryNotFound;
    }

    if (lib->file_format_specifics.tag == sample_lib::FileFormat::Mdata) {
        // Back in the Mirage days, some libraries didn't embed their own images, but instead got them from a
        // shared pool. We replicate that behaviour here.
        auto mirage_compat_lib =
            sample_lib_server::FindLibraryRetained(server, sample_lib::k_mirage_compat_library_id);
        DEFER { mirage_compat_lib.Release(); };

        if (mirage_compat_lib) {
            if (auto const dir = path::Directory(mirage_compat_lib->path); dir) {
                String const library_subdir = lib->name == "Wraith Demo" ? "Wraith" : lib->name;
                auto const path =
                    path::Join(scratch_arena, Array {*dir, "Images"_s, library_subdir, filename});
                auto outcome = DecodeImageFromFile(path, scratch_arena);
                if (outcome.HasValue()) return outcome.ReleaseValue();
            }
        }
    }

    auto const path_in_lib = LibraryImagePath(*lib, type);

    auto const err = [&](String middle,
                         Optional<ErrorCode> error,
                         LibraryImages::LoadFailure failure) -> ImagePixelsOrFailure {
        if (log_failure)
            Log(ModuleName::Gui, LogLevel::Warning, "{} {} {}, code: {}", lib->name, middle, filename, error);
        return failure;
    };

    if (!path_in_lib) return err("does not have", k_nullopt, LibraryImages::LoadFailure::Missing);

    auto reader = TRY_OR(lib->create_file_reader(*lib, *path_in_lib),
                         return err("error opening", error, LibraryImages::LoadFailure::Unavailable));

    auto const file_data =
        TRY_OR(reader.ReadOrFetchAll(scratch_arena),
               return err("error reading", error, LibraryImages::LoadFailure::Unavailable));

    auto pixels = TRY_OR(DecodeImage(file_data),
                         return err("error decoding", error, LibraryImages::LoadFailure::Missing));

    ASSERT(pixels.size.width && pixels.size.height, "ImageBytes cannot be empty");

    return pixels;
}

// Floe's own built-in resources (IRs and waveforms) don't ship an icon file; they use Floe's icon.
static bool UsesFloeIcon(sample_lib::LibraryId lib_id) {
    return lib_id == sample_lib::k_builtin_library_id || lib_id == sample_lib::k_waveform_library_id;
}

static Optional<ImageBytes> FloeIconPixels() {
    auto const image_data = EmbeddedIconImage();
    if (!image_data.size) return k_nullopt;
    auto outcome = DecodeImage({image_data.data, image_data.size});
    if (outcome.HasError()) return k_nullopt;
    return outcome.ReleaseValue();
}

LoadedLibraryIcon LoadLibraryIcon(LibraryIconLoad const& request) {
    Arena scratch_arena {PageAllocator::Instance()};
    auto const pixels = ({
        ImagePixelsOrFailure p = LibraryImages::LoadFailure::Missing;
        if (UsesFloeIcon(request.library_id)) {
            if (auto floe_icon = FloeIconPixels()) p = *floe_icon;
        } else {
            p = ImagePixelsFromLibrary(request.library_id,
                                       LibraryImageType::Icon,
                                       *request.server,
                                       scratch_arena,
                                       request.log_failure);
        }
        p;
    });
    if (pixels.HasError()) return {.failure = pixels.Error()};
    auto const source = pixels.ReleaseValue();
    auto const resized =
        ResizeImage(source, request.desired_width, ImagePixelsAllocator::Instance(), scratch_arena);
    if (!resized) return {.icon = source};
    source.Free(ImagePixelsAllocator::Instance());
    return {.icon = *resized};
}

LoadedLibraryBackgrounds LoadLibraryBackgrounds(LibraryBackgroundsLoad const& request) {
    constexpr BlurredImageBackgroundOptions k_blur_options {
        .downscale_factor = 29.13f / 100.0f,
        .brightness_scaling_exponent = 62.0f / 100.0f,
        .overlay_value = 14.77f / 100.0f,
        .overlay_alpha = 26.12f / 100.0f,
        .blur1_radius_percent = 55.0f / 100,
        .blur2_radius_percent = 2.47f / 100,
        .blur2_alpha = 12.92f / 100.0f,
    };

    Arena scratch_arena {PageAllocator::Instance()};

    auto const pixels_or_failure = ({
        ImagePixelsOrFailure p = LibraryImages::LoadFailure::Missing;
        if (request.library_id == k_default_background_lib_id) {
            auto const image_data = EmbeddedDefaultBackground();
            p = MUST(DecodeImage({image_data.data, image_data.size}));
        } else {
            p = ImagePixelsFromLibrary(request.library_id,
                                       LibraryImageType::Background,
                                       *request.server,
                                       scratch_arena,
                                       request.log_failure);
        }
        p;
    });

    if (pixels_or_failure.HasError()) return {.failure = pixels_or_failure.Error()};
    auto const pixels = pixels_or_failure.ReleaseValue();

    // If the image is quite a lot larger than we need, resize it down to avoid storing a huge image on the
    // GPU
    OwnedImageBytes background = pixels;
    if ((f32)pixels.size.width > (f32)request.window_width * 1.3f)
        if (auto const resized =
                ResizeImage(pixels, request.window_width, ImagePixelsAllocator::Instance(), scratch_arena))
            background = *resized;

    LoadedLibraryBackgrounds result {};

    if (request.load_blurred_background)
        result.blurred_background = CreateBlurredLibraryBackground(background.bytes,
                                                                   ImagePixelsAllocator::Instance(),
                                                                   scratch_arena,
                                                                   k_blur_options);

    if (request.load_background) result.background = Move(background);

    return result;
}

constexpr auto k_background_type_bits =
    Array {ToInt(LibraryImages::ImageType::Background), ToInt(LibraryImages::ImageType::BlurredBackground)};

LibraryImages GetLibraryImages(LibraryImagesTable& table,
                               imgui::Context&,
                               sample_lib::LibraryId lib_id,
                               sample_lib_server::Server& server,
                               LibraryImagesTypes needed_types) {
    ASSERT(g_is_logical_main_thread);

    auto e = table.table.FindOrInsertGrowIfNeeded(table.arena, lib_id, {});
    auto& images = e.element.data;

    if (e.inserted) images.needs_reload.SetAll();

    if ((needed_types & LibraryImagesTypes::Icon) &&
        images.needs_reload.Get(ToInt(LibraryImages::ImageType::Icon))) {
        if (!images.icon_load.in_progress) {
            images.icon_load.in_progress = true;
            auto& pending = NewRequest(table.icon_loads);
            pending.request = {
                .library_id = lib_id,
                .generation = images.generation,
                .server = &server,
                .log_failure = !images.icon_load.failure.HasValue(),
                .desired_width = CheckedCast<u16>(Ceil(WwToPixels(k_library_icon_standard_size)) * 2),
            };
            Submit(table.icon_loads, table.thread_pool, pending);
        }

        images.needs_reload.Clear(ToInt(LibraryImages::ImageType::Icon));
    }

    if ((needed_types & LibraryImagesTypes::Backgrounds) &&
        images.needs_reload.AnySetInSpan(k_background_type_bits)) {
        if (!images.backgrounds_load.in_progress) {
            images.backgrounds_load.in_progress = true;
            auto& pending = NewRequest(table.backgrounds_loads);
            pending.request = {
                .library_id = lib_id,
                .generation = images.generation,
                .server = &server,
                .log_failure = !images.backgrounds_load.failure.HasValue(),
                .load_background = images.needs_reload.Get(ToInt(LibraryImages::ImageType::Background)) != 0,
                .load_blurred_background =
                    images.needs_reload.Get(ToInt(LibraryImages::ImageType::BlurredBackground)) != 0,
                .window_width = GuiIo().in.window_size.width,
            };
            Submit(table.backgrounds_loads, table.thread_pool, pending);
        }

        images.needs_reload.ClearBits(k_background_type_bits);
    }

    return images;
}

static void Invalidate(LibraryImages& imgs, Renderer& renderer) {
    ++imgs.generation;
    imgs.icon_load.failure = k_nullopt;
    imgs.backgrounds_load.failure = k_nullopt;
    if (imgs.icon) renderer.DestroyImageID(*imgs.icon);
    if (imgs.background) renderer.DestroyImageID(*imgs.background);
    if (imgs.blurred_background) renderer.DestroyImageID(*imgs.blurred_background);
}

void InvalidateLibraryImages(LibraryImagesTable& table,
                             sample_lib::LibraryId library_id,
                             Renderer& renderer) {
    ASSERT(g_is_logical_main_thread);

    if (auto imgs = table.table.Find(library_id)) Invalidate(*imgs, renderer);
}

void InvalidateAllLibraryImages(LibraryImagesTable& table, Renderer& renderer) {
    ASSERT(g_is_logical_main_thread);

    for (auto [_, imgs, _] : table.table)
        Invalidate(imgs, renderer);
}

void Shutdown(LibraryImagesTable& table) {
    ASSERT(g_is_logical_main_thread);

    Shutdown(table.icon_loads, table.thread_pool);
    Shutdown(table.backgrounds_loads, table.thread_pool);
}

static void
RecordLoadFailure(LibraryImages::LoadState& state, LibraryImages::LoadFailure failure, u64 wakeup_id) {
    state.failure = failure;
    auto const retry_seconds = ({
        f64 s = 0;
        switch (failure) {
            case LibraryImages::LoadFailure::Missing: break;
            case LibraryImages::LoadFailure::LibraryNotFound: s = 10.0; break;
            case LibraryImages::LoadFailure::Unavailable: s = 1.0; break;
        }
        s;
    });
    if (retry_seconds == 0) return;
    state.retry_time = TimePoint::Now() + retry_seconds;
    GuiIo().out.SetTimedWakeup(wakeup_id, state.retry_time);
}

static bool ShouldLoad(LibraryImages::LoadState const& state) {
    if (!state.failure) return true;
    switch (*state.failure) {
        case LibraryImages::LoadFailure::Missing: return false;
        case LibraryImages::LoadFailure::LibraryNotFound:
        case LibraryImages::LoadFailure::Unavailable: return TimePoint::Now() >= state.retry_time;
    }
    PanicIfReached();
    return false;
}

bool IsSettled(LibraryImages const& imgs) {
    if (imgs.icon_load.in_progress) return false;
    if (imgs.backgrounds_load.in_progress) return false;
    if (imgs.icon_load.failure == LibraryImages::LoadFailure::Unavailable) return false;
    if (imgs.backgrounds_load.failure == LibraryImages::LoadFailure::Unavailable) return false;
    return true;
}

void BeginFrame(LibraryImagesTable& table) {
    ASSERT(g_is_logical_main_thread);

    auto& renderer = *GuiIo().in.renderer;

    while (auto loaded = TryCollect(table.icon_loads, table.thread_pool)) {
        auto const lib_id = loaded->request.library_id;
        auto& imgs = *table.table.Find(lib_id);
        imgs.icon_load.in_progress = false;
        if (loaded->request.generation != imgs.generation) continue;

        if (loaded->result.icon) {
            imgs.icon = CreateImageIdChecked(renderer, loaded->result.icon.Take());
            imgs.icon_load.failure = k_nullopt;
        } else {
            ASSERT(loaded->result.failure.HasValue());
            RecordLoadFailure(imgs.icon_load, *loaded->result.failure, Hash(lib_id) ^ SourceLocationHash());
        }
    }

    while (auto loaded = TryCollect(table.backgrounds_loads, table.thread_pool)) {
        auto const lib_id = loaded->request.library_id;
        auto& imgs = *table.table.Find(lib_id);
        imgs.backgrounds_load.in_progress = false;
        if (loaded->request.generation != imgs.generation) continue;

        auto& result = loaded->result;
        if (result.failure) {
            RecordLoadFailure(imgs.backgrounds_load, *result.failure, Hash(lib_id) ^ SourceLocationHash());
        } else {
            if (result.background) imgs.background = CreateImageIdChecked(renderer, result.background.Take());
            if (result.blurred_background)
                imgs.blurred_background = CreateImageIdChecked(renderer, result.blurred_background.Take());
            imgs.backgrounds_load.failure = k_nullopt;
        }
    }

    // Check if we need to reload any images. We don't actually do the loading here because we want to defer
    // it to the point where we know that the images are actually needed.
    for (auto [_, imgs, _] : table.table) {
        imgs.needs_reload.ClearAll();

        if (!renderer.ImageIdIsValid(imgs.icon) && ShouldLoad(imgs.icon_load))
            imgs.needs_reload.Set(ToInt(LibraryImages::ImageType::Icon));

        if (ShouldLoad(imgs.backgrounds_load)) {
            if (!renderer.ImageIdIsValid(imgs.background))
                imgs.needs_reload.Set(ToInt(LibraryImages::ImageType::Background));
            if (!renderer.ImageIdIsValid(imgs.blurred_background))
                imgs.needs_reload.Set(ToInt(LibraryImages::ImageType::BlurredBackground));
        }
    }
}
