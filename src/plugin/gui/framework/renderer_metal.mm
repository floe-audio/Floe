// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

// The macOS part of our own GPU renderer, see renderer_native.hpp.
//
// - Getting a window's next drawable can block for up to a second, so each window has a serial dispatch queue
//   that does that and everything after it. Render() only copies what the queue needs.
// - We don't give Metal any completion handlers. It can hold on to them after we've finished waiting, by
// which
//   time the plugin might have been unloaded. We also define no Objective-C classes, whose names would clash
//   when two versions of Floe are loaded.

#define Rect  MacRect
#define Delay MacDelay
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
#import <AppKit/AppKit.h>
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>
#pragma clang diagnostic pop
#undef Rect
#undef Delay

#include "base/diagnostics/logger.hpp"
#include "base/diagnostics/tracy_wrapped.hpp"
#include "base/foundation/foundation.hpp"
#include "base/os/threading.hpp"

#include "renderer_native.hpp"

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
static constexpr u8 k_vertex_msl[] = {
#embed "../shaders/generated/VertexMain.metal"
};
static constexpr u8 k_image_fragment_msl[] = {
#embed "../shaders/generated/ImageFragmentMain.metal"
};
static constexpr u8 k_atlas_fragment_msl[] = {
#embed "../shaders/generated/AtlasFragmentMain.metal"
};
#pragma clang diagnostic pop

// CAMetalLayer doesn't support RGBA8.
constexpr auto k_target_format = MTLPixelFormatBGRA8Unorm;

// The shader's constants are buffer 0.
constexpr NSUInteger k_vertices_buffer_index = 1;

static ErrorCode MetalError(char const* debug_msg, NSError* error) {
    if (error) LogError(ModuleName::Gui, "{}: {}", debug_msg, error.localizedDescription.UTF8String);
    return GraphicsError(debug_msg, error ? error.code : 0);
}

// Shared device
// ============================================================

struct MetalDevice {
    u32 num_users;
    bool lost; // Users should release this and acquire a new device.
    id<MTLDevice> device;
    id<MTLCommandQueue> queue;
    id<MTLRenderPipelineState> image_pipeline;
    id<MTLRenderPipelineState> atlas_pipeline;
    id<MTLSamplerState> sampler;
};

// Only touched by the main thread, as are all GUIs.
static MetalDevice* g_metal_device {};

static id<MTLDevice> ChooseMetalDevice() {
    // Macs with two GPUs have a low-power one, which is plenty for us. The default is the other, and using it
    // costs battery life.
    for (id<MTLDevice> device in MTLCopyAllDevices())
        if (device.lowPower && !device.removable) return device;
    return MTLCreateSystemDefaultDevice();
}

static ErrorCodeOr<void> CreateMetalFunction(id<MTLDevice> device,
                                             Span<u8 const> source,
                                             NSString* name,
                                             __strong id<MTLFunction>& result) {
    ZoneScoped;
    // Compiled here because only Apple's tools can compile it earlier. macOS caches the result.
    auto options = [[MTLCompileOptions alloc] init];
    options.languageVersion = MTLLanguageVersion2_3; // macOS 11
    NSError* error = nil;
    auto library = [device newLibraryWithSource:[[NSString alloc] initWithBytes:source.data
                                                                         length:source.size
                                                                       encoding:NSUTF8StringEncoding]
                                        options:options
                                          error:&error];
    if (!library) return MetalError("compile shader", error);
    result = [library newFunctionWithName:name];
    if (!result) return GraphicsError("shader function is missing");
    return k_success;
}

static ErrorCodeOr<void> CreateMetalPipeline(id<MTLDevice> device,
                                             id<MTLFunction> vertex,
                                             id<MTLFunction> fragment,
                                             __strong id<MTLRenderPipelineState>& result) {
    auto vertex_layout = [MTLVertexDescriptor vertexDescriptor];
    vertex_layout.attributes[0].format = MTLVertexFormatFloat2;
    vertex_layout.attributes[0].offset = offsetof(DrawVert, pos);
    vertex_layout.attributes[1].format = MTLVertexFormatFloat2;
    vertex_layout.attributes[1].offset = offsetof(DrawVert, uv);
    vertex_layout.attributes[2].format = MTLVertexFormatUChar4Normalized;
    vertex_layout.attributes[2].offset = offsetof(DrawVert, col);
    for (NSUInteger attribute_index = 0; attribute_index < 3; ++attribute_index)
        vertex_layout.attributes[attribute_index].bufferIndex = k_vertices_buffer_index;
    vertex_layout.layouts[k_vertices_buffer_index].stride = sizeof(DrawVert);

    auto desc = [[MTLRenderPipelineDescriptor alloc] init];
    desc.vertexFunction = vertex;
    desc.fragmentFunction = fragment;
    desc.vertexDescriptor = vertex_layout;
    // Alpha accumulates rather than being blended like a colour channel, otherwise drawing something
    // translucent onto the opaque window would make the window itself translucent.
    auto target = desc.colorAttachments[0];
    target.pixelFormat = k_target_format;
    target.blendingEnabled = YES;
    target.sourceRGBBlendFactor = MTLBlendFactorSourceAlpha;
    target.destinationRGBBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
    target.sourceAlphaBlendFactor = MTLBlendFactorOne;
    target.destinationAlphaBlendFactor = MTLBlendFactorOneMinusSourceAlpha;

    NSError* error = nil;
    result = [device newRenderPipelineStateWithDescriptor:desc error:&error];
    if (!result) return MetalError("create pipeline", error);
    return k_success;
}

static ErrorCodeOr<MetalDevice*> CreateMetalDevice() {
    ZoneScoped;
    auto* result = new MetalDevice {};
    bool success = false;
    DEFER {
        if (!success) delete result;
    };

    result->device = ChooseMetalDevice();
    if (!result->device) return GraphicsError("Metal isn't supported here");
    result->queue = [result->device newCommandQueue];
    if (!result->queue) return GraphicsError("create command queue");

    id<MTLFunction> vertex = nil;
    id<MTLFunction> image = nil;
    id<MTLFunction> atlas = nil;
    TRY(CreateMetalFunction(result->device, k_vertex_msl, @"VertexMain", vertex));
    TRY(CreateMetalFunction(result->device, k_image_fragment_msl, @"ImageFragmentMain", image));
    TRY(CreateMetalFunction(result->device, k_atlas_fragment_msl, @"AtlasFragmentMain", atlas));
    TRY(CreateMetalPipeline(result->device, vertex, image, result->image_pipeline));
    TRY(CreateMetalPipeline(result->device, vertex, atlas, result->atlas_pipeline));

    auto sampler = [[MTLSamplerDescriptor alloc] init]; // Clamps to the edge by default.
    sampler.minFilter = MTLSamplerMinMagFilterLinear;
    sampler.magFilter = MTLSamplerMinMagFilterLinear;
    result->sampler = [result->device newSamplerStateWithDescriptor:sampler];
    if (!result->sampler) return GraphicsError("create sampler");

    success = true;
    return result;
}

static ErrorCodeOr<MetalDevice*> AcquireMetalDevice() {
    // A lost device stays alive until each of its users has moved on.
    if (!g_metal_device || g_metal_device->lost) g_metal_device = TRY(CreateMetalDevice());
    ++g_metal_device->num_users;
    return g_metal_device;
}

static void ReleaseMetalDevice(MetalDevice* device) {
    ASSERT(device->num_users);
    if (--device->num_users) return;
    if (g_metal_device == device) g_metal_device = nullptr;
    delete device;
}

// Frames
// ============================================================

struct MetalTexture {
    id<MTLTexture> texture;
};

// Written by the window, then owned by its dispatch queue until it's no longer pending.
struct MetalFrame {
    MetalDevice const* device;
    CAMetalLayer* layer; // Null when offscreen, in which case there's a target instead.
    id<MTLTexture> target;
    UiSize window_size;
    id<MTLBuffer> geometry;
    usize indices_offset;
    MallocArrayList<DrawBatch> batches;

    id<MTLCommandBuffer> commands; // Null if there was no drawable.
    Atomic<u32> pending;
};

static void EncodeBatches(MetalFrame const& frame, id<MTLCommandBuffer> commands, id<MTLTexture> target) {
    auto pass = [MTLRenderPassDescriptor renderPassDescriptor];
    pass.colorAttachments[0].texture = target;
    pass.colorAttachments[0].loadAction = MTLLoadActionClear;
    pass.colorAttachments[0].storeAction = MTLStoreActionStore;
    pass.colorAttachments[0].clearColor = MTLClearColorMake((f64)k_window_clear_colour[0],
                                                            (f64)k_window_clear_colour[1],
                                                            (f64)k_window_clear_colour[2],
                                                            (f64)k_window_clear_colour[3]);

    auto encoder = [commands renderCommandEncoderWithDescriptor:pass];
    auto const pixels_to_clip = PixelsToClip(frame.window_size);
    [encoder setViewport: {0, 0, (f64)frame.window_size.width, (f64)frame.window_size.height, 0, 1}];
    [encoder setVertexBytes:&pixels_to_clip length:sizeof(pixels_to_clip) atIndex:0];
    [encoder setVertexBuffer:frame.geometry offset:0 atIndex:k_vertices_buffer_index];
    [encoder setFragmentSamplerState:frame.device->sampler atIndex:0];

    id<MTLRenderPipelineState> bound_pipeline = nil;
    auto bound_texture = (TextureHandle)0;
    for (auto const& batch : frame.batches) {
        auto pipeline = batch.is_image ? frame.device->image_pipeline : frame.device->atlas_pipeline;
        if (pipeline != bound_pipeline) {
            [encoder setRenderPipelineState:pipeline];
            bound_pipeline = pipeline;
        }
        if (batch.texture != bound_texture) {
            [encoder setFragmentTexture:((MetalTexture const*)(uintptr)batch.texture)->texture atIndex:0];
            bound_texture = batch.texture;
        }
        [encoder setScissorRect: {batch.scissor.x, batch.scissor.y, batch.scissor.w, batch.scissor.h}];
        [encoder drawIndexedPrimitives:MTLPrimitiveTypeTriangle
                            indexCount:batch.num_indices
                             indexType:MTLIndexTypeUInt32
                           indexBuffer:frame.geometry
                     indexBufferOffset:frame.indices_offset + (batch.first_index * sizeof(DrawIdx))
                         instanceCount:1
                            baseVertex:batch.first_vertex
                          baseInstance:0];
    }
    [encoder endEncoding];
}

static void DrawAndPresent(void* context) {
    ZoneScoped;
    auto& frame = *(MetalFrame*)context;
    @autoreleasepool {
        auto drawable = [frame.layer nextDrawable];
        // The size is only changed between frames, so this is just a precaution: a scissor that's outside the
        // target is an error.
        if (drawable && drawable.texture.width == frame.window_size.width &&
            drawable.texture.height == frame.window_size.height) {
            frame.commands = [frame.device->queue commandBuffer];
            EncodeBatches(frame, frame.commands, drawable.texture);
            [frame.commands presentDrawable:drawable];
            [frame.commands commit];
        }
    }
    frame.pending.Store(0, StoreMemoryOrder::Release);
    WakeWaitingThreads(frame.pending, NumWaitingThreads::All);
}

// Renderer
// ============================================================

struct MetalRenderer : public NativeRenderer {
    ~MetalRenderer() override { Deinit(); }

    ErrorCodeOr<void> Init(UiSize size, void* native_window, void*) override {
        ZoneScoped;
        Trace(ModuleName::Gui);
        ASSERT(!device);
        ASSERT(size.width && size.height);
        @autoreleasepool {
            if (native_window) {
                ASSERT([NSThread isMainThread]);
                auto view = (__bridge NSView*)native_window;
                layer = [CAMetalLayer layer];
                layer.pixelFormat = k_target_format;
                layer.maximumDrawableCount = 2; // The least that it allows, for the lowest latency.
                layer.opaque = YES;
                [view setWantsLayer:YES];
                [view setLayer:layer];

                queue =
                    dispatch_queue_create("floe-gui",
                                          dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL,
                                                                                  QOS_CLASS_USER_INTERACTIVE,
                                                                                  0));
            }
            window_size = size;
            TRY(RecoverDevice());

            graphics_device_info.size = 0;
            FormatAdvance(graphics_device_info,
                          "Renderer: Metal\nDevice: {}\nMax Texture Size: {}\n",
                          device->device.name.UTF8String,
                          MaxTextureSize());
        }
        return k_success;
    }

    void Deinit() override {
        ZoneScoped;
        Trace(ModuleName::Gui);
        if (!device) return;
        @autoreleasepool {
            DestroyAllTextures();
            DestroyFontTexture();
            WaitForPreviousFrame();
            DeleteUnusedTextures();
            frame.layer = nil;
            frame.target = nil;
            frame.geometry = nil;
            offscreen_target = nil;
            ReleaseMetalDevice(device);
            device = nullptr;
        }
    }

    ErrorCodeOr<void> RecoverDevice() override {
        @autoreleasepool {
            Deinit();
            device = TRY(AcquireMetalDevice());
            layer.device = device->device;
            return k_success;
        }
    }

    bool DeviceIsLost() const override { return !device || device->lost; }
    void MarkDeviceLost() override {
        if (device) device->lost = true;
    }

    // Every GPU that macOS 11 supports has at least this.
    u32 MaxTextureSize() const override { return 16384; }

    bool CollectPreviousFrame() override {
        if (!frame_in_progress) return true;
        if (frame.pending.Load(LoadMemoryOrder::Acquire)) return false;
        if (frame.commands && frame.commands.status < MTLCommandBufferStatusCompleted) return false;
        FinishCollectingFrame();
        return true;
    }

    bool CanStartFrame() override { return true; }

    ErrorCodeOr<void> RenderFrame(Span<DrawList*> draw_lists, UiSize new_window_size, bool) override {
        @autoreleasepool {
            WaitForPreviousFrame(); // Normally ReadyForFrame() has already made sure that it's finished.
            DeleteUnusedTextures();
            if (DeviceIsLost()) return GraphicsError("the graphics device was lost");

            if (window_size != new_window_size) {
                window_size = new_window_size;
                offscreen_target = nil;
            }
            TRY(PrepareFrame(draw_lists));

            if (!layer) {
                if (!offscreen_target) TRY(CreateOffscreenTarget(offscreen_target));
                frame.commands = [device->queue commandBuffer];
                EncodeBatches(frame, frame.commands, offscreen_target);
                [frame.commands commit];
                frame_in_progress = true;
                return k_success;
            }

            CGSize const drawable_size {(f64)window_size.width, (f64)window_size.height};
            if (!CGSizeEqualToSize(layer.drawableSize, drawable_size)) layer.drawableSize = drawable_size;
            frame.layer = layer;
            frame.commands = nil;
            frame.pending.Store(1, StoreMemoryOrder::Relaxed);
            frame_in_progress = true;
            // Not a block because dispatch could still be disposing of it after we've finished waiting.
            dispatch_async_f(queue, &frame, DrawAndPresent);
        }
        return k_success;
    }

    ErrorCodeOr<Span<u8 const>>
    ReadBack(Span<DrawList*> draw_lists, PixelRegion region, Allocator& arena) override {
        @autoreleasepool {
            WaitForPreviousFrame();
            if (DeviceIsLost()) return GraphicsError("the graphics device was lost");

            auto const row_size = (usize)region.w * 4;
            auto buffer = [device->device newBufferWithLength:row_size * region.h
                                                      options:MTLResourceStorageModeShared];
            if (!buffer) return GraphicsError("create read-back buffer");

            auto commands = [device->queue commandBuffer];
            auto source = offscreen_target;
            if (layer) {
                // A window's contents can't be read, so we draw them again.
                TRY(CreateOffscreenTarget(source));
                TRY(PrepareFrame(draw_lists));
                EncodeBatches(frame, commands, source);
            }
            if (!source) return GraphicsError("nothing has been drawn");
            auto blit = [commands blitCommandEncoder];
            [blit copyFromTexture:source
                             sourceSlice:0
                             sourceLevel:0
                            sourceOrigin: {region.x, region.y, 0}
                              sourceSize: {region.w, region.h, 1}
                                toBuffer:buffer
                       destinationOffset:0
                  destinationBytesPerRow:row_size
                destinationBytesPerImage:row_size * region.h];
            [blit endEncoding];
            [commands commit];
            [commands waitUntilCompleted];
            if (commands.status != MTLCommandBufferStatusCompleted)
                return MetalError("read back", commands.error);

            auto const rgba = arena.Clone(Span<u8 const> {(u8 const*)buffer.contents, row_size * region.h});
            SwapRedAndBlue(rgba);
            return Span<u8 const> {rgba};
        }
    }

    ErrorCodeOr<TextureHandle> CreateGpuTexture(u8 const* pixels, UiSize size, PixelFormat format) override {
        if (!device) return GraphicsError("no graphics device");
        @autoreleasepool {
            auto const metal_format = ({
                MTLPixelFormat f {};
                switch (format) {
                    case PixelFormat::R8: f = MTLPixelFormatR8Unorm; break;
                    case PixelFormat::Rgba8: f = MTLPixelFormatRGBA8Unorm; break;
                }
                f;
            });
            auto desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:metal_format
                                                                           width:size.width
                                                                          height:size.height
                                                                       mipmapped:NO];
            desc.usage = MTLTextureUsageShaderRead;
            // Only GPUs that share the CPU's memory can use shared textures.
            desc.storageMode = device->device.hasUnifiedMemory ? MTLStorageModeShared : MTLStorageModeManaged;
            auto texture = [device->device newTextureWithDescriptor:desc];
            if (!texture) return GraphicsError("create texture");
            [texture replaceRegion:MTLRegionMake2D(0, 0, size.width, size.height)
                       mipmapLevel:0
                         withBytes:pixels
                       bytesPerRow:(NSUInteger)size.width * (format == PixelFormat::R8 ? 1 : 4)];
            return (TextureHandle)(uintptr) new MetalTexture {texture};
        }
    }

    void DestroyTexture(TextureHandle& handle) override {
        if (handle == invalid_texture) return;
        // The dispatch queue might not have got to it yet.
        Append(unused_textures, (MetalTexture*)(uintptr)handle);
        handle = invalid_texture;
    }

    void FinishCollectingFrame() {
        ASSERT(frame_in_progress);
        frame_in_progress = false;
        if (!frame.commands) {
            // There was no drawable, which is normal if the window can't be seen.
            frame_lost = true;
            retry_time = TimePoint::Now() + k_retry_delay_seconds;
        } else if (frame.commands.status == MTLCommandBufferStatusError) {
            frame_lost = true;
            retry_time = TimePoint::Now() + k_retry_delay_seconds;
            auto error = frame.commands.error;
            LogError(ModuleName::Gui, "Failed to draw a frame: {}", MetalError("draw", error));
            if (error.code == MTLCommandBufferErrorDeviceRemoved) device->lost = true;
        }
        frame.commands = nil;
    }

    void WaitForPreviousFrame() {
        if (!frame_in_progress) return;
        ZoneScoped;
        // Once this returns, the queue has no more of our code to run.
        if (queue) dispatch_sync_f(queue, nullptr, [](void*) {});
        [frame.commands waitUntilCompleted];
        FinishCollectingFrame();
    }

    void DeleteUnusedTextures() {
        ASSERT(!frame_in_progress);
        for (auto* texture : unused_textures)
            delete texture;
        Clear(unused_textures);
    }

    ErrorCodeOr<void> PrepareFrame(Span<DrawList*> draw_lists) {
        ZoneScoped;
        ASSERT(!frame_in_progress);
        auto const sizes = GeometrySizeInBytes(draw_lists);
        auto const total_size = Max(sizes.vertices + sizes.indices, 1uz);
        if (frame.geometry.length < total_size) {
            frame.geometry = [device->device
                newBufferWithLength:total_size + (total_size / 2)
                            options:MTLResourceStorageModeShared | MTLResourceCPUCacheModeWriteCombined];
            if (!frame.geometry) return GraphicsError("create geometry buffer");
        }
        auto* contents = (u8*)frame.geometry.contents;
        WriteGeometry(draw_lists, contents, contents + sizes.vertices);

        frame.device = device;
        frame.window_size = window_size;
        frame.indices_offset = sizes.vertices;
        Clear(frame.batches);
        ForEachDrawBatch({.draw_lists = draw_lists, .framebuffer_size = window_size, .renderer = *this},
                         [&](DrawBatch const& batch) { Append(frame.batches, batch); });
        return k_success;
    }

    ErrorCodeOr<void> CreateOffscreenTarget(__strong id<MTLTexture>& result) {
        auto desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:k_target_format
                                                                       width:window_size.width
                                                                      height:window_size.height
                                                                   mipmapped:NO];
        desc.usage = MTLTextureUsageRenderTarget;
        desc.storageMode = MTLStorageModePrivate;
        result = [device->device newTextureWithDescriptor:desc];
        if (!result) return GraphicsError("create offscreen texture");
        return k_success;
    }

    MetalDevice* device {};
    CAMetalLayer* layer {}; // Null when offscreen.
    dispatch_queue_t queue {};
    UiSize window_size {};
    MetalFrame frame {};
    bool frame_in_progress {}; // The queue or the GPU might still be using the frame and its textures.
    MallocArrayList<MetalTexture*> unused_textures {}; // Deleted once the frame is finished.
    id<MTLTexture> offscreen_target {};
};

bool NativeRendererSupported(bool) {
    @autoreleasepool {
        // Every Mac has it, but not every virtual machine.
        return ChooseMetalDevice() != nil;
    }
}

NativeRenderer* CreateNativeRenderer() { return new MetalRenderer(); }
