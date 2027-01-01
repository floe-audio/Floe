// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

// The Linux part of our own GPU renderer, see renderer_native.hpp.
//
// Submitting, presenting and getting the next swapchain image can block inside the driver, so each window has
// a thread for them. Render() only records commands. Once the thread has an image for the next frame, it asks
// the window to draw again.
//
// We talk to the X server with xcb rather than Xlib, since an Xlib connection isn't safe to use from more
// than one thread unless the process called XInitThreads first, which a plugin can't ensure.

#include "base/diagnostics/logger.hpp"
#include "base/diagnostics/tracy_wrapped.hpp"
#include "base/foundation/foundation.hpp"
#include "base/os/threading.hpp"

#include "renderer_native.hpp"

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>
#include <xcb/xcb.h>
//
#include <vulkan/vulkan_xcb.h>

// The windowing layer's connection, which created the window. X11's headers define lots of common names.
using Display = struct _XDisplay; // NOLINT(bugprone-reserved-identifier)
extern "C" int XSync(Display*, int discard);

alignas(u32) static constexpr u8 k_vertex_spirv[] = {
#embed "../shaders/generated/VertexMain.spv"
};
alignas(u32) static constexpr u8 k_image_fragment_spirv[] = {
#embed "../shaders/generated/ImageFragmentMain.spv"
};
alignas(u32) static constexpr u8 k_atlas_fragment_spirv[] = {
#embed "../shaders/generated/AtlasFragmentMain.spv"
};
#pragma clang diagnostic pop

constexpr u64 k_max_wait_ns = (u64)k_max_renderer_wait_ms * 1'000'000;

#define VULKAN_INSTANCE_FUNCTIONS(X)                                                                         \
    X(DestroyInstance)                                                                                       \
    X(EnumeratePhysicalDevices)                                                                              \
    X(EnumerateDeviceExtensionProperties)                                                                    \
    X(GetPhysicalDeviceProperties)                                                                           \
    X(GetPhysicalDeviceQueueFamilyProperties)                                                                \
    X(GetPhysicalDeviceMemoryProperties)                                                                     \
    X(CreateDevice)                                                                                          \
    X(DestroyDevice)                                                                                         \
    X(GetDeviceQueue)                                                                                        \
    X(QueueWaitIdle)                                                                                         \
    X(QueueSubmit)                                                                                           \
    X(CreateSampler)                                                                                         \
    X(DestroySampler)                                                                                        \
    X(CreateDescriptorSetLayout)                                                                             \
    X(DestroyDescriptorSetLayout)                                                                            \
    X(CreateDescriptorPool)                                                                                  \
    X(DestroyDescriptorPool)                                                                                 \
    X(AllocateDescriptorSets)                                                                                \
    X(UpdateDescriptorSets)                                                                                  \
    X(CreatePipelineLayout)                                                                                  \
    X(DestroyPipelineLayout)                                                                                 \
    X(CreateShaderModule)                                                                                    \
    X(DestroyShaderModule)                                                                                   \
    X(CreateGraphicsPipelines)                                                                               \
    X(DestroyPipeline)                                                                                       \
    X(CreateRenderPass)                                                                                      \
    X(DestroyRenderPass)                                                                                     \
    X(CreateFramebuffer)                                                                                     \
    X(DestroyFramebuffer)                                                                                    \
    X(CreateImage)                                                                                           \
    X(DestroyImage)                                                                                          \
    X(CreateImageView)                                                                                       \
    X(DestroyImageView)                                                                                      \
    X(GetImageMemoryRequirements)                                                                            \
    X(BindImageMemory)                                                                                       \
    X(CreateBuffer)                                                                                          \
    X(DestroyBuffer)                                                                                         \
    X(GetBufferMemoryRequirements)                                                                           \
    X(BindBufferMemory)                                                                                      \
    X(AllocateMemory)                                                                                        \
    X(FreeMemory)                                                                                            \
    X(MapMemory)                                                                                             \
    X(CreateCommandPool)                                                                                     \
    X(DestroyCommandPool)                                                                                    \
    X(ResetCommandPool)                                                                                      \
    X(AllocateCommandBuffers)                                                                                \
    X(BeginCommandBuffer)                                                                                    \
    X(EndCommandBuffer)                                                                                      \
    X(CreateFence)                                                                                           \
    X(DestroyFence)                                                                                          \
    X(ResetFences)                                                                                           \
    X(GetFenceStatus)                                                                                        \
    X(WaitForFences)                                                                                         \
    X(CreateSemaphore)                                                                                       \
    X(DestroySemaphore)                                                                                      \
    X(CmdPipelineBarrier)                                                                                    \
    X(CmdCopyBufferToImage)                                                                                  \
    X(CmdCopyImageToBuffer)                                                                                  \
    X(CmdBeginRenderPass)                                                                                    \
    X(CmdEndRenderPass)                                                                                      \
    X(CmdBindPipeline)                                                                                       \
    X(CmdBindDescriptorSets)                                                                                 \
    X(CmdBindVertexBuffers)                                                                                  \
    X(CmdBindIndexBuffer)                                                                                    \
    X(CmdPushConstants)                                                                                      \
    X(CmdSetViewport)                                                                                        \
    X(CmdSetScissor)                                                                                         \
    X(CmdDrawIndexed)

// Missing when there's no display support, in which case we can only render offscreen.
#define VULKAN_WINDOW_FUNCTIONS(X)                                                                           \
    X(CreateXcbSurfaceKHR)                                                                                   \
    X(GetPhysicalDeviceXcbPresentationSupportKHR)                                                            \
    X(DestroySurfaceKHR)                                                                                     \
    X(GetPhysicalDeviceSurfaceSupportKHR)                                                                    \
    X(GetPhysicalDeviceSurfaceCapabilitiesKHR)                                                               \
    X(GetPhysicalDeviceSurfaceFormatsKHR)                                                                    \
    X(GetPhysicalDeviceSurfacePresentModesKHR)                                                               \
    X(CreateSwapchainKHR)                                                                                    \
    X(DestroySwapchainKHR)                                                                                   \
    X(GetSwapchainImagesKHR)                                                                                 \
    X(AcquireNextImageKHR)                                                                                   \
    X(QueuePresentKHR)

// Optional. Without them we can't tell when a frame reaches the screen, so the window's timer paces frames.
#define VULKAN_PRESENT_WAIT_FUNCTIONS(X) X(WaitForPresentKHR)

// NOLINTBEGIN(readability-identifier-naming): members have the names that Vulkan gives them.
struct VulkanFunctions {
#define X(name) PFN_vk##name name;
    VULKAN_INSTANCE_FUNCTIONS(X)
    VULKAN_WINDOW_FUNCTIONS(X)
    VULKAN_PRESENT_WAIT_FUNCTIONS(X)
#undef X
};
// NOLINTEND(readability-identifier-naming)

#define XCB_FUNCTIONS(X)                                                                                     \
    X(connect)                                                                                               \
    X(disconnect)                                                                                            \
    X(connection_has_error)                                                                                  \
    X(get_setup)                                                                                             \
    X(setup_roots_iterator)                                                                                  \
    X(screen_next)                                                                                           \
    X(send_event_checked)                                                                                    \
    X(discard_reply)                                                                                         \
    X(flush)

// Loaded at runtime rather than linked, like libvulkan. Every system with libX11 has it.
struct XcbFunctions {
#define X(name) decltype(&xcb_##name) name;
    XCB_FUNCTIONS(X)
#undef X
};

// Shared device
// ============================================================

struct TargetFormat {
    VkFormat format;
    VkRenderPass window_pass;
    VkRenderPass offscreen_pass; // Compatible with window_pass: only the final layout differs.
    VkPipeline image_pipeline;
    VkPipeline atlas_pipeline;
};

struct VulkanDevice {
    u32 num_users;
    bool lost; // Users should release this and acquire a new device.
    bool can_present;
    bool can_wait_for_present;
    LibraryHandle library;
    VulkanFunctions vk;
    Optional<LibraryHandle> xcb_library;
    XcbFunctions xcb;
    // Our own, since windows can close first and the window threads use it too. Null if there's no display.
    xcb_connection_t* connection;
    xcb_visualid_t visual;
    VkInstance instance;
    VkPhysicalDevice physical_device;
    VkPhysicalDeviceProperties properties;
    VkPhysicalDeviceMemoryProperties memory_properties;
    u32 queue_family;
    VkDevice device;
    VkQueue queue;
    VkSampler sampler;
    VkDescriptorSetLayout descriptor_set_layout;
    VkPipelineLayout pipeline_layout;
    Array<TargetFormat, 2> target_formats;

    Mutex queue_mutex; // For 'queue'. Held for as long as the driver blocks in submitting or presenting.
};

// Only touched by the main thread, as are all GUIs.
static VulkanDevice* g_vulkan_device {};

static ErrorCodeOr<void> Check(VulkanDevice& device, VkResult result, char const* debug_msg) {
    if (result == VK_ERROR_DEVICE_LOST) device.lost = true;
    if (result < 0) return GraphicsError(debug_msg, result);
    return k_success;
}

// Can be called from any thread.
static void RequestWindowRedraw(VulkanDevice& device, xcb_window_t window) {
    // The windowing layer draws when it gets an Expose event. Events are always sent as 32 bytes.
    alignas(xcb_expose_event_t) Array<u8, 32> event {};
    static_assert(sizeof(xcb_expose_event_t) <= sizeof(event));
    *(xcb_expose_event_t*)(void*)event.data = {
        .response_type = XCB_EXPOSE,
        .window = window,
        .width = 1,
        .height = 1,
    };
    auto const cookie = device.xcb.send_event_checked(device.connection,
                                                      0,
                                                      window,
                                                      XCB_EVENT_MASK_NO_EVENT,
                                                      (char const*)event.data);
    // The window might have closed, which isn't a problem.
    device.xcb.discard_reply(device.connection, cookie.sequence);
    device.xcb.flush(device.connection);
}

// A frame for a window's thread to submit. Written by the window, then owned by the thread until it's no
// longer pending.
struct FrameJob {
    VkCommandBuffer commands;
    VkFence done;
    VkSwapchainKHR swapchain; // Null if there's nothing to present.
    u32 image_index;
    VkSemaphore image_acquired;
    VkSemaphore rendered;
    VkSemaphore next_image_acquired; // For getting the next frame's image.
    u64 present_id; // 0 if we can't wait for it to be shown.
    bool wants_next_frame; // Ask the window to draw again once this frame is shown.

    VkResult submit_result;
    VkResult present_result;
    VkResult next_image_result;
    u32 next_image_index;
};

struct WindowThread {
    VulkanDevice* device;
    xcb_window_t window; // 0 if offscreen.
    Thread thread;
    Semaphore has_job;
    FrameJob job;
    Atomic<u32> job_pending;
    Atomic<u32> redraw_wanted; // The window skipped a frame because the job was pending.
    Atomic<u32> hurry; // The window is closing.
    Atomic<u32> quit;
};

static void RunWindowThread(WindowThread& thread) {
    auto& device = *thread.device;
    auto const& vk = device.vk;
    // A window that can't be seen might not get an image for a long time. The window tries again itself.
    constexpr u64 k_max_image_wait_ns = 10'000'000;
    constexpr u32 k_max_image_waits = 10;

    while (true) {
        thread.has_job.Wait();
        if (thread.quit.Load(LoadMemoryOrder::Acquire)) return;
        auto& job = thread.job;

        {
            ZoneScopedN("Submit and present");
            ScopedMutexLock const lock {device.queue_mutex};
            constexpr VkPipelineStageFlags k_wait_stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
            auto const num_semaphores = job.swapchain ? 1u : 0u;
            VkSubmitInfo const submit_info {
                .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                .waitSemaphoreCount = num_semaphores,
                .pWaitSemaphores = &job.image_acquired,
                .pWaitDstStageMask = &k_wait_stage,
                .commandBufferCount = 1,
                .pCommandBuffers = &job.commands,
                .signalSemaphoreCount = num_semaphores,
                .pSignalSemaphores = &job.rendered,
            };
            job.submit_result = vk.QueueSubmit(device.queue, 1, &submit_info, job.done);
            job.present_result = VK_SUCCESS;
            if (job.swapchain && job.submit_result == VK_SUCCESS) {
                VkPresentIdKHR const present_id {
                    .sType = VK_STRUCTURE_TYPE_PRESENT_ID_KHR,
                    .swapchainCount = 1,
                    .pPresentIds = &job.present_id,
                };
                VkPresentInfoKHR const present_info {
                    .sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
                    .pNext = job.present_id ? &present_id : nullptr,
                    .waitSemaphoreCount = 1,
                    .pWaitSemaphores = &job.rendered,
                    .swapchainCount = 1,
                    .pSwapchains = &job.swapchain,
                    .pImageIndices = &job.image_index,
                };
                job.present_result = vk.QueuePresentKHR(device.queue, &present_info);
            }
        }

        // The window checks the fence itself, so the result doesn't matter.
        if (job.submit_result == VK_SUCCESS) {
            ZoneScopedN("Wait for GPU");
            vk.WaitForFences(device.device, 1, &job.done, VK_TRUE, k_max_image_wait_ns * k_max_image_waits);
        }

        auto const presented =
            job.swapchain && (job.present_result == VK_SUCCESS || job.present_result == VK_SUBOPTIMAL_KHR);

        // The window's next frame starts once this one is on the screen, so it's based on the latest input
        // and frames are shown at the display's rate.
        if (presented && job.present_id) {
            ZoneScopedN("Wait for present");
            for (auto const _ : Range(k_max_image_waits)) {
                if (thread.hurry.Load(LoadMemoryOrder::Relaxed)) break;
                auto const result =
                    vk.WaitForPresentKHR(device.device, job.swapchain, job.present_id, k_max_image_wait_ns);
                if (result != VK_TIMEOUT) break;
            }
        }

        job.next_image_result = VK_NOT_READY;
        if (presented) {
            ZoneScopedN("Wait for next image");
            for (auto const _ : Range(k_max_image_waits)) {
                if (thread.hurry.Load(LoadMemoryOrder::Relaxed)) break;
                job.next_image_result = vk.AcquireNextImageKHR(device.device,
                                                               job.swapchain,
                                                               k_max_image_wait_ns,
                                                               job.next_image_acquired,
                                                               nullptr,
                                                               &job.next_image_index);
                if (job.next_image_result != VK_TIMEOUT && job.next_image_result != VK_NOT_READY) break;
            }
        }

        // Sequentially consistent, paired with the window's check: either it sees that the job is finished,
        // or we see that it wants a redraw.
        auto const next_frame_wanted = presented && job.present_id && job.wants_next_frame;
        thread.job_pending.Store(0, StoreMemoryOrder::SequentiallyConsistent);
        WakeWaitingThreads(thread.job_pending, NumWaitingThreads::All);
        auto const redraw_wanted = thread.redraw_wanted.Exchange(0, RmwMemoryOrder::SequentiallyConsistent);
        if ((redraw_wanted || next_frame_wanted) && thread.window) RequestWindowRedraw(device, thread.window);
    }
}

static void DestroyVulkanDevice(VulkanDevice* device) {
    auto const& vk = device->vk;
    if (device->device) {
        for (auto const& target : device->target_formats) {
            vk.DestroyPipeline(device->device, target.image_pipeline, nullptr);
            vk.DestroyPipeline(device->device, target.atlas_pipeline, nullptr);
            vk.DestroyRenderPass(device->device, target.window_pass, nullptr);
            vk.DestroyRenderPass(device->device, target.offscreen_pass, nullptr);
        }
        vk.DestroyPipelineLayout(device->device, device->pipeline_layout, nullptr);
        vk.DestroyDescriptorSetLayout(device->device, device->descriptor_set_layout, nullptr);
        vk.DestroySampler(device->device, device->sampler, nullptr);
        vk.DestroyDevice(device->device, nullptr);
    }
    if (device->instance) vk.DestroyInstance(device->instance, nullptr);
    if (device->connection) device->xcb.disconnect(device->connection);
    if (device->xcb_library) UnloadLibrary(*device->xcb_library);
    UnloadLibrary(device->library);
    delete device;
}

// False if there's no X server, or no libxcb.
static bool ConnectToDisplay(VulkanDevice& device) {
    auto const library = LoadLibrary("libxcb.so.1");
    if (library.HasError()) return false;
    device.xcb_library = library.Value();
#define X(name)                                                                                              \
    {                                                                                                        \
        auto const symbol = SymbolFromLibrary(library.Value(), "xcb_" #name);                                \
        if (symbol.HasError()) return false;                                                                 \
        device.xcb.name = (decltype(&xcb_##name))symbol.Value();                                             \
    }
    XCB_FUNCTIONS(X)
#undef X

    auto const& xcb = device.xcb;
    int screen_index = 0;
    auto* connection = xcb.connect(nullptr, &screen_index);
    // It always returns a connection, which has to be disconnected even if it failed.
    if (xcb.connection_has_error(connection)) {
        xcb.disconnect(connection);
        return false;
    }
    device.connection = connection;

    auto screens = xcb.setup_roots_iterator(xcb.get_setup(connection));
    for (auto const _ : Range(screen_index))
        xcb.screen_next(&screens);
    if (screens.rem <= 0) return false;
    device.visual = screens.data->root_visual;
    return true;
}

static bool HasExtension(Span<VkExtensionProperties const> extensions, String name) {
    return FindIf(extensions,
                  [name](VkExtensionProperties const& extension) {
                      return FromNullTerminated(extension.extensionName) == name;
                  })
        .HasValue();
}

static bool CanPresentToDisplay(VulkanDevice const& device, VkPhysicalDevice candidate, u32 queue_family) {
    if (!device.can_present) return false;
    return device.vk.GetPhysicalDeviceXcbPresentationSupportKHR(candidate,
                                                                queue_family,
                                                                device.connection,
                                                                device.visual);
}

static ErrorCodeOr<void> PickPhysicalDevice(VulkanDevice& device) {
    auto const& vk = device.vk;
    Array<VkPhysicalDevice, 16> candidates;
    auto num_candidates = (u32)candidates.size;
    TRY(Check(device,
              vk.EnumeratePhysicalDevices(device.instance, &num_candidates, candidates.data),
              "enumerate devices"));

    // The driver's order puts the preferred GPU first. Software renderers are a last resort. With more than
    // one GPU, only some might be able to draw to the display's windows.
    for (auto const allow_software : Array {false, true}) {
        for (auto const needs_presentation : Array {true, false}) {
            if (needs_presentation && !device.can_present) continue;
            for (auto const candidate : candidates.Items().SubSpan(0, num_candidates)) {
                VkPhysicalDeviceProperties properties;
                vk.GetPhysicalDeviceProperties(candidate, &properties);
                if ((properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU) != allow_software) continue;

                Array<VkQueueFamilyProperties, 16> families;
                auto num_families = (u32)families.size;
                vk.GetPhysicalDeviceQueueFamilyProperties(candidate, &num_families, families.data);
                for (auto const family_index : Range(num_families)) {
                    if (!(families[family_index].queueFlags & VK_QUEUE_GRAPHICS_BIT)) continue;
                    if (needs_presentation && !CanPresentToDisplay(device, candidate, family_index)) continue;
                    device.physical_device = candidate;
                    device.properties = properties;
                    device.queue_family = family_index;
                    if (!needs_presentation) device.can_present = false;
                    vk.GetPhysicalDeviceMemoryProperties(candidate, &device.memory_properties);
                    return k_success;
                }
            }
        }
    }
    return GraphicsError("no usable Vulkan driver was found (with no GPU, Mesa's lavapipe is one)");
}

static bool
SupportsPresentWait(VulkanDevice const& device, u32 instance_version, PFN_vkGetInstanceProcAddr get_proc) {
    if (instance_version < VK_API_VERSION_1_1 || device.properties.apiVersion < VK_API_VERSION_1_1)
        return false;
    auto const get_features =
        (PFN_vkGetPhysicalDeviceFeatures2)get_proc(device.instance, "vkGetPhysicalDeviceFeatures2");
    if (!get_features) return false;
    VkPhysicalDevicePresentWaitFeaturesKHR present_wait {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_FEATURES_KHR,
    };
    VkPhysicalDevicePresentIdFeaturesKHR present_id {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_FEATURES_KHR,
        .pNext = &present_wait,
    };
    VkPhysicalDeviceFeatures2 features {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
        .pNext = &present_id,
    };
    get_features(device.physical_device, &features);
    return present_id.presentId && present_wait.presentWait;
}

static ErrorCodeOr<VulkanDevice*> CreateVulkanDevice() {
    ZoneScoped;
    // Loaded at runtime so that Floe still opens on systems without Vulkan.
    auto const library = TRY(LoadLibrary("libvulkan.so.1"));

    auto* device_ptr = new VulkanDevice {};
    auto& device = *device_ptr;
    device.library = library;
    bool success = false;
    DEFER {
        if (!success) DestroyVulkanDevice(device_ptr);
    };
    auto& vk = device.vk;

    auto const get_proc = (PFN_vkGetInstanceProcAddr)TRY(SymbolFromLibrary(library, "vkGetInstanceProcAddr"));
    auto const create_instance = (PFN_vkCreateInstance)get_proc(nullptr, "vkCreateInstance");
    auto const enumerate_instance_extensions =
        (PFN_vkEnumerateInstanceExtensionProperties)get_proc(nullptr,
                                                             "vkEnumerateInstanceExtensionProperties");

    ArenaStartingFixed<4096> scratch {PageAllocator::Instance()};

    {
        u32 num_extensions = 0;
        enumerate_instance_extensions(nullptr, &num_extensions, nullptr);
        auto const extensions = scratch.Alloc<VkExtensionProperties>(num_extensions);
        enumerate_instance_extensions(nullptr, &num_extensions, extensions.data);
        device.can_present = HasExtension(extensions, VK_KHR_SURFACE_EXTENSION_NAME) &&
                             HasExtension(extensions, VK_KHR_XCB_SURFACE_EXTENSION_NAME) &&
                             ConnectToDisplay(device);
    }

    // 1.1 for querying optional device features. A 1.0 loader doesn't have this function.
    auto const instance_version = ({
        u32 version = VK_API_VERSION_1_0;
        if (auto const enumerate_instance_version =
                (PFN_vkEnumerateInstanceVersion)get_proc(nullptr, "vkEnumerateInstanceVersion"))
            enumerate_instance_version(&version);
        Min(version, (u32)VK_API_VERSION_1_1);
    });
    VkApplicationInfo const app_info {
        .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = "Floe",
        .apiVersion = instance_version,
    };
    constexpr char const* k_surface_extensions[] = {
        VK_KHR_SURFACE_EXTENSION_NAME,
        VK_KHR_XCB_SURFACE_EXTENSION_NAME,
    };
    VkInstanceCreateInfo const instance_info {
        .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        .pApplicationInfo = &app_info,
        .enabledExtensionCount = device.can_present ? (u32)ArraySize(k_surface_extensions) : 0,
        .ppEnabledExtensionNames = k_surface_extensions,
    };
    TRY(Check(device, create_instance(&instance_info, nullptr, &device.instance), "create instance"));

#define X(name)                                                                                              \
    vk.name = (PFN_vk##name)get_proc(device.instance, "vk" #name);                                           \
    if (!vk.name) return GraphicsError("missing vk" #name);
    VULKAN_INSTANCE_FUNCTIONS(X)
#undef X

    if (device.can_present) {
#define X(name)                                                                                              \
    vk.name = (PFN_vk##name)get_proc(device.instance, "vk" #name);                                           \
    if (!vk.name) return GraphicsError("missing vk" #name);
        VULKAN_WINDOW_FUNCTIONS(X)
#undef X
    }

    TRY(PickPhysicalDevice(device));

    {
        u32 num_extensions = 0;
        vk.EnumerateDeviceExtensionProperties(device.physical_device, nullptr, &num_extensions, nullptr);
        auto const extensions = scratch.Alloc<VkExtensionProperties>(num_extensions);
        vk.EnumerateDeviceExtensionProperties(device.physical_device,
                                              nullptr,
                                              &num_extensions,
                                              extensions.data);
        if (!HasExtension(extensions, VK_KHR_SWAPCHAIN_EXTENSION_NAME)) device.can_present = false;
        device.can_wait_for_present = device.can_present &&
                                      HasExtension(extensions, VK_KHR_PRESENT_ID_EXTENSION_NAME) &&
                                      HasExtension(extensions, VK_KHR_PRESENT_WAIT_EXTENSION_NAME) &&
                                      SupportsPresentWait(device, instance_version, get_proc);
    }

    constexpr f32 k_queue_priority = 1;
    VkDeviceQueueCreateInfo const queue_info {
        .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex = device.queue_family,
        .queueCount = 1,
        .pQueuePriorities = &k_queue_priority,
    };
    constexpr char const* k_device_extensions[] = {
        VK_KHR_SWAPCHAIN_EXTENSION_NAME,
        VK_KHR_PRESENT_ID_EXTENSION_NAME,
        VK_KHR_PRESENT_WAIT_EXTENSION_NAME,
    };
    VkPhysicalDevicePresentWaitFeaturesKHR present_wait_features {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_FEATURES_KHR,
        .presentWait = VK_TRUE,
    };
    VkPhysicalDevicePresentIdFeaturesKHR present_id_features {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_FEATURES_KHR,
        .pNext = &present_wait_features,
        .presentId = VK_TRUE,
    };
    VkDeviceCreateInfo const device_info {
        .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .pNext = device.can_wait_for_present ? &present_id_features : nullptr,
        .queueCreateInfoCount = 1,
        .pQueueCreateInfos = &queue_info,
        .enabledExtensionCount = device.can_wait_for_present ? (u32)ArraySize(k_device_extensions)
                                 : device.can_present        ? 1u
                                                             : 0u,
        .ppEnabledExtensionNames = k_device_extensions,
    };
    TRY(Check(device,
              vk.CreateDevice(device.physical_device, &device_info, nullptr, &device.device),
              "create device"));

    if (device.can_wait_for_present) {
#define X(name)                                                                                              \
    vk.name = (PFN_vk##name)get_proc(device.instance, "vk" #name);                                           \
    if (!vk.name) device.can_wait_for_present = false;
        VULKAN_PRESENT_WAIT_FUNCTIONS(X)
#undef X
    }
    vk.GetDeviceQueue(device.device, device.queue_family, 0, &device.queue);

    VkSamplerCreateInfo const sampler_info {
        .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .magFilter = VK_FILTER_LINEAR,
        .minFilter = VK_FILTER_LINEAR,
        .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
    };
    TRY(Check(device,
              vk.CreateSampler(device.device, &sampler_info, nullptr, &device.sampler),
              "create sampler"));

    // These match draw_list.slang.
    VkDescriptorSetLayoutBinding const bindings[] = {
        {
            .binding = 0,
            .descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
            .descriptorCount = 1,
            .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT,
        },
        {
            .binding = 1,
            .descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER,
            .descriptorCount = 1,
            .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT,
            .pImmutableSamplers = &device.sampler,
        },
    };
    VkDescriptorSetLayoutCreateInfo const set_layout_info {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = (u32)ArraySize(bindings),
        .pBindings = bindings,
    };
    TRY(Check(
        device,
        vk.CreateDescriptorSetLayout(device.device, &set_layout_info, nullptr, &device.descriptor_set_layout),
        "create descriptor set layout"));

    VkPushConstantRange const push_constants {
        .stageFlags = VK_SHADER_STAGE_VERTEX_BIT,
        .size = sizeof(f32x2),
    };
    VkPipelineLayoutCreateInfo const pipeline_layout_info {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1,
        .pSetLayouts = &device.descriptor_set_layout,
        .pushConstantRangeCount = 1,
        .pPushConstantRanges = &push_constants,
    };
    TRY(Check(device,
              vk.CreatePipelineLayout(device.device, &pipeline_layout_info, nullptr, &device.pipeline_layout),
              "create pipeline layout"));

    success = true;
    return device_ptr;
}

static ErrorCodeOr<VulkanDevice*> AcquireVulkanDevice() {
    // A lost device stays alive until each of its users has moved on.
    if (!g_vulkan_device || g_vulkan_device->lost) g_vulkan_device = TRY(CreateVulkanDevice());
    ++g_vulkan_device->num_users;
    return g_vulkan_device;
}

static void ReleaseVulkanDevice(VulkanDevice* device) {
    ASSERT(device->num_users);
    if (--device->num_users) return;
    if (g_vulkan_device == device) g_vulkan_device = nullptr;
    DestroyVulkanDevice(device);
}

static ErrorCodeOr<VkRenderPass>
CreateRenderPass(VulkanDevice& device, VkFormat format, VkImageLayout final_layout) {
    VkAttachmentDescription const attachment {
        .format = format,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
        .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
        .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
        .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        .finalLayout = final_layout,
    };
    VkAttachmentReference const reference {
        .attachment = 0,
        .layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
    };
    VkSubpassDescription const subpass {
        .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
        .colorAttachmentCount = 1,
        .pColorAttachments = &reference,
    };
    VkSubpassDependency const dependencies[] = {
        {
            .srcSubpass = VK_SUBPASS_EXTERNAL,
            .dstSubpass = 0,
            .srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            .dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            .dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
        },
        {
            .srcSubpass = 0,
            .dstSubpass = VK_SUBPASS_EXTERNAL,
            .srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            .dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT,
            .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
            .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
        },
    };
    VkRenderPassCreateInfo const info {
        .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
        .attachmentCount = 1,
        .pAttachments = &attachment,
        .subpassCount = 1,
        .pSubpasses = &subpass,
        .dependencyCount = (u32)ArraySize(dependencies),
        .pDependencies = dependencies,
    };
    VkRenderPass pass {};
    TRY(Check(device,
              device.vk.CreateRenderPass(device.device, &info, nullptr, &pass),
              "create render pass"));
    return pass;
}

static ErrorCodeOr<VkPipeline>
CreatePipeline(VulkanDevice& device, VkRenderPass pass, Span<u8 const> fragment_spirv) {
    auto const& vk = device.vk;

    VkShaderModule modules[2] {};
    DEFER {
        for (auto const module : modules)
            vk.DestroyShaderModule(device.device, module, nullptr);
    };
    for (auto const module_index : Range(ArraySize(modules))) {
        auto const spirv = module_index == 0 ? Span<u8 const> {k_vertex_spirv} : fragment_spirv;
        VkShaderModuleCreateInfo const info {
            .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
            .codeSize = spirv.size,
            .pCode = (u32 const*)(void const*)spirv.data,
        };
        TRY(Check(device,
                  vk.CreateShaderModule(device.device, &info, nullptr, &modules[module_index]),
                  "create shader module"));
    }

    VkPipelineShaderStageCreateInfo const stages[] = {
        {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_VERTEX_BIT,
            .module = modules[0],
            .pName = "main",
        },
        {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
            .module = modules[1],
            .pName = "main",
        },
    };
    VkVertexInputBindingDescription const binding {.stride = sizeof(DrawVert)};
    VkVertexInputAttributeDescription const attributes[] = {
        {.location = 0, .format = VK_FORMAT_R32G32_SFLOAT, .offset = offsetof(DrawVert, pos)},
        {.location = 1, .format = VK_FORMAT_R32G32_SFLOAT, .offset = offsetof(DrawVert, uv)},
        {.location = 2, .format = VK_FORMAT_R8G8B8A8_UNORM, .offset = offsetof(DrawVert, col)},
    };
    VkPipelineVertexInputStateCreateInfo const vertex_input {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
        .vertexBindingDescriptionCount = 1,
        .pVertexBindingDescriptions = &binding,
        .vertexAttributeDescriptionCount = (u32)ArraySize(attributes),
        .pVertexAttributeDescriptions = attributes,
    };
    VkPipelineInputAssemblyStateCreateInfo const input_assembly {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
    };
    VkPipelineViewportStateCreateInfo const viewport {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
        .viewportCount = 1,
        .scissorCount = 1,
    };
    VkPipelineRasterizationStateCreateInfo const rasterization {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
        .polygonMode = VK_POLYGON_MODE_FILL,
        .cullMode = VK_CULL_MODE_NONE,
        .lineWidth = 1,
    };
    VkPipelineMultisampleStateCreateInfo const multisample {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
        .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
    };
    // Alpha accumulates rather than being blended like a colour channel, otherwise drawing something
    // translucent onto the opaque window would make the window itself translucent.
    VkPipelineColorBlendAttachmentState const blend_attachment {
        .blendEnable = VK_TRUE,
        .srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA,
        .dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
        .colorBlendOp = VK_BLEND_OP_ADD,
        .srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE,
        .dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
        .alphaBlendOp = VK_BLEND_OP_ADD,
        .colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT |
                          VK_COLOR_COMPONENT_A_BIT,
    };
    VkPipelineColorBlendStateCreateInfo const blend {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        .attachmentCount = 1,
        .pAttachments = &blend_attachment,
    };
    constexpr VkDynamicState k_dynamic_states[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo const dynamic_state {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
        .dynamicStateCount = (u32)ArraySize(k_dynamic_states),
        .pDynamicStates = k_dynamic_states,
    };
    VkGraphicsPipelineCreateInfo const info {
        .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
        .stageCount = (u32)ArraySize(stages),
        .pStages = stages,
        .pVertexInputState = &vertex_input,
        .pInputAssemblyState = &input_assembly,
        .pViewportState = &viewport,
        .pRasterizationState = &rasterization,
        .pMultisampleState = &multisample,
        .pColorBlendState = &blend,
        .pDynamicState = &dynamic_state,
        .layout = device.pipeline_layout,
        .renderPass = pass,
    };
    VkPipeline pipeline {};
    TRY(Check(device,
              vk.CreateGraphicsPipelines(device.device, nullptr, 1, &info, nullptr, &pipeline),
              "create pipeline"));
    return pipeline;
}

static ErrorCodeOr<TargetFormat const*> FindOrCreateTargetFormat(VulkanDevice& device, VkFormat format) {
    ASSERT(format == VK_FORMAT_B8G8R8A8_UNORM || format == VK_FORMAT_R8G8B8A8_UNORM);
    auto& target = device.target_formats[format == VK_FORMAT_B8G8R8A8_UNORM ? 0 : 1];
    target.format = format;
    if (!target.window_pass && device.can_present)
        target.window_pass = TRY(CreateRenderPass(device, format, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR));
    if (!target.offscreen_pass)
        target.offscreen_pass = TRY(CreateRenderPass(device, format, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL));
    if (!target.image_pipeline)
        target.image_pipeline = TRY(CreatePipeline(device, target.offscreen_pass, k_image_fragment_spirv));
    if (!target.atlas_pipeline)
        target.atlas_pipeline = TRY(CreatePipeline(device, target.offscreen_pass, k_atlas_fragment_spirv));
    return &target;
}

// GPU memory
// ============================================================

// Any of these can be null.
struct GpuResource {
    VkBuffer buffer;
    VkImage image;
    VkImageView view;
    VkFramebuffer framebuffer;
    VkDescriptorPool descriptor_pool;
    VkDeviceMemory memory;
    VkSemaphore semaphore;
    VkSwapchainKHR swapchain; // Destroyed after the rest, which can be views of its images.
    u8* mapped;
    usize size;
};

static void DestroyResource(VulkanDevice& device, GpuResource& resource) {
    auto const& vk = device.vk;
    vk.DestroySemaphore(device.device, resource.semaphore, nullptr);
    vk.DestroyFramebuffer(device.device, resource.framebuffer, nullptr);
    vk.DestroyDescriptorPool(device.device, resource.descriptor_pool, nullptr);
    vk.DestroyImageView(device.device, resource.view, nullptr);
    vk.DestroyImage(device.device, resource.image, nullptr);
    vk.DestroyBuffer(device.device, resource.buffer, nullptr);
    vk.FreeMemory(device.device, resource.memory, nullptr);
    if (resource.swapchain) vk.DestroySwapchainKHR(device.device, resource.swapchain, nullptr);
    resource = {};
}

struct UnusedResource {
    GpuResource resource;
    u32 num_frames_to_wait; // How many more of the window's frames must finish after the next one.
};

static ErrorCodeOr<VkDeviceMemory>
AllocateGpuMemory(VulkanDevice& device, VkMemoryRequirements const& needs, VkMemoryPropertyFlags wanted) {
    auto const type_index = ({
        Optional<u32> found {};
        for (auto const index : Range(device.memory_properties.memoryTypeCount)) {
            auto const flags = device.memory_properties.memoryTypes[index].propertyFlags;
            if ((needs.memoryTypeBits & (1u << index)) && (flags & wanted) == wanted) {
                found = index;
                break;
            }
        }
        found;
    });
    if (!type_index) return GraphicsError("no suitable memory type");
    VkMemoryAllocateInfo const info {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = needs.size,
        .memoryTypeIndex = *type_index,
    };
    VkDeviceMemory memory {};
    TRY(Check(device, device.vk.AllocateMemory(device.device, &info, nullptr, &memory), "allocate memory"));
    return memory;
}

static ErrorCodeOr<GpuResource>
CreateMappedBuffer(VulkanDevice& device, usize size, VkBufferUsageFlags usage) {
    auto const& vk = device.vk;
    GpuResource result {.size = size};
    bool success = false;
    DEFER {
        if (!success) DestroyResource(device, result);
    };
    VkBufferCreateInfo const info {
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = size,
        .usage = usage,
    };
    TRY(Check(device, vk.CreateBuffer(device.device, &info, nullptr, &result.buffer), "create buffer"));
    VkMemoryRequirements needs;
    vk.GetBufferMemoryRequirements(device.device, result.buffer, &needs);
    constexpr VkMemoryPropertyFlags k_mappable =
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    result.memory = ({
        Optional<VkDeviceMemory> memory {};
        // The CPU reads what the GPU writes, and reading uncached memory is very slow.
        if (usage & VK_BUFFER_USAGE_TRANSFER_DST_BIT)
            if (auto const cached =
                    AllocateGpuMemory(device, needs, k_mappable | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
                cached.HasValue())
                memory = cached.Value();
        if (!memory) memory = TRY(AllocateGpuMemory(device, needs, k_mappable));
        *memory;
    });
    TRY(Check(device, vk.BindBufferMemory(device.device, result.buffer, result.memory, 0), "bind buffer"));
    void* mapped {};
    TRY(Check(device,
              vk.MapMemory(device.device, result.memory, 0, VK_WHOLE_SIZE, 0, &mapped),
              "map buffer"));
    result.mapped = (u8*)mapped;
    success = true;
    return result;
}

static ErrorCodeOr<GpuResource>
CreateImage(VulkanDevice& device, UiSize size, VkFormat format, VkImageUsageFlags usage) {
    auto const& vk = device.vk;
    GpuResource result {};
    bool success = false;
    DEFER {
        if (!success) DestroyResource(device, result);
    };
    VkImageCreateInfo const info {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = format,
        .extent = {size.width, size.height, 1},
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = usage,
    };
    TRY(Check(device, vk.CreateImage(device.device, &info, nullptr, &result.image), "create image"));
    VkMemoryRequirements needs;
    vk.GetImageMemoryRequirements(device.device, result.image, &needs);
    result.memory = TRY(AllocateGpuMemory(device, needs, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT));
    TRY(Check(device, vk.BindImageMemory(device.device, result.image, result.memory, 0), "bind image"));
    success = true;
    return result;
}

constexpr VkImageSubresourceRange k_whole_image {
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .levelCount = 1,
    .layerCount = 1,
};
constexpr VkImageSubresourceLayers k_whole_image_layers {
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .layerCount = 1,
};

static ErrorCodeOr<VkImageView> CreateImageView(VulkanDevice& device, VkImage image, VkFormat format) {
    VkImageViewCreateInfo const info {
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .image = image,
        .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = format,
        .subresourceRange = k_whole_image,
    };
    VkImageView view {};
    TRY(Check(device, device.vk.CreateImageView(device.device, &info, nullptr, &view), "create image view"));
    return view;
}

static ErrorCodeOr<VkFramebuffer>
CreateFramebuffer(VulkanDevice& device, VkRenderPass pass, VkImageView view, UiSize size) {
    VkFramebufferCreateInfo const info {
        .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
        .renderPass = pass,
        .attachmentCount = 1,
        .pAttachments = &view,
        .width = size.width,
        .height = size.height,
        .layers = 1,
    };
    VkFramebuffer framebuffer {};
    TRY(Check(device,
              device.vk.CreateFramebuffer(device.device, &info, nullptr, &framebuffer),
              "create framebuffer"));
    return framebuffer;
}

// Renderer
// ============================================================

struct VulkanTexture {
    GpuResource image;
    GpuResource upload; // Until the frame that copies it into the image.
    VkDescriptorSet descriptor_set;
    UiSize size;
};

struct SwapchainImage {
    VkImageView view;
    VkFramebuffer framebuffer;
    VkSemaphore rendered; // Per image because a present gives no sign of when it has finished with it.
};

struct VulkanRenderer : public NativeRenderer {
    ~VulkanRenderer() override { Deinit(); }

    ErrorCodeOr<void> Init(UiSize size, void* native_window_arg, void* native_display_arg) override {
        ZoneScoped;
        Trace(ModuleName::Gui);
        ASSERT(!device);
        ASSERT(size.width && size.height);

        native_window = native_window_arg;
        native_display = native_display_arg;
        window_size = size;
        TRY(RecoverDevice());

        graphics_device_info.size = 0;
        FormatAdvance(
            graphics_device_info,
            "Renderer: Vulkan\nDevice: {}\nVendor ID: 0x{x}\nDevice ID: 0x{x}\nMax Texture Size: {}\n",
            FromNullTerminated(device->properties.deviceName),
            device->properties.vendorID,
            device->properties.deviceID,
            device->properties.limits.maxImageDimension2D);
        return k_success;
    }

    void Deinit() override {
        ZoneScoped;
        Trace(ModuleName::Gui);
        if (!device) return;
        auto const& vk = device->vk;

        DestroyAllTextures();
        DestroyFontTexture();
        if (window_thread) window_thread->hurry.Store(1, StoreMemoryOrder::Relaxed);
        if (!WaitForPreviousFrame()) {
            AbandonDevice();
            return;
        }
        StopWindowThread();
        if (swapchain || unused_resources.size) {
            // Presentation gives no sign of when it has finished with the semaphores.
            ScopedMutexLock const lock {device->queue_mutex};
            vk.QueueWaitIdle(device->queue);
        }
        RetireSwapchain();
        for (auto& unused : unused_resources)
            DestroyResource(*device, unused.resource);
        Clear(unused_resources);
        if (surface) vk.DestroySurfaceKHR(device->instance, surface, nullptr);
        surface = {};
        DestroyResource(*device, offscreen_target);
        DestroyResource(*device, geometry);
        for (auto& semaphore : acquire_semaphores) {
            vk.DestroySemaphore(device->device, semaphore, nullptr);
            semaphore = {};
        }
        vk.DestroyFence(device->device, frame_done, nullptr);
        vk.DestroyCommandPool(device->device, command_pool, nullptr);
        frame_done = {};
        command_pool = {};

        ReleaseVulkanDevice(device);
        device = nullptr;
    }

    void StopWindowThread() {
        if (!window_thread) return;
        ASSERT(!job_added);
        window_thread->quit.Store(1, StoreMemoryOrder::Release);
        window_thread->has_job.Signal();
        window_thread->thread.Join();
        delete window_thread;
        window_thread = nullptr;
    }

    // The GPU or its driver is stuck. We leave alone everything that it, or the window's thread, might still
    // be using. That includes the device, which the other windows replace.
    void AbandonDevice() {
        LogError(ModuleName::Gui, "Gave up waiting for the GPU, leaving its resources");
        device->lost = true;
        if (window_thread) {
            window_thread->quit.Store(1, StoreMemoryOrder::Release);
            window_thread->has_job.Signal();
            window_thread->thread.Detach();
            window_thread = nullptr;
        }
        job_added = false;
        frame_submitted = false;
        Clear(textures_to_upload);
        Clear(unused_resources);
        Clear(swapchain_images);
        swapchain = {};
        acquired_image = k_nullopt;
        surface = {};
        offscreen_target = {};
        geometry = {};
        acquire_semaphores = {};
        frame_done = {};
        command_pool = {};
        device = nullptr;
    }

    void DestroyTexture(TextureHandle& handle) override {
        ZoneScoped;
        if (handle == invalid_texture) return;
        auto* texture = (VulkanTexture*)(uintptr)handle;
        if (auto const index = Find(textures_to_upload, texture)) RemoveSwapLast(textures_to_upload, *index);
        // The previous frame might still be using these.
        Append(unused_resources, {.resource = texture->image});
        if (texture->upload.buffer) Append(unused_resources, {.resource = texture->upload});
        delete texture;
        handle = invalid_texture;
    }

    ErrorCodeOr<void> RecoverDevice() override {
        Deinit();
        auto const outcome = InitDeviceObjects();
        if (outcome.HasError()) Deinit();
        return outcome;
    }

    bool DeviceIsLost() const override { return !device || device->lost; }
    void MarkDeviceLost() override {
        if (device) device->lost = true;
    }
    u32 MaxTextureSize() const override { return device ? device->properties.limits.maxImageDimension2D : 0; }

    bool CollectPreviousFrame() override {
        if (!CollectFrameJob(0)) return false;
        if (frame_submitted) {
            auto const status = device->vk.GetFenceStatus(device->device, frame_done);
            if (status == VK_NOT_READY) return false;
            if (status == VK_ERROR_DEVICE_LOST) {
                device->lost = true;
                frame_lost = true;
            }
        }
        return true;
    }

    bool PacesFrames() override { return !IsOffscreen() && device && device->can_wait_for_present; }

    bool CanStartFrame() override {
        if (!swapchain || swapchain_outdated || acquired_image) return true;
        // RenderFrame() recreates an outdated swapchain.
        return TryAcquireImage(0) || swapchain_outdated;
    }

    ErrorCodeOr<void>
    RenderFrame(Span<DrawList*> draw_lists, UiSize new_window_size, bool wants_next_frame) override {
        // Normally ReadyForFrame() has already made sure that none of this needs to wait.
        if (!WaitForPreviousFrame())
            return GraphicsError("timed out waiting for the previous frame", VK_TIMEOUT);
        if (device->lost) return GraphicsError("the graphics device was lost", VK_ERROR_DEVICE_LOST);
        DestroyUnusedResources();

        if (window_size != new_window_size) {
            window_size = new_window_size;
            swapchain_outdated = true;
        }

        if (IsOffscreen()) {
            if (swapchain_outdated || !offscreen_target.image) {
                DestroyResource(*device, offscreen_target);
                offscreen_target = TRY(CreateOffscreenTarget());
                swapchain_outdated = false;
            }
        } else {
            for (auto const _ : Range(2)) {
                if (!swapchain || swapchain_outdated) TRY(RecreateSwapchain());
                if (acquired_image || TryAcquireImage(k_max_wait_ns)) break;
            }
            if (!acquired_image) return GraphicsError("couldn't acquire a swapchain image", VK_TIMEOUT);
        }

        auto const commands = TRY(BeginCommands());
        RecordTextureUploads(commands);
        TRY(RecordDrawLists(
            commands,
            IsOffscreen() ? target_format->offscreen_pass : target_format->window_pass,
            IsOffscreen() ? offscreen_target.framebuffer : swapchain_images[*acquired_image].framebuffer,
            IsOffscreen() ? window_size : UiSize {(u16)swapchain_extent.width, (u16)swapchain_extent.height},
            draw_lists));
        return Submit(commands, !IsOffscreen(), wants_next_frame);
    }

    bool IsOffscreen() const { return native_window == nullptr; }

    ErrorCodeOr<void> InitDeviceObjects() {
        device = TRY(AcquireVulkanDevice());
        auto const& vk = device->vk;

        VkCommandPoolCreateInfo const pool_info {
            .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
            .flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT,
            .queueFamilyIndex = device->queue_family,
        };
        TRY(Check(*device,
                  vk.CreateCommandPool(device->device, &pool_info, nullptr, &command_pool),
                  "create command pool"));
        VkCommandBufferAllocateInfo const command_buffer_info {
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
            .commandPool = command_pool,
            .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
            .commandBufferCount = 1,
        };
        TRY(Check(*device,
                  vk.AllocateCommandBuffers(device->device, &command_buffer_info, &command_buffer),
                  "allocate command buffer"));
        VkFenceCreateInfo const fence_info {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        TRY(Check(*device,
                  vk.CreateFence(device->device, &fence_info, nullptr, &frame_done),
                  "create fence"));

        window_thread = new WindowThread {.device = device};
        window_thread->thread.Start([thread = window_thread]() { RunWindowThread(*thread); }, "vulkan");

        if (IsOffscreen()) {
            target_format = TRY(FindOrCreateTargetFormat(*device, VK_FORMAT_R8G8B8A8_UNORM));
            return k_success;
        }

        if (!device->can_present) return GraphicsError("Vulkan can't draw to windows here");
        // Make sure that the X server knows about the window, which was created on another connection.
        XSync((Display*)native_display, 0);
        window_thread->window = (xcb_window_t)(uintptr)native_window;
        VkXcbSurfaceCreateInfoKHR const surface_info {
            .sType = VK_STRUCTURE_TYPE_XCB_SURFACE_CREATE_INFO_KHR,
            .connection = device->connection,
            .window = window_thread->window,
        };
        TRY(Check(*device,
                  vk.CreateXcbSurfaceKHR(device->instance, &surface_info, nullptr, &surface),
                  "create surface"));
        VkBool32 supported {};
        TRY(Check(*device,
                  vk.GetPhysicalDeviceSurfaceSupportKHR(device->physical_device,
                                                        device->queue_family,
                                                        surface,
                                                        &supported),
                  "check surface support"));
        if (!supported) return GraphicsError("the GPU can't present to this window");
        return RecreateSwapchain();
    }

    // Commands
    // ========================================================

    // Takes the frame back from the window's thread. False if the thread isn't finished with it, in which
    // case a timeout of 0 means the thread asks for a redraw when it is.
    bool CollectFrameJob(u32 timeout_ms) {
        if (!job_added) return true;
        auto& job_pending = window_thread->job_pending;
        if (job_pending.Load(LoadMemoryOrder::Acquire)) {
            if (timeout_ms) {
                if (!WaitIfValueIsExpectedStrong(job_pending, 1, timeout_ms)) return false;
            } else {
                window_thread->redraw_wanted.Store(1, StoreMemoryOrder::SequentiallyConsistent);
                if (job_pending.Load(LoadMemoryOrder::SequentiallyConsistent)) return false;
                window_thread->redraw_wanted.Store(0, StoreMemoryOrder::Relaxed);
            }
        }
        job_added = false;

        auto const& job = window_thread->job;
        for (auto const result : Array {job.submit_result, job.present_result}) {
            if (result == VK_SUCCESS) continue;
            if (result == VK_SUBOPTIMAL_KHR) {
                // It was shown, and some drivers always say this. It only matters to us if the window has
                // changed size.
                if (SwapchainMatchesWindow()) continue;
            } else if (result != VK_ERROR_OUT_OF_DATE_KHR)
                LogError(ModuleName::Gui,
                         "Failed to submit a frame: {}",
                         GraphicsError("submit or present", result));
            swapchain_outdated = true;
            frame_lost = true;
            if (result == VK_ERROR_DEVICE_LOST) device->lost = true;
        }
        frame_submitted = job.submit_result == VK_SUCCESS;
        if (job.swapchain) OnImageAcquired(job.next_image_result, job.next_image_index);
        return true;
    }

    // False if there isn't an image yet, or if the swapchain needs recreating.
    bool OnImageAcquired(VkResult result, u32 image_index) {
        if (result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR) {
            acquired_image = image_index;
            acquired_image_semaphore = next_acquire_semaphore;
            next_acquire_semaphore ^= 1;
            return true;
        }
        if (result == VK_TIMEOUT || result == VK_NOT_READY) return false;
        if (result == VK_ERROR_DEVICE_LOST) device->lost = true;
        swapchain_outdated = true;
        return false;
    }

    // Alternates between two, since the previous frame might still be waiting on the other. The one before
    // that has finished.
    ErrorCodeOr<VkSemaphore> AcquireSemaphore() {
        auto& semaphore = acquire_semaphores[next_acquire_semaphore];
        if (!semaphore) {
            VkSemaphoreCreateInfo const info {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
            TRY(Check(*device,
                      device->vk.CreateSemaphore(device->device, &info, nullptr, &semaphore),
                      "create semaphore"));
        }
        return semaphore;
    }

    bool WaitForPreviousFrame() {
        // Nobody waits on an offscreen render interactively, and software drivers can be very slow.
        auto const max_wait_ns = IsOffscreen() ? k_max_wait_ns * 30 : k_max_wait_ns;
        if (!CollectFrameJob((u32)(max_wait_ns / 1'000'000))) return false;
        if (!frame_submitted) return true;
        ZoneScoped;
        auto const result = device->vk.WaitForFences(device->device, 1, &frame_done, VK_TRUE, max_wait_ns);
        if (result == VK_TIMEOUT) return false;
        if (result == VK_ERROR_DEVICE_LOST) {
            device->lost = true;
            frame_lost = true;
        }
        frame_submitted = false;
        return true;
    }

    void DestroyUnusedResources() {
        ASSERT(!job_added && !frame_submitted);
        for (usize index = 0; index < unused_resources.size;) {
            auto& unused = unused_resources[index];
            if (unused.num_frames_to_wait) {
                --unused.num_frames_to_wait;
                ++index;
                continue;
            }
            DestroyResource(*device, unused.resource);
            Remove(unused_resources, index);
        }
    }

    ErrorCodeOr<VkCommandBuffer> BeginCommands() {
        ASSERT(!job_added && !frame_submitted);
        auto const& vk = device->vk;
        TRY(Check(*device, vk.ResetCommandPool(device->device, command_pool, 0), "reset command pool"));
        VkCommandBufferBeginInfo const info {
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
            .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
        };
        TRY(Check(*device, vk.BeginCommandBuffer(command_buffer, &info), "begin command buffer"));
        return command_buffer;
    }

    ErrorCodeOr<void> Submit(VkCommandBuffer commands, bool presents, bool wants_next_frame) {
        ZoneScoped;
        auto const& vk = device->vk;
        TRY(Check(*device, vk.EndCommandBuffer(commands), "end command buffer"));
        auto& job = window_thread->job;
        job.commands = commands;
        job.done = frame_done;
        job.swapchain = nullptr;
        job.present_id = 0;
        job.wants_next_frame = wants_next_frame;
        if (presents) {
            if (device->can_wait_for_present) job.present_id = ++last_present_id;
            job.swapchain = swapchain;
            job.image_index = *acquired_image;
            job.image_acquired = acquire_semaphores[acquired_image_semaphore];
            job.rendered = swapchain_images[*acquired_image].rendered;
            job.next_image_acquired = TRY(AcquireSemaphore());
        }
        TRY(Check(*device, vk.ResetFences(device->device, 1, &frame_done), "reset fence"));
        if (presents) acquired_image = k_nullopt;
        window_thread->job_pending.Store(1, StoreMemoryOrder::Relaxed);
        window_thread->has_job.Signal();
        job_added = true;
        return k_success;
    }

    void TransitionImage(VkCommandBuffer commands,
                         VkImage image,
                         VkImageLayout old_layout,
                         VkImageLayout new_layout) {
        auto const uploading = new_layout == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        VkImageMemoryBarrier const barrier {
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .srcAccessMask = uploading ? 0u : VK_ACCESS_TRANSFER_WRITE_BIT,
            .dstAccessMask = uploading ? VK_ACCESS_TRANSFER_WRITE_BIT : VK_ACCESS_SHADER_READ_BIT,
            .oldLayout = old_layout,
            .newLayout = new_layout,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = image,
            .subresourceRange = k_whole_image,
        };
        device->vk.CmdPipelineBarrier(
            commands,
            uploading ? VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT : VK_PIPELINE_STAGE_TRANSFER_BIT,
            uploading ? VK_PIPELINE_STAGE_TRANSFER_BIT : VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
            0,
            0,
            nullptr,
            0,
            nullptr,
            1,
            &barrier);
    }

    // Drawing
    // ========================================================

    ErrorCodeOr<TextureHandle>
    CreateGpuTexture(u8 const* pixels, UiSize size, PixelFormat pixel_format) override {
        if (!device) return GraphicsError("no graphics device");
        auto const format = pixel_format == PixelFormat::R8 ? VK_FORMAT_R8_UNORM : VK_FORMAT_R8G8B8A8_UNORM;
        auto const num_bytes = (usize)size.width * size.height * (pixel_format == PixelFormat::R8 ? 1 : 4);
        auto const& vk = device->vk;
        auto* texture = new VulkanTexture {.size = size};
        bool success = false;
        DEFER {
            if (!success) {
                DestroyResource(*device, texture->image);
                DestroyResource(*device, texture->upload);
                delete texture;
            }
        };

        texture->upload = TRY(CreateMappedBuffer(*device, num_bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT));
        CopyMemory(texture->upload.mapped, pixels, num_bytes);

        auto& image = texture->image;
        image = TRY(
            CreateImage(*device, size, format, VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT));
        image.view = TRY(CreateImageView(*device, image.image, format));

        VkDescriptorPoolSize const pool_sizes[] = {
            {.type = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, .descriptorCount = 1},
            {.type = VK_DESCRIPTOR_TYPE_SAMPLER, .descriptorCount = 1},
        };
        VkDescriptorPoolCreateInfo const pool_info {
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
            .maxSets = 1,
            .poolSizeCount = (u32)ArraySize(pool_sizes),
            .pPoolSizes = pool_sizes,
        };
        TRY(Check(*device,
                  vk.CreateDescriptorPool(device->device, &pool_info, nullptr, &image.descriptor_pool),
                  "create descriptor pool"));
        VkDescriptorSetAllocateInfo const set_info {
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
            .descriptorPool = image.descriptor_pool,
            .descriptorSetCount = 1,
            .pSetLayouts = &device->descriptor_set_layout,
        };
        TRY(Check(*device,
                  vk.AllocateDescriptorSets(device->device, &set_info, &texture->descriptor_set),
                  "allocate descriptor set"));
        VkDescriptorImageInfo const image_info {
            .imageView = image.view,
            .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        };
        VkWriteDescriptorSet const write {
            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
            .dstSet = texture->descriptor_set,
            .dstBinding = 0,
            .descriptorCount = 1,
            .descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
            .pImageInfo = &image_info,
        };
        vk.UpdateDescriptorSets(device->device, 1, &write, 0, nullptr);

        Append(textures_to_upload, texture);
        success = true;
        return (TextureHandle)(uintptr)texture;
    }

    void RecordTextureUploads(VkCommandBuffer commands) {
        for (auto* texture : textures_to_upload) {
            auto const image = texture->image.image;
            TransitionImage(commands, image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
            VkBufferImageCopy const copy {
                .imageSubresource = k_whole_image_layers,
                .imageExtent = {texture->size.width, texture->size.height, 1},
            };
            device->vk.CmdCopyBufferToImage(commands,
                                            texture->upload.buffer,
                                            image,
                                            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                            1,
                                            &copy);
            TransitionImage(commands,
                            image,
                            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            // Destroyed once this frame is finished.
            Append(unused_resources, {.resource = texture->upload});
            texture->upload = {};
        }
        Clear(textures_to_upload);
    }

    ErrorCodeOr<void> RecordDrawLists(VkCommandBuffer commands,
                                      VkRenderPass pass,
                                      VkFramebuffer framebuffer,
                                      UiSize framebuffer_size,
                                      Span<DrawList*> draw_lists) {
        ZoneScoped;
        auto const& vk = device->vk;

        auto const sizes = GeometrySizeInBytes(draw_lists);
        auto const geometry_size = Max(sizes.vertices + sizes.indices, 1uz);
        if (geometry.size < geometry_size) {
            DestroyResource(*device, geometry);
            geometry =
                TRY(CreateMappedBuffer(*device,
                                       geometry_size + (geometry_size / 2),
                                       VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT));
        }

        WriteGeometry(draw_lists, geometry.mapped, geometry.mapped + sizes.vertices);

        VkClearValue const clear {.color = {.float32 = {k_window_clear_colour[0],
                                                        k_window_clear_colour[1],
                                                        k_window_clear_colour[2],
                                                        k_window_clear_colour[3]}}};
        VkRenderPassBeginInfo const pass_info {
            .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
            .renderPass = pass,
            .framebuffer = framebuffer,
            .renderArea = {.extent = {framebuffer_size.width, framebuffer_size.height}},
            .clearValueCount = 1,
            .pClearValues = &clear,
        };
        vk.CmdBeginRenderPass(commands, &pass_info, VK_SUBPASS_CONTENTS_INLINE);

        VkViewport const viewport {
            .width = (f32)window_size.width,
            .height = (f32)window_size.height,
            .maxDepth = 1,
        };
        vk.CmdSetViewport(commands, 0, 1, &viewport);
        auto const pixels_to_clip = PixelsToClip(window_size);
        vk.CmdPushConstants(commands,
                            device->pipeline_layout,
                            VK_SHADER_STAGE_VERTEX_BIT,
                            0,
                            sizeof(pixels_to_clip),
                            &pixels_to_clip);
        constexpr VkDeviceSize k_vertices_offset = 0;
        vk.CmdBindVertexBuffers(commands, 0, 1, &geometry.buffer, &k_vertices_offset);
        vk.CmdBindIndexBuffer(commands, geometry.buffer, sizes.vertices, VK_INDEX_TYPE_UINT32);

        VkPipeline bound_pipeline {};
        auto bound_texture = invalid_texture;
        ForEachDrawBatch(
            {.draw_lists = draw_lists, .framebuffer_size = framebuffer_size, .renderer = *this},
            [&](DrawBatch const& batch) {
                auto const pipeline =
                    batch.is_image ? target_format->image_pipeline : target_format->atlas_pipeline;
                if (pipeline != bound_pipeline) {
                    vk.CmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
                    bound_pipeline = pipeline;
                }
                if (batch.texture != bound_texture) {
                    vk.CmdBindDescriptorSets(commands,
                                             VK_PIPELINE_BIND_POINT_GRAPHICS,
                                             device->pipeline_layout,
                                             0,
                                             1,
                                             &((VulkanTexture const*)(uintptr)batch.texture)->descriptor_set,
                                             0,
                                             nullptr);
                    bound_texture = batch.texture;
                }
                VkRect2D const scissor {
                    .offset = {batch.scissor.x, batch.scissor.y},
                    .extent = {batch.scissor.w, batch.scissor.h},
                };
                vk.CmdSetScissor(commands, 0, 1, &scissor);
                vk.CmdDrawIndexed(commands,
                                  batch.num_indices,
                                  1,
                                  batch.first_index,
                                  (s32)batch.first_vertex,
                                  0);
            });

        vk.CmdEndRenderPass(commands);
        return k_success;
    }

    // Targets
    // ========================================================

    ErrorCodeOr<GpuResource> CreateOffscreenTarget() {
        auto target = TRY(CreateImage(*device,
                                      window_size,
                                      target_format->format,
                                      VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT));
        bool success = false;
        DEFER {
            if (!success) DestroyResource(*device, target);
        };
        target.view = TRY(CreateImageView(*device, target.image, target_format->format));
        target.framebuffer =
            TRY(CreateFramebuffer(*device, target_format->offscreen_pass, target.view, window_size));
        success = true;
        return target;
    }

    // Fences cover our own rendering but not presentation, which might still be using the semaphores. Without
    // waiting for the whole queue, the only sign that it has finished is that later frames have.
    void RetireSwapchain() {
        if (!swapchain) return;
        constexpr u32 k_frames_to_wait = 2;
        for (auto const& image : swapchain_images)
            Append(unused_resources,
                   {
                       .resource = {.view = image.view,
                                    .framebuffer = image.framebuffer,
                                    .semaphore = image.rendered},
                       .num_frames_to_wait = k_frames_to_wait,
                   });
        Clear(swapchain_images);
        // An acquired image that won't be presented leaves its semaphore signalled, with no way to reset it.
        if (acquired_image) {
            auto& semaphore = acquire_semaphores[acquired_image_semaphore];
            Append(unused_resources,
                   {.resource = {.semaphore = semaphore}, .num_frames_to_wait = k_frames_to_wait});
            semaphore = {};
            acquired_image = k_nullopt;
        }
        Append(unused_resources,
               {.resource = {.swapchain = swapchain}, .num_frames_to_wait = k_frames_to_wait});
        swapchain = {};
    }

    bool SwapchainMatchesWindow() {
        VkSurfaceCapabilitiesKHR capabilities;
        if (device->vk.GetPhysicalDeviceSurfaceCapabilitiesKHR(device->physical_device,
                                                               surface,
                                                               &capabilities) != VK_SUCCESS)
            return false;
        return capabilities.currentExtent.width == swapchain_extent.width &&
               capabilities.currentExtent.height == swapchain_extent.height;
    }

    ErrorCodeOr<void> RecreateSwapchain() {
        ZoneScoped;
        auto const& vk = device->vk;

        VkSurfaceCapabilitiesKHR capabilities;
        TRY(Check(*device,
                  vk.GetPhysicalDeviceSurfaceCapabilitiesKHR(device->physical_device, surface, &capabilities),
                  "get surface capabilities"));
        // X11 only allows the window's actual size, which can differ from ours part-way through a resize. We
        // draw what fits, and presenting tells us when this swapchain no longer matches the window.
        swapchain_extent = {
            Clamp<u32>(window_size.width,
                       capabilities.minImageExtent.width,
                       capabilities.maxImageExtent.width),
            Clamp<u32>(window_size.height,
                       capabilities.minImageExtent.height,
                       capabilities.maxImageExtent.height),
        };

        auto const format = ({
            Array<VkSurfaceFormatKHR, 32> formats;
            auto num_formats = (u32)formats.size;
            TRY(Check(*device,
                      vk.GetPhysicalDeviceSurfaceFormatsKHR(device->physical_device,
                                                            surface,
                                                            &num_formats,
                                                            formats.data),
                      "get surface formats"));
            auto const index =
                FindIf(formats.Items().SubSpan(0, num_formats), [](VkSurfaceFormatKHR const& f) {
                    return f.format == VK_FORMAT_B8G8R8A8_UNORM || f.format == VK_FORMAT_R8G8B8A8_UNORM;
                });
            if (!index) return GraphicsError("no usable surface format");
            formats[*index];
        });
        target_format = TRY(FindOrCreateTargetFormat(*device, format.format));

        // When we can wait for each frame to be shown before starting the next, FIFO never has a frame
        // waiting. Otherwise mailbox replaces a waiting frame rather than queueing behind it, so what's shown
        // is always the latest input. Neither tears. FIFO is the only mode that always exists.
        auto const present_mode = ({
            Array<VkPresentModeKHR, 16> modes;
            auto num_modes = (u32)modes.size;
            TRY(Check(*device,
                      vk.GetPhysicalDeviceSurfacePresentModesKHR(device->physical_device,
                                                                 surface,
                                                                 &num_modes,
                                                                 modes.data),
                      "get present modes"));
            auto const has_mailbox =
                Contains(modes.Items().SubSpan(0, num_modes), VK_PRESENT_MODE_MAILBOX_KHR);
            (has_mailbox && !device->can_wait_for_present) ? VK_PRESENT_MODE_MAILBOX_KHR
                                                           : VK_PRESENT_MODE_FIFO_KHR;
        });

        VkSwapchainCreateInfoKHR const info {
            .sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
            .surface = surface,
            .minImageCount = capabilities.maxImageCount
                                 ? Min(capabilities.minImageCount, capabilities.maxImageCount)
                                 : capabilities.minImageCount,
            .imageFormat = format.format,
            .imageColorSpace = format.colorSpace,
            .imageExtent = swapchain_extent,
            .imageArrayLayers = 1,
            .imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
            .preTransform = capabilities.currentTransform,
            .compositeAlpha = (capabilities.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR)
                                  ? VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR
                                  : VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR,
            .presentMode = present_mode,
            .clipped = VK_TRUE,
            // The old one keeps showing until the new one has something to show.
            .oldSwapchain = swapchain,
        };
        VkSwapchainKHR new_swapchain {};
        auto const result = vk.CreateSwapchainKHR(device->device, &info, nullptr, &new_swapchain);
        // The old one is retired even if that failed.
        RetireSwapchain();
        TRY(Check(*device, result, "create swapchain"));
        swapchain = new_swapchain;

        VkSemaphoreCreateInfo const semaphore_info {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};

        Array<VkImage, 16> images;
        auto num_images = (u32)images.size;
        TRY(Check(*device,
                  vk.GetSwapchainImagesKHR(device->device, swapchain, &num_images, images.data),
                  "get swapchain images"));
        for (auto const image : images.Items().SubSpan(0, num_images)) {
            // Appended first so that RetireSwapchain() cleans up if one of these fails.
            Append(swapchain_images, SwapchainImage {});
            auto& item = Last(swapchain_images);
            item.view = TRY(CreateImageView(*device, image, format.format));
            item.framebuffer =
                TRY(CreateFramebuffer(*device,
                                      target_format->window_pass,
                                      item.view,
                                      {(u16)swapchain_extent.width, (u16)swapchain_extent.height}));
            TRY(Check(*device,
                      vk.CreateSemaphore(device->device, &semaphore_info, nullptr, &item.rendered),
                      "create semaphore"));
        }
        LogDebug(ModuleName::Gui,
                 "Vulkan swapchain: {}x{}, {} images, present mode {}, waits for presents: {}",
                 swapchain_extent.width,
                 swapchain_extent.height,
                 num_images,
                 (int)present_mode,
                 device->can_wait_for_present);
        swapchain_outdated = false;
        return k_success;
    }

    // False if there isn't an image yet, or if the swapchain needs recreating.
    bool TryAcquireImage(u64 timeout_ns) {
        ZoneScoped;
        ASSERT(!acquired_image);
        auto const semaphore = AcquireSemaphore();
        if (semaphore.HasError()) return false;
        u32 image_index {};
        auto const result = device->vk.AcquireNextImageKHR(device->device,
                                                           swapchain,
                                                           timeout_ns,
                                                           semaphore.Value(),
                                                           nullptr,
                                                           &image_index);
        return OnImageAcquired(result, image_index);
    }

    ErrorCodeOr<Span<u8 const>>
    ReadBack(Span<DrawList*> draw_lists, PixelRegion region, Allocator& arena) override {
        auto const& vk = device->vk;
        if (!WaitForPreviousFrame()) return GraphicsError("timed out", VK_TIMEOUT);

        // Windows aren't rendered in a way that can be read back, so we render them again.
        auto target = IsOffscreen() ? offscreen_target : TRY(CreateOffscreenTarget());
        DEFER {
            if (!IsOffscreen()) Append(unused_resources, {.resource = target});
        };
        auto const num_pixels = (usize)region.w * region.h;
        auto const buffer =
            TRY(CreateMappedBuffer(*device, num_pixels * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT));
        DEFER { Append(unused_resources, {.resource = buffer}); };

        auto const commands = TRY(BeginCommands());
        if (!IsOffscreen())
            TRY(RecordDrawLists(commands,
                                target_format->offscreen_pass,
                                target.framebuffer,
                                window_size,
                                draw_lists));
        VkBufferImageCopy const copy {
            .imageSubresource = k_whole_image_layers,
            .imageOffset = {(s32)region.x, (s32)region.y, 0},
            .imageExtent = {region.w, region.h, 1},
        };
        vk.CmdCopyImageToBuffer(commands,
                                target.image,
                                VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                buffer.buffer,
                                1,
                                &copy);
        VkMemoryBarrier const host_read {
            .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
            .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
            .dstAccessMask = VK_ACCESS_HOST_READ_BIT,
        };
        vk.CmdPipelineBarrier(commands,
                              VK_PIPELINE_STAGE_TRANSFER_BIT,
                              VK_PIPELINE_STAGE_HOST_BIT,
                              0,
                              1,
                              &host_read,
                              0,
                              nullptr,
                              0,
                              nullptr);
        TRY(Submit(commands, false, false));
        if (!WaitForPreviousFrame()) return GraphicsError("timed out", VK_TIMEOUT);

        auto const rgba = arena.Clone(Span<u8 const> {buffer.mapped, num_pixels * 4});
        if (target_format->format == VK_FORMAT_B8G8R8A8_UNORM) SwapRedAndBlue(rgba);
        return Span<u8 const> {rgba};
    }

    VulkanDevice* device {};
    void* native_window {}; // Null when offscreen.
    void* native_display {};
    UiSize window_size {};
    TargetFormat const* target_format {};

    VkCommandPool command_pool {};
    VkCommandBuffer command_buffer {};
    VkFence frame_done {};
    WindowThread* window_thread {}; // Allocated so that it can be abandoned along with a stuck GPU.
    bool job_added {}; // The window's thread might still be using its job.
    bool frame_submitted {}; // The GPU might still be using anything that the previous frame needed.

    GpuResource geometry {};
    MallocArrayList<VulkanTexture*> textures_to_upload {};
    MallocArrayList<UnusedResource> unused_resources {};

    VkSurfaceKHR surface {};
    VkSwapchainKHR swapchain {};
    VkExtent2D swapchain_extent {};
    bool swapchain_outdated {};
    Array<VkSemaphore, 2> acquire_semaphores {};
    u8 next_acquire_semaphore {}; // Index into acquire_semaphores.
    u8 acquired_image_semaphore {}; // Index into acquire_semaphores, signalled once acquired_image is ready.
    MallocArrayList<SwapchainImage> swapchain_images {};
    Optional<u32> acquired_image {};
    u64 last_present_id {}; // Only ever increases, even across swapchains.

    GpuResource offscreen_target {};
};

bool NativeRendererSupported(bool offscreen) {
    // Kept because checking means starting the driver.
    static Optional<bool> can_render {};
    static Optional<bool> can_present {};
    auto& result = offscreen ? can_render : can_present;
    if (!result) {
        auto const device = AcquireVulkanDevice();
        if (device.HasError()) {
            LogInfo(ModuleName::Gui, "Vulkan is unavailable: {}", device.Error());
            result = false;
        } else {
            DEFER { ReleaseVulkanDevice(device.Value()); };
            // Mesa's software renderer is often installed as well as its drivers. If it's all there is, the
            // GPU is probably too old for Vulkan but does have OpenGL.
            ArenaStartingFixed<64> scratch {PageAllocator::Instance()};
            auto const is_software = device.Value()->properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU &&
                                     !GetEnvironmentVariable("FLOE_ALLOW_SOFTWARE_VULKAN"_s, scratch);
            result = offscreen || (device.Value()->can_present && !is_software);
        }
    }
    return *result;
}

NativeRenderer* CreateNativeRenderer() { return new VulkanRenderer(); }
