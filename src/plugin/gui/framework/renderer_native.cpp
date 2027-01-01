// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "renderer_native.hpp"

#include "base/diagnostics/logger.hpp"
#include "base/diagnostics/tracy_wrapped.hpp"

#include "build_resources/embedded_files.h"
#include "fonts.hpp"

static constexpr ErrorCodeCategory k_graphics_error_category = {
    .category_id = "GFX",
    .message = [](Writer& writer, ErrorCode e) -> ErrorCodeOr<void> {
        return FormatToWriter(writer, "graphics error {} (0x{x})", e.code, (u32)e.code);
    },
};

ErrorCode GraphicsError(char const* debug_msg, s64 code) {
    return ErrorCode(k_graphics_error_category, code, debug_msg);
}

static_assert(sizeof(DrawVert) == 20);
static_assert(offsetof(DrawVert, pos) == 0);
static_assert(offsetof(DrawVert, uv) == 8);
static_assert(offsetof(DrawVert, col) == 16);
static_assert(sizeof(DrawIdx) == 4);

bool NativeRenderer::ReadyForFrame() {
    ZoneScoped;
    if (!CollectPreviousFrame()) return false;
    if (retry_time && TimePoint::Now() < retry_time) return false;
    return DeviceIsLost() || CanStartFrame();
}

bool NativeRenderer::FrameWasLost() {
    CollectPreviousFrame();
    return frame_lost;
}

ErrorCodeOr<void>
NativeRenderer::Render(Span<DrawList*> draw_lists, UiSize window_size, void*, bool wants_next_frame) {
    ZoneScoped;
    if (draw_lists.size == 0) return k_success;

    // The backend can set these too.
    frame_lost = false;
    retry_time = {};

    auto const recovering = DeviceIsLost();
    if (recovering) LogWarning(ModuleName::Gui, "The graphics device was lost, creating a new one");
    auto const outcome =
        recovering ? RecoverDevice() : RenderFrame(draw_lists, window_size, wants_next_frame);

    // The draw lists refer to textures that went with the old device. The next frame recreates them.
    if (recovering) frame_lost = true;
    if (outcome.HasError()) {
        frame_lost = true;
        retry_time = TimePoint::Now() + k_retry_delay_seconds;
    }
    return outcome;
}

Optional<Renderer::ScreenshotPixels> NativeRenderer::Screenshot(Span<DrawList*> draw_lists,
                                                                Optional<Rect> region,
                                                                UiSize window_size,
                                                                Allocator& arena) {
    ZoneScoped;
    // A failed or recovering Render() leaves draw lists that can refer to textures that no longer exist.
    if (DeviceIsLost() || frame_lost) return k_nullopt;

    auto const left = region ? Max(0, (int)region->x) : 0;
    auto const top = region ? Max(0, (int)region->y) : 0;
    auto const width = Min(region ? (int)region->w : (int)window_size.width, (int)window_size.width - left);
    auto const height = Min(region ? (int)region->h : (int)window_size.height, (int)window_size.height - top);
    if (width <= 0 || height <= 0) return k_nullopt;

    auto const outcome = ReadBack(draw_lists, {(u32)left, (u32)top, (u32)width, (u32)height}, arena);
    if (outcome.HasError()) {
        LogError(ModuleName::Gui, "Failed to take screenshot: {}", outcome.Error());
        return k_nullopt;
    }

    auto const rgba = outcome.Value();
    auto const num_pixels = (usize)width * (usize)height;
    ASSERT_EQ(rgba.size, num_pixels * 4);
    auto const rgb = arena.Alloc<u8>(num_pixels * 3);
    for (auto const pixel_index : Range(num_pixels))
        for (auto const channel : Range(3uz))
            rgb[(pixel_index * 3) + channel] = rgba[(pixel_index * 4) + channel];
    return ScreenshotPixels {.rgb = rgb, .size = {(u16)width, (u16)height}};
}

ErrorCodeOr<void> NativeRenderer::CreateFontTexture(FontAtlas& atlas) {
    ZoneScoped;
    ASSERT(font_texture == invalid_texture);
    ASSERT(atlas.fonts.size > 0);

    unsigned char* pixels = nullptr;
    int width = 0;
    int height = 0;
    atlas.GetTexDataAsAlpha8(&pixels, &width, &height);
    ASSERT(pixels != nullptr);
    auto const max_size = MaxTextureSize();
    if (!max_size) return GraphicsError("no graphics device");
    if (width > (int)max_size || height > (int)max_size)
        return GraphicsError("font texture is larger than the GPU supports");

    font_texture = TRY(CreateGpuTexture(pixels, {(u16)width, (u16)height}, PixelFormat::R8));
    atlas.ClearTexData();
    return k_success;
}

void NativeRenderer::DestroyFontTexture() {
    if (font_texture != invalid_texture) DestroyTexture(font_texture);
}

ErrorCodeOr<TextureHandle> NativeRenderer::CreateTexture(TexturePixels pixels) {
    ZoneScoped;
    DEFER { pixels.release(pixels.data, nullptr); };
    ASSERT(pixels.size.width && pixels.size.height);

    if (pixels.bytes_per_pixel == 4) return CreateGpuTexture(pixels.data, pixels.size, PixelFormat::Rgba8);

    // GPUs generally don't support 3-byte pixels.
    ASSERT(pixels.bytes_per_pixel == 3);
    Arena scratch {PageAllocator::Instance()};
    auto const num_pixels = (usize)pixels.size.width * pixels.size.height;
    auto const rgba = scratch.Alloc<u32>(num_pixels);
    for (auto const pixel_index : Range(num_pixels)) {
        auto const* source = pixels.data + (pixel_index * 3);
        rgba[pixel_index] = (u32)source[0] | ((u32)source[1] << 8) | ((u32)source[2] << 16) | (0xffu << 24);
    }
    return CreateGpuTexture((u8 const*)rgba.data, pixels.size, PixelFormat::Rgba8);
}

void ForEachDrawBatch(DrawBatchOptions const& options, FunctionRef<void(DrawBatch const&)> function) {
    auto const invalid_texture = options.renderer.invalid_texture;
    auto const font_texture = options.renderer.font_texture;
    u32 first_vertex = 0;
    u32 first_index = 0;
    for (auto const* draw_list : options.draw_lists) {
        auto command_first_index = first_index;
        for (auto const& cmd : draw_list->cmd_buffer) {
            DEFER { command_first_index += cmd.elem_count; };
            auto const scissor = ScissorForClipRect(cmd.clip_rect, options.framebuffer_size);
            if (cmd.elem_count == 0 || scissor.IsEmpty()) continue;

            // Commands use the font atlas unless they name another texture.
            auto const is_image = cmd.texture_id != invalid_texture && cmd.texture_id != font_texture;
            auto const texture = is_image ? cmd.texture_id : font_texture;
            if (texture == invalid_texture) continue;

            function({
                .scissor = scissor,
                .texture = texture,
                .is_image = is_image,
                .num_indices = cmd.elem_count,
                .first_index = command_first_index,
                .first_vertex = first_vertex,
            });
        }
        first_vertex += (u32)draw_list->vtx_buffer.size;
        first_index += (u32)draw_list->idx_buffer.size;
    }
}

GeometrySize GeometrySizeInBytes(Span<DrawList*> draw_lists) {
    GeometrySize result {};
    for (auto const* draw_list : draw_lists) {
        result.vertices += draw_list->vtx_buffer.size * sizeof(DrawVert);
        result.indices += draw_list->idx_buffer.size * sizeof(DrawIdx);
    }
    return result;
}

void WriteGeometry(Span<DrawList*> draw_lists, u8* vertices, u8* indices) {
    ZoneScoped;
    for (auto const* draw_list : draw_lists) {
        auto const vertices_size = draw_list->vtx_buffer.size * sizeof(DrawVert);
        auto const indices_size = draw_list->idx_buffer.size * sizeof(DrawIdx);
        if (vertices_size) CopyMemory(vertices, draw_list->vtx_buffer.data, vertices_size);
        if (indices_size) CopyMemory(indices, draw_list->idx_buffer.data, indices_size);
        vertices += vertices_size;
        indices += indices_size;
    }
}

f32x2 PixelsToClip(UiSize window_size) {
    return {2.0f / (f32)window_size.width, 2.0f / (f32)window_size.height};
}

void SwapRedAndBlue(Span<u8> rgba) {
    ASSERT(rgba.size % 4 == 0);
    for (usize pixel = 0; pixel < rgba.size; pixel += 4)
        Swap(rgba[pixel], rgba[pixel + 2]);
}

// Tests
// ============================================================

#include "base/testing/test_framework.hpp"

#include "gui/windowing/windowing.hpp"

static constexpr UiSize k_test_window_size {640, 400};

struct TestScene {
    explicit TestScene(Renderer& renderer, Arena& arena) : draw_list {renderer, fonts, arena} {}
    Fonts fonts;
    DrawList draw_list;
};

static TexturePixels TestImage(Allocator& arena, u16 bytes_per_pixel) {
    constexpr UiSize k_size {64, 48};
    auto const pixels = arena.Alloc<u8>((usize)k_size.width * k_size.height * bytes_per_pixel);
    for (auto const index : Range(pixels.size))
        pixels[index] = (u8)((index * 37) ^ (index >> 5));
    return {
        .data = pixels.data,
        .size = k_size,
        .bytes_per_pixel = bytes_per_pixel,
        .release = [](void*, void*) {},
    };
}

static ErrorCodeOr<void> DrawTestScene(TestScene& scene, Renderer& renderer, Arena& arena) {
    if (!scene.fonts.atlas.fonts.size || renderer.font_texture == renderer.invalid_texture) {
        renderer.DestroyFontTexture();
        scene.fonts.atlas.Clear();
        auto const ttf = EmbeddedRoboto();
        scene.fonts.atlas.AddFontFromMemoryTTF((void*)ttf.data,
                                               ttf.size,
                                               17,
                                               {.font_data_reference_only = true},
                                               scene.fonts.atlas.GetGlyphRangesDefaultAudioPlugin());
        TRY(renderer.CreateFontTexture(scene.fonts.atlas));
    }
    auto const rgb = TRY(renderer.CreateImageID(TestImage(arena, 3)));
    auto const rgba = TRY(renderer.CreateImageID(TestImage(arena, 4)));

    auto& d = scene.draw_list;
    d.BeginDraw();
    scene.fonts.Push(0u);
    d.AddRectFilled({.pos = 0, .size = {640, 400}}, 0xff503020);
    d.AddRectFilled({.pos = {20, 20}, .size = {300, 120}},
                    Brush::Linear({20, 20}, {320, 140}, {0xff2040ff, 0x00ff8020}),
                    12);
    d.AddLine({10, 390}, {630, 160}, 0x80ffffff, 1.5f);
    d.AddText(f32x2 {30.5f, 40}, 0xffffffff, "The quick brown fox jumps over the lazy dog 0123456789");
    d.AddImageRect(*renderer.GetTextureFromImage(rgb), {.pos = {340, 20}, .size = {128, 96}});
    d.PushClipRect({.pos = {480.4f, 30.6f}, .size = {60.3f, 50}});
    d.AddImageRect(*renderer.GetTextureFromImage(rgba),
                   {.pos = {470, 20}, .size = {150, 100}},
                   0,
                   1,
                   0xc0ffffff);
    d.PopClipRect();
    // Entirely outside the window: the commands after it must still use the right indices.
    d.PushClipRect({.pos = {700, 30}, .size = 50});
    d.AddRectFilled({.pos = {700, 30}, .size = 50}, 0xff0000ff);
    d.PopClipRect();
    d.AddText(f32x2 {30.25f, 200}, 0x90a0ffa0, "After the clipped rectangle");
    scene.fonts.Pop();
    d.EndDraw();
    return k_success;
}

static ErrorCodeOr<Renderer::ScreenshotPixels> RenderTestScene(Renderer& renderer, Arena& arena) {
    TestScene scene {renderer, arena};
    // Twice, since the first frame differs in having textures to upload.
    for (auto const _ : Range(2)) {
        TRY(DrawTestScene(scene, renderer, arena));
        DrawList* draw_lists[] = {&scene.draw_list};
        TRY(renderer.Render(draw_lists, k_test_window_size, nullptr, false));
    }
    DrawList* draw_lists[] = {&scene.draw_list};
    auto const pixels = renderer.Screenshot(draw_lists, k_nullopt, k_test_window_size, arena);
    if (!pixels) return GraphicsError("no screenshot");
    return *pixels;
}

static u32 NumThreadsInProcess(Allocator& arena) {
    if constexpr (!IS_LINUX) return 0;
    auto const status = ReadEntireFile("/proc/self/status", arena);
    if (status.HasError()) return 0;
    auto const position = FindSpan(status.Value(), "Threads:\t"_s);
    if (!position) return 0;
    return (u32)ParseInt(status.Value().SubSpan(*position + 9), ParseIntBase::Decimal).ValueOr(0);
}

TEST_CASE(TestNativeRenderer) {
    auto& arena = tester.scratch_arena;
    auto const num_threads_before = NumThreadsInProcess(arena);

    auto* renderer = CreateNativeRenderer();
    DEFER { delete renderer; };
    {
        Stopwatch const stopwatch {};
        auto const outcome = renderer->Init(k_test_window_size, nullptr, nullptr);
        if (outcome.HasError()) {
            // The other platforms always have a driver.
            if constexpr (!IS_LINUX) return outcome.Error();
            LOG_WARNING("Skipping: no Vulkan driver: {}", outcome.Error());
            return k_success;
        }
        tester.log.Info("Created in {.1} ms. {}",
                        stopwatch.MillisecondsElapsed(),
                        renderer->graphics_device_info);
    }

    SUBCASE("draws the scene") {
        auto const pixels = TRY(RenderTestScene(*renderer, arena));
        REQUIRE(pixels.size == k_test_window_size);
        REQUIRE_EQ(pixels.rgb.size, (usize)k_test_window_size.width * k_test_window_size.height * 3);
        // Nothing but the background covers the bottom-right corner.
        auto const corner = pixels.rgb.SubSpan(pixels.rgb.size - 3);
        CHECK_EQ(corner[0], 0x20);
        CHECK_EQ(corner[1], 0x30);
        CHECK_EQ(corner[2], 0x50);
    }

    SUBCASE("screenshot of a region") {
        TestScene scene {*renderer, arena};
        TRY(DrawTestScene(scene, *renderer, arena));
        DrawList* draw_lists[] = {&scene.draw_list};
        TRY(renderer->Render(draw_lists, k_test_window_size, nullptr, false));
        auto const full = renderer->Screenshot(draw_lists, k_nullopt, k_test_window_size, arena);
        // Partly outside the window.
        auto const region = renderer->Screenshot(draw_lists,
                                                 Rect {.pos = {400, 60}, .size = {500, 77}},
                                                 k_test_window_size,
                                                 arena);
        REQUIRE(full);
        REQUIRE(region);
        CHECK(region->size == UiSize {240, 77});
        for (auto const row : Range(77uz))
            CHECK(region->rgb.SubSpan(row * 240 * 3, 240uz * 3) ==
                  full->rgb.SubSpan((((row + 60) * 640) + 400) * 3, 240uz * 3));
    }

    SUBCASE("resizing") {
        for (auto const size : Array {UiSize {640, 400}, UiSize {320, 200}, UiSize {900, 700}}) {
            TestScene scene {*renderer, arena};
            TRY(DrawTestScene(scene, *renderer, arena));
            DrawList* draw_lists[] = {&scene.draw_list};
            TRY(renderer->Render(draw_lists, size, nullptr, false));
            auto const pixels = renderer->Screenshot(draw_lists, k_nullopt, size, arena);
            REQUIRE(pixels);
            CHECK(pixels->size == size);
        }
    }

    SUBCASE("a lost device is replaced") {
        auto const before = TRY(RenderTestScene(*renderer, arena));

        auto* other_window = CreateNativeRenderer();
        DEFER { delete other_window; };
        TRY(other_window->Init(k_test_window_size, nullptr, nullptr));
        TRY(RenderTestScene(*other_window, arena));

        renderer->MarkDeviceLost();
        for (auto* window : Array {renderer, other_window}) {
            CHECK(window->DeviceIsLost());
            CHECK(window->ReadyForFrame());
            TestScene scene {*window, arena};
            TRY(DrawTestScene(scene, *window, arena));
            DrawList* draw_lists[] = {&scene.draw_list};
            TRY(window->Render(draw_lists, k_test_window_size, nullptr, false));
            CHECK(window->FrameWasLost());
            CHECK(!window->DeviceIsLost());
            CHECK(window->font_texture == window->invalid_texture);
            auto const after = TRY(RenderTestScene(*window, arena));
            CHECK(!window->FrameWasLost());
            CHECK(after.rgb == before.rgb);
        }
    }

    SUBCASE("no device, as after a failed recovery") {
        renderer->Deinit();
        renderer->MarkDeviceLost();
        CHECK(renderer->DeviceIsLost());
        TestScene scene {*renderer, arena};
        CHECK(DrawTestScene(scene, *renderer, arena).HasError());
    }

    renderer->Deinit();
    CHECK_EQ(NumThreadsInProcess(arena), num_threads_before);

    return k_success;
}

struct TestWindow {
    windowing::View* view;
    UiSize size;
    NativeRenderer* renderer;
    TestScene* scene;
    u32 num_frames;
    u32 num_skipped;
    u32 num_failed;
    f64 max_render_ms;
    f64 total_render_ms;
    bool exposed;
    bool waiting_for_redraw;
};

// Draws to real windows, which the other tests can't do. It's off by default because the windows are in the
// way of whoever is using the computer.
TEST_CASE(TestNativeRendererWindows) {
    auto& arena = tester.scratch_arena;
    if (!tester.allow_windows_on_screen) {
        tester.log.Info("Skipping: needs --allow-windows-on-screen");
        return k_success;
    }

    windowing::InitApplication();

    Array<TestWindow, 2> windows {};
    for (auto& window : windows) {
        window.view = windowing::NewView();
        REQUIRE(window.view);
        window.size = k_test_window_size;
        windowing::SetViewString(*window.view, windowing::StringHint::ClassName, "FloeRendererTest"_s);
        windowing::SetHandle(*window.view, &window);
        windowing::SetBackend(*window.view, windowing::StubBackend());
        windowing::SetEventFunc(*window.view, [](windowing::View& view, windowing::Event const& event) {
            auto& test_window = *(TestWindow*)windowing::GetHandle(view);
            if (event.type == windowing::EventType::Expose) test_window.exposed = true;
            if (event.type == windowing::EventType::Configure)
                test_window.size = {event.configure.width, event.configure.height};
            return windowing::Status::Success;
        });
        windowing::SetViewHint(*window.view, windowing::ViewHint::Resizable, true);
        windowing::SetSizeHint(*window.view,
                               windowing::SizeHint::Default,
                               k_test_window_size.width,
                               k_test_window_size.height);
        REQUIRE(windowing::Realize(*window.view) == windowing::Status::Success);
        REQUIRE(windowing::Show(*window.view, windowing::ShowCommand::Raise) == windowing::Status::Success);
        window.renderer = CreateNativeRenderer();
        TRY(window.renderer->Init(k_test_window_size,
                                  (void*)windowing::GetNativeView(*window.view),
                                  windowing::GetNativeDisplay(*window.view)));
        window.scene = new TestScene {*window.renderer, arena};
    }
    DEFER {
        for (auto& window : windows) {
            delete window.scene;
            window.renderer->Deinit();
            delete window.renderer;
            windowing::Unrealize(*window.view);
            windowing::FreeView(*window.view);
        }
    };

    // In the Redraws phase, a window that skips a frame doesn't try again until the renderer asks it to draw.
    enum class Phase : u8 { Steady, Redraws, Resizing, LostDevice, Count };
    for (auto const phase : EnumIterator<Phase>()) {
        // Metal frames don't wait for the display, so it doesn't ask for redraws.
        if (IS_MACOS && phase == Phase::Redraws) continue;
        constexpr f64 k_phase_seconds = 1.5;
        for (auto& window : windows) {
            window.exposed = false;
            window.waiting_for_redraw = false;
            window.num_frames = 0;
            window.num_skipped = 0;
            window.num_failed = 0;
            window.max_render_ms = 0;
            window.total_render_ms = 0;
        }
        if (phase == Phase::LostDevice) windows[0].renderer->MarkDeviceLost();

        Stopwatch const stopwatch {};
        u32 step = 0;
        while (stopwatch.SecondsElapsed() < k_phase_seconds) {
            ++step;
            for (auto& window : windows) {
                windowing::Update(*window.view, 0.001);
                if (phase == Phase::Resizing && step % 8 == 0)
                    windowing::SetSizeHint(*window.view,
                                           windowing::SizeHint::Current,
                                           640 + ((step * 3) % 300),
                                           400 + ((step * 2) % 200));
                if (phase == Phase::Redraws && window.waiting_for_redraw && !window.exposed) continue;
                window.exposed = false;
                if (!window.renderer->ReadyForFrame()) {
                    ++window.num_skipped;
                    window.waiting_for_redraw = true;
                    continue;
                }
                window.waiting_for_redraw = false;
                auto const size = window.size;
                if (phase == Phase::Resizing) window.renderer->DestroyAllTextures();
                if (!window.renderer->DeviceIsLost())
                    TRY(DrawTestScene(*window.scene, *window.renderer, arena));
                DrawList* draw_lists[] = {&window.scene->draw_list};
                Stopwatch const render_stopwatch {};
                if (auto const outcome = window.renderer->Render(draw_lists, size, nullptr, false);
                    outcome.HasError()) {
                    ++window.num_failed;
                    tester.log.Info("Render failed: {}", outcome.Error());
                }
                auto const render_ms = render_stopwatch.MillisecondsElapsed();
                window.max_render_ms = Max(window.max_render_ms, render_ms);
                window.total_render_ms += render_ms;
                ++window.num_frames;
                window.renderer->DestroyAllTextures();
            }
        }

        for (auto const& window : windows) {
            tester.log.Info("{}: {} frames, {} skips, {} failures, Render() took {.2} ms, at most {.2} ms",
                            EnumToString(phase),
                            window.num_frames,
                            window.num_skipped,
                            window.num_failed,
                            window.total_render_ms / Max(window.num_frames, 1u),
                            window.max_render_ms);
            CHECK_GTE(window.num_frames, 10u);
            CHECK(!window.renderer->DeviceIsLost());
        }
    }

    return k_success;
}

TEST_REGISTRATION(RegisterNativeRendererTests) {
    REGISTER_TEST(TestNativeRenderer);
    REGISTER_TEST(TestNativeRendererWindows);
}
