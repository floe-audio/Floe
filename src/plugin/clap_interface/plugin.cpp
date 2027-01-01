// Copyright 2018-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

#include "plugin.hpp"

#include <clap/ext/audio-ports.h>
#include <clap/ext/note-ports.h>
#include <clap/ext/params.h>
#include <clap/ext/posix-fd-support.h>
#include <clap/ext/state.h>
#include <clap/ext/thread-pool.h>
#include <clap/ext/timer-support.h>
#include <clap/host.h>
#include <clap/id.h>
#include <clap/plugin.h>
#include <clap/process.h>
#include <clapwrapper/auv2.h>

#include "base/diagnostics/debug.hpp"
#include "base/diagnostics/tracy_wrapped.hpp"
#include "base/foundation/foundation.hpp"
#include "base/foundation/utils/memory.hpp"
#include "base/os/threading.hpp"

#include "shared/app/engine_prefs.hpp"
#include "shared/app/error_reporting.hpp"
#include "shared/app/global.hpp"
#include "shared/app/preferences.hpp"
#include "shared/app/sentry.hpp"
#include "shared/descriptors/param_descriptors.hpp"

#include "dsp/scoped_fp_environment.hpp"
#include "engine/engine.hpp"
#include "engine/shared_engine_systems.hpp"
#include "gui/core/gui_prefs.hpp"
#include "gui/framework/app_window.hpp"
#include "processor/processor.hpp"

//
#include "base/os/undef_windows_macros.h"

[[clang::no_destroy]] Optional<SharedEngineSystems> g_shared_engine_systems {};

// Logging is non-realtime only. We don't log in the audio thread.
// Some main-thread CLAP functions are called very frequently, so we only log them at a certain level.
enum class ClapFunctionType : u8 {
    NonRecurring,
    Any,
};
constexpr ClapFunctionType k_clap_logging_level = ClapFunctionType::NonRecurring;

// To make our CLAP interface bulletproof, we store a known index (based on a magic number) in the plugin_data
// and only access our corresponding object if it's valid. This is safer than the alternative of directly
// storing a pointer and dereferencing it without knowing for sure it's ours.
constexpr uintptr k_clap_plugin_data_magic = 0xF10E;

inline Optional<FloeInstanceIndex> IndexFromPluginData(uintptr plugin_data) {
    auto v = plugin_data;
    if (v < k_clap_plugin_data_magic) [[unlikely]]
        return k_nullopt;
    auto index = v - k_clap_plugin_data_magic;
    if (index >= k_max_num_floe_instances) [[unlikely]]
        return k_nullopt;
    return (FloeInstanceIndex)index;
}

inline void* PluginDataFromIndex(FloeInstanceIndex index) {
    return (void*)(k_clap_plugin_data_magic + index);
}

struct FloePluginInstance {
    FloePluginInstance(clap_host const& host,
                       FloeInstanceIndex index,
                       clap_plugin const& plugin_interface_template)
        : host(host)
        , index(index) {
        Trace(ModuleName::Main);
        clap_plugin = plugin_interface_template;
        clap_plugin.plugin_data = PluginDataFromIndex(index);
    }
    ~FloePluginInstance() {
        ZoneScoped;
        Trace(ModuleName::Gui);
    }

    clap_host const& host;
    FloeInstanceIndex const index;

    clap_plugin clap_plugin;

    bool initialised {false};
    bool active {false};
    bool processing {false};
    u32 min_block_size {};
    u32 max_block_size {};

    TracyMessageConfig trace_config {
        .category = "clap",
        .colour = 0xa88e39,
        .object_id = index,
    };

    Arena arena {PageAllocator::Instance()};

    Optional<Engine> engine {};

    u64 window_size_listener_id {};

    Optional<AppWindow> app_window {};

    bool gui_opened {false};
};

inline Allocator& FloeInstanceAllocator() { return PageAllocator::Instance(); }

static u16 g_floe_instances_initialised {};
static Array<FloePluginInstance*, k_max_num_floe_instances> g_floe_instances {};

// create_plugin may be called from any thread, so a slot is claimed here before g_floe_instances is
// written. Each slot of g_floe_instances is then only touched by whoever holds its claim.
static Array<Atomic<bool>, k_max_num_floe_instances> g_floe_instance_slot_claimed {};

static Optional<FloeInstanceIndex> ClaimFreeInstanceSlot() {
    for (auto [index, claimed] : Enumerate<FloeInstanceIndex>(g_floe_instance_slot_claimed))
        if (!claimed.Exchange(true, RmwMemoryOrder::AcquireRelease)) return index;
    return k_nullopt;
}

static void ReleaseInstanceSlot(FloeInstanceIndex index) {
    ASSERT(g_floe_instances[index] == nullptr);
    g_floe_instance_slot_claimed[index].Store(false, StoreMemoryOrder::Release);
}

static Array<Atomic<bool>, k_max_num_floe_instances> g_request_gui_update {};

void RequestGuiUpdate(FloeInstanceIndex index) {
    g_request_gui_update[index].Store(true, StoreMemoryOrder::Release);
}

bool ConsumeGuiUpdateRequest(FloeInstanceIndex index) {
    return g_request_gui_update[index].Exchange(false, RmwMemoryOrder::Acquire);
}

// The params value_to_text/text_to_value callbacks are thread-safe (a host may call them from any
// thread), but preferences may only be read on the main thread. We mirror the preference here and keep
// it in sync from the main thread via the preference-changed handler.
static Atomic<bool> g_show_cutoff_in_semitones {false};

inline void LogClapFunction(ClapFunctionType level, String name) {
    if (k_clap_logging_level >= level) LogInfo(ModuleName::Clap, name);
}

inline void LogClapFunction(ClapFunctionType level, String name, String format, auto... args) {
    if (k_clap_logging_level >= level) {
        ArenaStartingFixed<400> arena {PageAllocator::Instance()};
        LogInfo(ModuleName::Clap, "{}: {}", name, Format(arena, format, args...));
    }
}

inline bool Check(FloePluginInstance& floe, bool condition, String function_name, String message) {
    if (!condition) [[unlikely]] {
        ReportError(ErrorLevel::Error,
                    HashMultiple(Array {function_name, message}),
                    "{} #{}: {}",
                    function_name,
                    floe.index,
                    message);
    }
    return condition;
}

inline bool Check(bool condition, String function_name, String message) {
    if (!condition) [[unlikely]] {
        ReportError(ErrorLevel::Error,
                    HashMultiple(Array {function_name, message}),
                    "{}: {}",
                    function_name,
                    message);
    }
    return condition;
}

static FloePluginInstance* ExtractFloe(clap_plugin const* plugin) {
    if (!plugin) [[unlikely]]
        return nullptr;
    auto index = IndexFromPluginData((uintptr)plugin->plugin_data);
    if (!index) [[unlikely]]
        return nullptr;
    return g_floe_instances[*index];
}

bool ClapStateSave(clap_plugin const* plugin, clap_ostream const* stream) {
    ZoneScoped;
    if (PanicOccurred()) return false;

    try {
        constexpr String k_func = "state.save";

        auto& floe = *({
            auto f = ExtractFloe(plugin);
            if (!Check(f, k_func, "plugin ptr is invalid")) return false;
            f;
        });
        ScopedLogInstance const log_instance {floe.index};

        if (!Check(floe, stream, k_func, "stream is null")) return false;
        if (!Check(floe, IsMainThread(floe.host) != IsThreadResult::No, k_func, "not main thread"))
            return false;
        if (!Check(floe, EnterLogicalMainThread(), k_func, "multiple main threads")) return false;
        DEFER { LeaveLogicalMainThread(); };
        if (!Check(floe, floe.initialised, k_func, "not initialised")) return false;

        LogClapFunction(ClapFunctionType::NonRecurring, k_func);

        return SaveHostState(*floe.engine, *stream);
    } catch (PanicException) {
        return false;
    }
}

static bool ClapStateLoad(clap_plugin const* plugin, clap_istream const* stream) {
    ZoneScoped;
    if (PanicOccurred()) return false;

    try {
        constexpr String k_func = "state.load";

        auto& floe = *({
            auto f = ExtractFloe(plugin);
            if (!Check(f, k_func, "plugin ptr is invalid")) return false;
            f;
        });
        ScopedLogInstance const log_instance {floe.index};

        if (!Check(floe, stream, k_func, "stream is null")) return false;
        if (!Check(floe, IsMainThread(floe.host) != IsThreadResult::No, k_func, "not main thread"))
            return false;
        if (!Check(floe, floe.initialised, k_func, "not initialised")) return false;

        if (!Check(floe, EnterLogicalMainThread(), k_func, "multiple main threads")) return false;
        DEFER { LeaveLogicalMainThread(); };

        LogClapFunction(ClapFunctionType::NonRecurring, k_func);

        return LoadHostState(*floe.engine, *stream);
    } catch (PanicException) {
        return false;
    }
}

static clap_plugin_state const floe_plugin_state {
    .save = ClapStateSave,
    .load = ClapStateLoad,
};

static bool ReportIfError(ErrorCodeOr<void> const& ec, String name) {
    if (ec.HasError()) {
        ReportError(ErrorLevel::Warning, Hash(name), "{}: {}", name, ec.Error());
        return false;
    }
    return true;
}

char const* WindowEventString(windowing::EventType type) {
    switch (type) {
        case windowing::EventType::Close: return "Close";
        case windowing::EventType::Configure: return "Configure";
        case windowing::EventType::FocusIn: return "FocusIn";
        case windowing::EventType::FocusOut: return "FocusOut";
        case windowing::EventType::Nothing: return "Nothing";
        case windowing::EventType::Realize: return "Realize";
        case windowing::EventType::Unrealize: return "Unrealize";
        case windowing::EventType::Update: return "Update";
        case windowing::EventType::Expose: return "Expose";
        case windowing::EventType::KeyPress: return "KeyPress";
        case windowing::EventType::KeyRelease: return "KeyRelease";
        case windowing::EventType::Text: return "Text";
        case windowing::EventType::PointerIn: return "PointerIn";
        case windowing::EventType::PointerOut: return "PointerOut";
        case windowing::EventType::ButtonPress: return "ButtonPress";
        case windowing::EventType::ButtonRelease: return "ButtonRelease";
        case windowing::EventType::Motion: return "Motion";
        case windowing::EventType::Scroll: return "Scroll";
        case windowing::EventType::Client: return "Client";
        case windowing::EventType::Timer: return "Timer";
        case windowing::EventType::LoopEnter: return "LoopEnter";
        case windowing::EventType::LoopLeave: return "LoopLeave";
        case windowing::EventType::DataOffer: return "DataOffer";
        case windowing::EventType::Data: return "Data";
    }
    return "";
}

static bool ClapGuiIsApiSupported(clap_plugin_t const* plugin, char const* api, bool is_floating) {
    ZoneScoped;
    if (PanicOccurred()) return false;

    try {
        constexpr String k_func = "gui.is_api_supported";

        auto& floe = *({
            auto f = ExtractFloe(plugin);
            if (!Check(f, k_func, "plugin ptr is invalid")) return false;
            f;
        });
        ScopedLogInstance const log_instance {floe.index};

        if (!Check(api, k_func, "api is null")) return false;
        LogClapFunction(ClapFunctionType::Any, k_func, "api: {}, is_floating: {}", api, is_floating);

        if (is_floating) return false;
        if (NullTermStringsEqual(k_floe_offscreen_gui_api, api)) return OffscreenSupported();
        return NullTermStringsEqual(k_supported_gui_api, api);
    } catch (PanicException) {
        return false;
    }
}

static bool ClapGuiGetPrefferedApi(clap_plugin_t const* plugin, char const** api, bool* is_floating) {
    ZoneScoped;
    if (PanicOccurred()) return false;

    try {
        constexpr String k_func = "gui.get_preferred_api";

        auto& floe = *({
            auto f = ExtractFloe(plugin);
            if (!Check(f, k_func, "plugin ptr is invalid")) return false;
            f;
        });
        ScopedLogInstance const log_instance {floe.index};
        LogClapFunction(ClapFunctionType::Any, k_func);

        if (is_floating) *is_floating = false;
        if (api) *api = k_supported_gui_api;
        return true;
    } catch (PanicException) {
        return false;
    }
}

static bool ClapGuiCreate(clap_plugin_t const* plugin, char const* api, bool is_floating) {
    ZoneScoped;
    if (PanicOccurred()) return false;

    try {
        constexpr String k_func = "gui.create";
        if (!Check(api, k_func, "api is null")) return false;

        auto& floe = *({
            auto f = ExtractFloe(plugin);
            if (!Check(f, k_func, "plugin ptr is invalid")) return false;
            f;
        });
        ScopedLogInstance const log_instance {floe.index};

        bool const offscreen = NullTermStringsEqual(k_floe_offscreen_gui_api, api) && OffscreenSupported();
        if (!Check(floe,
                   (NullTermStringsEqual(k_supported_gui_api, api) || offscreen) && !is_floating,
                   k_func,
                   "unsupported api"))
            return false;
        if (!Check(floe, IsMainThread(floe.host) != IsThreadResult::No, k_func, "not main thread"))
            return false;
        if (!Check(floe, EnterLogicalMainThread(), k_func, "multiple main threads")) return false;
        DEFER { LeaveLogicalMainThread(); };
        if (!Check(floe, floe.initialised, k_func, "not initialised")) return false;

        LogClapFunction(ClapFunctionType::NonRecurring, k_func, "api: {}, is_floating: {}", api, is_floating);

        if (floe.app_window) return true;

        floe.app_window.Emplace(floe.host, floe.index, g_shared_engine_systems->prefs);
        floe.gui_opened = true;
        return ReportIfError(offscreen ? InitOffscreen(*floe.app_window) : Init(*floe.app_window),
                             "CreateView");
    } catch (PanicException) {
        return false;
    }
}

static void ClapGuiDestroy(clap_plugin const* plugin) {
    ZoneScoped;
    if (PanicOccurred()) return;

    try {
        constexpr String k_func = "gui.destroy";

        auto& floe = *({
            auto f = ExtractFloe(plugin);
            if (!Check(f, k_func, "plugin ptr is invalid")) return;
            f;
        });
        ScopedLogInstance const log_instance {floe.index};

        if (!Check(floe, IsMainThread(floe.host) != IsThreadResult::No, k_func, "not main thread")) return;

        LogClapFunction(ClapFunctionType::NonRecurring, k_func);

        if (!Check(floe, EnterLogicalMainThread(), k_func, "multiple main threads")) return;
        DEFER { LeaveLogicalMainThread(); };

        if (!floe.app_window) return;

        Deinit(*floe.app_window);
        floe.app_window.Clear();
    } catch (PanicException) {
        return;
    }
}

static bool ClapGuiSetScale(clap_plugin_t const* plugin, f64 scale) {
    ZoneScoped;
    if (PanicOccurred()) return false;

    try {
        constexpr String k_func = "gui.set_scale";
        auto& floe = *({
            auto f = ExtractFloe(plugin);
            if (!Check(f, k_func, "plugin ptr is invalid")) return false;
            f;
        });
        ScopedLogInstance const log_instance {floe.index};
        LogClapFunction(ClapFunctionType::NonRecurring, k_func, "scale: {}", scale);

        if (!Check(floe, IsMainThread(floe.host) != IsThreadResult::No, k_func, "not main thread"))
            return false;
        if (!Check(floe, EnterLogicalMainThread(), k_func, "multiple main threads")) return false;
        DEFER { LeaveLogicalMainThread(); };
        if (!floe.app_window) return false;

        // We don't use the host's value: we read the scale factor from the OS, which we can do the same
        // way in every host and plugin format. The call is still a good moment to check it.
        SyncSizeWithScaleFactor(*floe.app_window);
        return false;
    } catch (PanicException) {
    }

    return false;
}

static bool ClapGuiGetSize(clap_plugin_t const* plugin, u32* width, u32* height) {
    ZoneScoped;
    if (PanicOccurred()) return false;

    try {
        constexpr String k_func = "gui.get_size";

        auto& floe = *({
            auto f = ExtractFloe(plugin);
            if (!Check(f, k_func, "plugin ptr is invalid")) return false;
            f;
        });
        ScopedLogInstance const log_instance {floe.index};

        if (!Check(floe, width || height, k_func, "width and height both null")) return false;
        if (!Check(floe, IsMainThread(floe.host) != IsThreadResult::No, k_func, "not main thread"))
            return false;
        if (!Check(floe, EnterLogicalMainThread(), k_func, "multiple main threads")) return false;
        DEFER { LeaveLogicalMainThread(); };
        if (!Check(floe, floe.app_window.HasValue(), k_func, "no gui created")) return false;

        LogClapFunction(ClapFunctionType::Any, k_func);

        auto const clap_size = GetClapSize(*floe.app_window);

        if (width) *width = clap_size.width;
        if (height) *height = clap_size.height;
        return true;
    } catch (PanicException) {
        return false;
    }
}

static bool ClapGuiCanResize(clap_plugin_t const* plugin) {
    ZoneScoped;
    if (PanicOccurred()) return false;

    try {
        constexpr String k_func = "gui.can_resize";
        auto& floe = *({
            auto f = ExtractFloe(plugin);
            if (!Check(f, k_func, "plugin ptr is invalid")) return false;
            f;
        });
        ScopedLogInstance const log_instance {floe.index};
        LogClapFunction(ClapFunctionType::Any, k_func);

        // Should be main-thread but we don't care if it's not.

        return true;
    } catch (PanicException) {
    }

    return false;
}

static bool ClapGuiGetResizeHints(clap_plugin_t const* plugin, clap_gui_resize_hints_t* hints) {
    ZoneScoped;
    if (PanicOccurred()) return false;

    try {
        constexpr String k_func = "gui.get_resize_hints";

        auto& floe = *({
            auto f = ExtractFloe(plugin);
            if (!Check(f, k_func, "plugin ptr is invalid")) return false;
            f;
        });
        ScopedLogInstance const log_instance {floe.index};

        if (!Check(floe, hints, k_func, "hints is null")) return false;
        if (!Check(floe, IsMainThread(floe.host) != IsThreadResult::No, k_func, "not main thread"))
            return false;

        if (!Check(floe, EnterLogicalMainThread(), k_func, "multiple main threads")) return false;
        DEFER { LeaveLogicalMainThread(); };

        LogClapFunction(ClapFunctionType::Any, k_func);

        hints->can_resize_vertically = true;
        hints->can_resize_horizontally = true;
        hints->preserve_aspect_ratio = true;
        hints->aspect_ratio_width = k_gui_aspect_ratio.width;
        hints->aspect_ratio_height = k_gui_aspect_ratio.height;
        return true;
    } catch (PanicException) {
        return false;
    }
}

static bool HostFixedWindowSize(FloePluginInstance const& floe) {
    auto const floe_host =
        (FloeClapExtensionHost const*)floe.host.get_extension(&floe.host, k_floe_clap_extension_id);
    return floe_host && floe_host->fixed_window_size;
}

static Optional<UiSize>
GetUsableSizeWithinClapDimensions(AppWindow& app_window, u32 clap_width, u32 clap_height) {
    auto const usable_size = UsableClapSizeInside({clap_width, clap_height}, ScaleOfWindow(app_window));
    if (!usable_size) return k_nullopt;
    return ClampWindowSizeToScreen(*usable_size, ScreenSizeForWindow(app_window));
}

// If the plugin GUI is resizable, then the plugin will calculate the closest usable size which fits in the
// given size. This method does not change the size.
//
// Returns true if the plugin could adjust the given size.
static bool ClapGuiAdjustSize(clap_plugin_t const* plugin, u32* clap_width, u32* clap_height) {
    ZoneScoped;
    if (PanicOccurred()) return false;

    try {
        constexpr String k_func = "gui.adjust_size";
        if (!Check(clap_width && clap_height, k_func, "width or height is null")) return false;

        auto& floe = *({
            auto f = ExtractFloe(plugin);
            if (!Check(f, k_func, "plugin ptr is invalid")) return false;
            f;
        });
        ScopedLogInstance const log_instance {floe.index};

        if (!Check(floe, IsMainThread(floe.host) != IsThreadResult::No, k_func, "not main thread"))
            return false;

        if (!Check(floe, EnterLogicalMainThread(), k_func, "multiple main threads")) return false;
        DEFER { LeaveLogicalMainThread(); };

        LogClapFunction(ClapFunctionType::NonRecurring, k_func, "{} x {}", *clap_width, *clap_height);

        if (!floe.app_window || !floe.app_window->view) {
            // We've been called before we have the ability to check our scaling factor, we can still give a
            // reasonable result by getting the nearest aspect ratio size.

            auto const aspect_ratio_conformed_size =
                NearestAspectRatioSizeInsideSize32({*clap_width, *clap_height}, k_gui_aspect_ratio);

            if (!aspect_ratio_conformed_size) return false;

            *clap_width = aspect_ratio_conformed_size->width;
            *clap_height = aspect_ratio_conformed_size->height;
            return true;
        } else if (auto const size =
                       GetUsableSizeWithinClapDimensions(*floe.app_window, *clap_width, *clap_height)) {
            *clap_width = size->width;
            *clap_height = size->height;
            return true;
        }
    } catch (PanicException) {
    }

    return false;
}

static bool ClapGuiSetSize(clap_plugin_t const* plugin, u32 clap_width, u32 clap_height) {
    ZoneScoped;
    if (PanicOccurred()) return false;

    try {
        constexpr String k_func = "gui.set_size";

        auto& floe = *({
            auto f = ExtractFloe(plugin);
            if (!Check(f, k_func, "plugin ptr is invalid")) return false;
            f;
        });
        ScopedLogInstance const log_instance {floe.index};

        if (!Check(floe, IsMainThread(floe.host) != IsThreadResult::No, k_func, "not main thread"))
            return false;
        if (!Check(floe, EnterLogicalMainThread(), k_func, "multiple main threads")) return false;
        DEFER { LeaveLogicalMainThread(); };

        if (!Check(floe, floe.app_window.HasValue(), k_func, "no gui created")) return false;

        LogClapFunction(ClapFunctionType::NonRecurring, k_func, "{} x {}", clap_width, clap_height);

        // We try to handle some non-CLAP-compliant hosts here that give us sizes that are not in our aspect
        // ratio.
        auto const size = UsableClapSizeInside({clap_width, clap_height}, ScaleOfWindow(*floe.app_window));
        if (!size) return false;

        if (size->width != clap_width || size->height != clap_height)
            LogWarning(ModuleName::Gui,
                       "invalid size given: {} x {}, we have adjusted to {} x {}",
                       clap_width,
                       clap_height,
                       size->width,
                       size->height);

        return SetClapSize(*floe.app_window, *size);
    } catch (PanicException) {
        return false;
    }
}

static bool ClapGuiShow(clap_plugin_t const* plugin) {
    ZoneScoped;
    if (PanicOccurred()) return false;

    try {
        constexpr String k_func = "gui.show";

        auto& floe = *({
            auto f = ExtractFloe(plugin);
            if (!Check(f, k_func, "plugin ptr is invalid")) return false;
            f;
        });
        ScopedLogInstance const log_instance {floe.index};

        if (!Check(floe, IsMainThread(floe.host) != IsThreadResult::No, k_func, "not main thread"))
            return false;

        if (!Check(floe, EnterLogicalMainThread(), k_func, "multiple main threads")) return false;
        DEFER { LeaveLogicalMainThread(); };

        if (!Check(floe, floe.app_window.HasValue(), k_func, "no gui created")) return false;

        LogClapFunction(ClapFunctionType::NonRecurring, k_func);

        // It may be possible that the size is invalid, we check that here to be sure.
        if (floe.app_window->offscreen || HostFixedWindowSize(floe)) {
            // There's no screen or host window to fit, or the host has deliberately chosen the size.
        } else if (auto const size = GetClapSize(*floe.app_window);
                   !IsUsableClapSize(size, ScaleOfWindow(*floe.app_window))) {
            auto const new_size = DefaultClapSize(*floe.app_window);
            SetClapSize(*floe.app_window, new_size);

            // We also try to let the host know about the new size.
            RequestClapSizeFromHost(*floe.app_window, new_size);
        } else if (auto const clamped_size =
                       ClampWindowSizeToScreen(size, ScreenSizeForWindow(*floe.app_window));
                   clamped_size != size) {
            // Our earlier size negotiation with the host may have used the wrong monitor - only now that
            // we're parented can we reliably know the screen. Shrink if we'd overflow it.
            SetClapSize(*floe.app_window, clamped_size);
            RequestClapSizeFromHost(*floe.app_window, clamped_size);
        }

        bool const result = ReportIfError(SetVisible(*floe.app_window, true, *floe.engine), "SetVisible");
        if (result) {
            static bool shown_graphics_info = false;
            if (!shown_graphics_info && floe.app_window->renderer) {
                shown_graphics_info = true;
                LogInfo(ModuleName::Gui, "\n{}", floe.app_window->renderer->graphics_device_info.Items());
            }
        }
        return result;
    } catch (PanicException) {
        return false;
    }
}

static bool ClapGuiSetParent(clap_plugin_t const* plugin, clap_window_t const* window) {
    ZoneScoped;
    if (PanicOccurred()) return false;

    try {
        constexpr String k_func = "gui.set_parent";

        auto& floe = *({
            auto f = ExtractFloe(plugin);
            if (!Check(f, k_func, "plugin ptr is invalid")) return false;
            f;
        });
        ScopedLogInstance const log_instance {floe.index};

        if (!Check(floe, window, k_func, "window is null")) return false;
        if (!Check(floe, window->ptr, k_func, "window ptr is null")) return false;
        if (!Check(floe, IsMainThread(floe.host) != IsThreadResult::No, k_func, "not main thread"))
            return false;
        if (!Check(floe, EnterLogicalMainThread(), k_func, "multiple main threads")) return false;
        DEFER { LeaveLogicalMainThread(); };
        if (!Check(floe, floe.app_window.HasValue(), k_func, "no gui created")) return false;
        if (!Check(floe, !floe.app_window->offscreen, k_func, "offscreen gui has no parent")) return false;

        LogClapFunction(ClapFunctionType::NonRecurring, k_func);

        auto const result = ReportIfError(SetParent(*floe.app_window, *window), "SetParent");

        ClapGuiShow(plugin); // Bitwig never calls show() so we do it here.

        return result;
    } catch (PanicException) {
        return false;
    }
}

static bool ClapGuiSetTransient(clap_plugin_t const* plugin, clap_window_t const*) {
    ZoneScoped;
    if (PanicOccurred()) return false;

    try {
        constexpr String k_func = "gui.set_transient";

        auto& floe = *({
            auto f = ExtractFloe(plugin);
            if (!Check(f, k_func, "plugin ptr is invalid")) return false;
            f;
        });
        ScopedLogInstance const log_instance {floe.index};
        LogClapFunction(ClapFunctionType::Any, k_func);

        return false; // we don't support floating windows
    } catch (PanicException) {
    }

    return false;
}

static void ClapGuiSuggestTitle(clap_plugin_t const* plugin, char const*) {
    ZoneScoped;
    if (PanicOccurred()) return;

    try {
        constexpr String k_func = "gui.set_transient";

        auto& floe = *({
            auto f = ExtractFloe(plugin);
            if (!Check(f, k_func, "plugin ptr is invalid")) return;
            f;
        });
        ScopedLogInstance const log_instance {floe.index};
        LogClapFunction(ClapFunctionType::Any, k_func);

        // we don't support floating windows

    } catch (PanicException) {
    }
}

static bool ClapGuiHide(clap_plugin_t const* plugin) {
    ZoneScoped;
    if (PanicOccurred()) return false;

    try {
        constexpr String k_func = "gui.hide";

        auto& floe = *({
            auto f = ExtractFloe(plugin);
            if (!Check(f, k_func, "plugin ptr is invalid")) return false;
            f;
        });
        ScopedLogInstance const log_instance {floe.index};

        if (!Check(floe, IsMainThread(floe.host) != IsThreadResult::No, k_func, "not main thread"))
            return false;
        if (!Check(floe, EnterLogicalMainThread(), k_func, "multiple main threads")) return false;
        DEFER { LeaveLogicalMainThread(); };
        if (!Check(floe, floe.app_window.HasValue(), k_func, "no gui created")) return false;

        LogClapFunction(ClapFunctionType::NonRecurring, k_func);

        return ReportIfError(SetVisible(*floe.app_window, false, *floe.engine), "SetVisible");
    } catch (PanicException) {
        return false;
    }
}

// Size (width, height) is in pixels; the corresponding windowing system extension is
// responsible for defining if it is physical pixels or logical pixels.
static clap_plugin_gui const floe_gui {
    .is_api_supported = ClapGuiIsApiSupported,
    .get_preferred_api = ClapGuiGetPrefferedApi,
    .create = ClapGuiCreate,
    .destroy = ClapGuiDestroy,
    .set_scale = ClapGuiSetScale,
    .get_size = ClapGuiGetSize,
    .can_resize = ClapGuiCanResize,
    .get_resize_hints = ClapGuiGetResizeHints,
    .adjust_size = ClapGuiAdjustSize,
    .set_size = ClapGuiSetSize,
    .set_parent = ClapGuiSetParent,
    .set_transient = ClapGuiSetTransient,
    .suggest_title = ClapGuiSuggestTitle,
    .show = ClapGuiShow,
    .hide = ClapGuiHide,
};

[[nodiscard]] static bool CheckInputEvents(clap_input_events const* in) {
    if constexpr (!RUNTIME_SAFETY_CHECKS_ON) return true;

    for (auto const event_index : Range(in->size(in))) {
        auto e = in->get(in, event_index);
        if (!e) return false;
        if (e->space_id != CLAP_CORE_EVENT_SPACE_ID) continue;
        if (e->type == CLAP_EVENT_PARAM_VALUE) {
            auto& value = *CheckedPointerCast<clap_event_param_value const*>(e);
            auto const opt_index = ParamIdToIndex(value.param_id);
            if (!opt_index) return false;
            auto const param_desc = k_param_descriptors[(usize)*opt_index];
            if (__builtin_isnan(value.value) || value.value < (f64)param_desc.linear_range.min ||
                value.value > (f64)param_desc.linear_range.max)
                return false;
        }
    }
    return true;
}

static u32 ClapParamsCount(clap_plugin_t const*) {
    ZoneScoped;
    return (u32)k_num_parameters;
}

static bool ClapParamsGetInfo(clap_plugin_t const* plugin, u32 param_index, clap_param_info_t* param_info) {
    ZoneScoped;
    if (PanicOccurred()) return false;

    try {
        constexpr String k_func = "params.get_info";

        auto& floe = *({
            auto f = ExtractFloe(plugin);
            if (!Check(f, k_func, "plugin ptr is invalid")) return false;
            f;
        });
        ScopedLogInstance const log_instance {floe.index};

        if (!Check(floe, param_info, k_func, "param_info is null")) return false;
        if (!Check(floe, param_index < k_num_parameters, k_func, "param_index out of range")) return false;

        LogClapFunction(ClapFunctionType::Any, k_func, "index: {}", param_index);

        // This callback should be main-thread only, but we don't care since we don't use any shared state.

        auto const& desc = k_param_descriptors[param_index];
        param_info->id = ParamIndexToId((ParamIndex)param_index);
        param_info->default_value = (f64)desc.default_linear_value;
        param_info->max_value = (f64)desc.linear_range.max;
        param_info->min_value = (f64)desc.linear_range.min;

        auto const abbreviated_names = ({
            bool a = false;
            // It's simple for us to check for correct thread & init conditions, so we do - just in case
            // there's any misbehaving hosts.
            if (IsMainThread(floe.host) != IsThreadResult::No) {
                if (EnterLogicalMainThread()) {
                    if (g_shared_engine_systems) {
                        a = prefs::GetBool(g_shared_engine_systems->prefs,
                                           AbbreviatedParamNamesPreferenceDescriptor());
                    }
                    LeaveLogicalMainThread();
                }
            }
            a;
        });

        // CLAP hosts do not show the module as well as the name - despite this being part of the spec. We
        // have no option but to also put the module in the name.
        auto const name = MutableString {param_info->name, CLAP_NAME_SIZE};
        if (auto const module_string =
                desc.ModuleString(name, abbreviated_names ? ""_s : " ", abbreviated_names);
            (module_string.size + 1 + desc.name.size + 1 <= CLAP_NAME_SIZE)) {
            // Fill module + name.
            auto pos = module_string.size;
            if (pos) WriteAdvance(pos, name, ' ');
            WriteAdvance(pos, name, desc.name);
            WriteAdvance(pos, name, '\0');

            ASSERT(pos <= CLAP_NAME_SIZE);
        } else {
            // Too large, just fill the name.
            CopyStringIntoBufferWithNullTerm(param_info->name, desc.name);
        }

        auto const module_string = desc.ModuleString(Span<char> {param_info->module, CLAP_PATH_SIZE - 1});
        param_info->module[module_string.size] = '\0';
        param_info->cookie = nullptr;
        param_info->flags = 0;
        if (!desc.flags.not_automatable) param_info->flags |= CLAP_PARAM_IS_AUTOMATABLE;
        if (desc.value_type == ParamValueType::Menu || desc.value_type == ParamValueType::Bool ||
            desc.value_type == ParamValueType::Int)
            param_info->flags |= CLAP_PARAM_IS_STEPPED;
        if (desc.value_type == ParamValueType::Menu) param_info->flags |= CLAP_PARAM_IS_ENUM;

        return true;
    } catch (PanicException) {
        return false;
    }
}

static bool ClapParamsGetValue(clap_plugin_t const* plugin, clap_id param_id, f64* out_value) {
    ZoneScoped;
    if (PanicOccurred()) return false;

    try {
        constexpr String k_func = "params.get_value";

        auto& floe = *({
            auto f = ExtractFloe(plugin);
            if (!Check(f, k_func, "plugin ptr is invalid")) return false;
            f;
        });
        ScopedLogInstance const log_instance {floe.index};

        auto const opt_index = ParamIdToIndex(param_id);
        if (!opt_index) return false;

        if (!Check(floe, out_value, k_func, "out_value is null")) return false;
        if (!Check(floe, IsMainThread(floe.host) != IsThreadResult::No, k_func, "not main thread"))
            return false;
        if (!Check(floe, EnterLogicalMainThread(), k_func, "multiple main threads")) return false;
        DEFER { LeaveLogicalMainThread(); };

        if (!Check(floe, floe.initialised, k_func, "not initialised")) return false;

        LogClapFunction(ClapFunctionType::Any, k_func, "id: {}", param_id);

        auto const index = (usize)*opt_index;

        if (floe.engine->pending_state_change)
            *out_value = (f64)floe.engine->pinned_snapshot.state.param_values[index];
        else
            *out_value = (f64)floe.engine->processor.main_params.values[index];

        ASSERT(*out_value >= (f64)k_param_descriptors[index].linear_range.min);
        ASSERT(*out_value <= (f64)k_param_descriptors[index].linear_range.max);

        return true;
    } catch (PanicException) {
        return false;
    }
}

static bool ClapParamsValueToText(clap_plugin_t const* plugin,
                                  clap_id param_id,
                                  f64 value,
                                  char* out_buffer,
                                  u32 out_buffer_capacity) {
    ZoneScoped;
    if (PanicOccurred()) return false;

    try {
        constexpr String k_func = "params.value_to_text";

        auto& floe = *({
            auto f = ExtractFloe(plugin);
            if (!Check(f, k_func, "plugin ptr is invalid")) return false;
            f;
        });
        ScopedLogInstance const log_instance {floe.index};
        LogClapFunction(ClapFunctionType::Any, k_func, "id: {}, value: {}", param_id, value);

        if (out_buffer_capacity == 0) return false;
        auto const opt_index = ParamIdToIndex(param_id);
        if (!opt_index) return false;
        if (!Check(floe, out_buffer, k_func, "out_buffer is null")) return false;

        auto const index = (usize)*opt_index;
        auto const& desc = k_param_descriptors[index];
        if (!desc.linear_range.Contains((f32)value)) return false;

        Array<char, k_max_param_value_string_size> buffer;
        auto const str = desc.LinearValueToString(
            buffer,
            (f32)value,
            {.show_cutoff_in_semitones = g_show_cutoff_in_semitones.Load(LoadMemoryOrder::Relaxed)});

        if (out_buffer_capacity < (str.size + 1)) return false;
        CopyMemory(out_buffer, str.data, str.size);
        out_buffer[str.size] = '\0';
        return true;
    } catch (PanicException) {
        return false;
    }
}

static bool ClapParamsTextToValue(clap_plugin_t const* plugin,
                                  clap_id param_id,
                                  char const* param_value_text,
                                  f64* out_value) {
    ZoneScoped;
    if (PanicOccurred()) return false;

    try {
        constexpr String k_func = "params.text_to_value";

        auto& floe = *({
            auto f = ExtractFloe(plugin);
            if (!Check(f, k_func, "plugin ptr is invalid")) return false;
            f;
        });
        ScopedLogInstance const log_instance {floe.index};
        LogClapFunction(ClapFunctionType::Any, k_func, "id: {}", param_id);

        auto const opt_index = ParamIdToIndex(param_id);
        if (!opt_index) return false;
        auto const index = (usize)*opt_index;

        if (!Check(floe, param_value_text, k_func, "param_value_text is null")) return false;
        if (auto v = k_param_descriptors[index].StringToLinearValue(
                FromNullTerminated(param_value_text),
                g_show_cutoff_in_semitones.Load(LoadMemoryOrder::Relaxed))) {
            if (!Check(floe, out_value, k_func, "out_value is null")) return false;
            *out_value = (f64)*v;
            ASSERT(*out_value >= (f64)k_param_descriptors[index].linear_range.min);
            ASSERT(*out_value <= (f64)k_param_descriptors[index].linear_range.max);
            return true;
        }
        return false;
    } catch (PanicException) {
        return false;
    }
}

// [active ? audio-thread : main-thread]
static void
ClapParamsFlush(clap_plugin_t const* plugin, clap_input_events_t const* in, clap_output_events_t const* out) {
    ZoneScoped;
    if (PanicOccurred()) return;

    try {
        constexpr String k_func = "params.flush";
        if (!plugin) return;

        auto& floe = *({
            auto f = ExtractFloe(plugin);
            if (!Check(f, k_func, "plugin ptr is invalid")) return;
            f;
        });
        ScopedLogInstance const log_instance {floe.index};

        if (!in) return;
        if (!out) return;
        if (!floe.initialised) return;

        if (floe.active && IsAudioThread(floe.host) == IsThreadResult::No)
            return;
        else if (!floe.active && IsMainThread(floe.host) == IsThreadResult::No)
            return;

        if (!floe.active)
            if (!Check(floe, EnterLogicalMainThread(), k_func, "multiple main threads")) return;
        DEFER {
            if (!floe.active) LeaveLogicalMainThread();
        };

        if (!floe.active) LogClapFunction(ClapFunctionType::Any, k_func, "num in: {}", in->size(in));

        if (!CheckInputEvents(in)) return;

        FlushParameterEvents(floe.engine->processor, *in, *out);
    } catch (PanicException) {
    }
}

static clap_plugin_params const floe_params {
    .count = ClapParamsCount,
    .get_info = ClapParamsGetInfo,
    .get_value = ClapParamsGetValue,
    .value_to_text = ClapParamsValueToText,
    .text_to_value = ClapParamsTextToValue,
    .flush = ClapParamsFlush,
};

static bool ClapAuv2GetParamOrder(clap_plugin_t const*, usize* order, usize param_count) {
    if (param_count != k_num_parameters) return false;
    for (auto const i : Range(param_count))
        order[i] = i;
    Sort(order, param_count, [](usize a, usize b) {
        auto const& a_desc = k_param_descriptors[a];
        auto const& b_desc = k_param_descriptors[b];
        if (a_desc.added_in_generation != b_desc.added_in_generation)
            return a_desc.added_in_generation < b_desc.added_in_generation;
        return a_desc.id < b_desc.id;
    });
    return true;
}

static clap_plugin_auv2_param_ordering_t const floe_auv2_param_ordering {
    .get_param_order = ClapAuv2GetParamOrder,
};

static constexpr clap_id k_input_port_id = 1;
static constexpr clap_id k_output_port_id = 2;

static u32 ClapAudioPortsCount(clap_plugin_t const* plugin, [[maybe_unused]] bool is_input) {
    ZoneScoped;
    if (PanicOccurred()) return 0;

    try {
        constexpr String k_func = "audio_ports.count";
        auto& floe = *({
            auto f = ExtractFloe(plugin);
            if (!Check(f, k_func, "plugin ptr is invalid")) return 0;
            f;
        });
        ScopedLogInstance const log_instance {floe.index};
        LogClapFunction(ClapFunctionType::Any, k_func, "is_input: {}", is_input);

        return 1;
    } catch (PanicException) {
        return 0;
    }

    return 1;
}

static bool
ClapAudioPortsGet(clap_plugin_t const* plugin, u32 index, bool is_input, clap_audio_port_info_t* info) {
    ZoneScoped;
    if (PanicOccurred()) return 0;

    try {
        constexpr String k_func = "audio_ports.get";
        auto& floe = *({
            auto f = ExtractFloe(plugin);
            if (!Check(f, k_func, "plugin ptr is invalid")) return false;
            f;
        });
        ScopedLogInstance const log_instance {floe.index};
        if (!Check(floe, index == 0, k_func, "index out of range")) return false;
        if (!Check(floe, info, k_func, "info is null")) return false;

        LogClapFunction(ClapFunctionType::Any, "audio_ports.get", "index: {}, is_input: {}", index, is_input);

        if (is_input) {
            info->id = k_input_port_id;
            CopyStringIntoBufferWithNullTerm(info->name, "Main In");
            info->flags = CLAP_AUDIO_PORT_IS_MAIN;
            info->channel_count = 2;
            info->port_type = CLAP_PORT_STEREO;
            info->in_place_pair = CLAP_INVALID_ID;
        } else {
            info->id = k_output_port_id;
            CopyStringIntoBufferWithNullTerm(info->name, "Main Out");
            info->flags = CLAP_AUDIO_PORT_IS_MAIN;
            info->channel_count = 2;
            info->port_type = CLAP_PORT_STEREO;
            info->in_place_pair = CLAP_INVALID_ID;
        }
        return true;
    } catch (PanicException) {
        return false;
    }
}

static clap_plugin_audio_ports const floe_audio_ports {
    .count = ClapAudioPortsCount,
    .get = ClapAudioPortsGet,
};

static constexpr clap_id k_main_note_port_id = 1; // never change this

static u32 ClapNotePortsCount(clap_plugin_t const* plugin, bool is_input) {
    ZoneScoped;
    if (PanicOccurred()) return 0;

    try {
        constexpr String k_func = "note_ports.count";
        auto& floe = *({
            auto f = ExtractFloe(plugin);
            if (!Check(f, k_func, "plugin ptr is invalid")) return false;
            f;
        });
        ScopedLogInstance const log_instance {floe.index};
        LogClapFunction(ClapFunctionType::Any, k_func, "is_input: {}", is_input);

        return is_input ? 1 : 0;
    } catch (PanicException) {
        return 0;
    }

    return 0;
}

static bool
ClapNotePortsGet(clap_plugin_t const* plugin, u32 index, bool is_input, clap_note_port_info_t* info) {
    ZoneScoped;
    if (PanicOccurred()) return 0;

    try {
        constexpr String k_func = "note_ports.get";
        auto& floe = *({
            auto f = ExtractFloe(plugin);
            if (!Check(f, k_func, "plugin ptr is invalid")) return false;
            f;
        });
        ScopedLogInstance const log_instance {floe.index};

        if (!Check(floe, index == 0, k_func, "index out of range")) return false;
        if (!Check(floe, info, k_func, "info is null")) return false;
        if (!Check(floe, is_input, k_func, "output ports not supported")) return false;

        LogClapFunction(ClapFunctionType::Any, k_func);

        info->id = k_main_note_port_id;
        info->supported_dialects =
            CLAP_NOTE_DIALECT_CLAP | CLAP_NOTE_DIALECT_MIDI | CLAP_NOTE_DIALECT_MIDI_MPE;
        info->preferred_dialect = CLAP_NOTE_DIALECT_MIDI;
        CopyStringIntoBufferWithNullTerm(info->name, "Notes In");
        return true;
    } catch (PanicException) {
        return false;
    }
}

// The note ports scan has to be done while the plugin is deactivated.
static clap_plugin_note_ports const floe_note_ports {
    .count = ClapNotePortsCount,
    .get = ClapNotePortsGet,
};

static void ClapThreadPoolExec(clap_plugin_t const* plugin, u32 task_index) {
    ZoneScoped;
    if (PanicOccurred()) return;

    try {
        auto& floe = *({
            auto f = ExtractFloe(plugin);
            if (!Check(f, "thread_pool.exec", "plugin ptr is invalid")) return;
            f;
        });
        ScopedLogInstance const log_instance {floe.index};

        OnThreadPoolExec(floe.engine->processor, task_index);
    } catch (PanicException) {
    }
}

static clap_plugin_thread_pool const floe_thread_pool {
    .exec = ClapThreadPoolExec,
};

static void ClapTimerSupportOnTimer(clap_plugin_t const* plugin, clap_id timer_id) {
    ZoneScoped;
    if (PanicOccurred()) return;

    try {
        constexpr String k_func = "timer_support.on_timer";

        auto& floe = *({
            auto f = ExtractFloe(plugin);
            if (!Check(f, k_func, "plugin ptr is invalid")) return;
            f;
        });
        ScopedLogInstance const log_instance {floe.index};

        if (!Check(floe, IsMainThread(floe.host) != IsThreadResult::No, k_func, "not main thread")) return;
        if (!Check(floe, EnterLogicalMainThread(), k_func, "multiple main threads")) return;
        DEFER { LeaveLogicalMainThread(); };

        if (!Check(floe, floe.initialised, k_func, "not initialised")) return;

        LogClapFunction(ClapFunctionType::Any, k_func);

        // We don't care about the timer_id, we just want to poll.
        prefs::PollForExternalChanges(g_shared_engine_systems->prefs);

        if (floe.app_window) OnClapTimer(*floe.app_window, timer_id);
        if (floe.engine) OnTimer(*floe.engine, timer_id);
    } catch (PanicException) {
    }
}

static clap_plugin_timer_support const floe_timer {
    .on_timer = ClapTimerSupportOnTimer,
};

static void ClapFdSupportOnFd(clap_plugin_t const* plugin, int fd, clap_posix_fd_flags_t) {
    ZoneScoped;
    if (PanicOccurred()) return;

    try {
        constexpr String k_func = "posix_fd_support.on_fd";

        auto& floe = *({
            auto f = ExtractFloe(plugin);
            if (!Check(f, k_func, "plugin ptr is invalid")) return;
            f;
        });
        ScopedLogInstance const log_instance {floe.index};

        if (!Check(floe, IsMainThread(floe.host) != IsThreadResult::No, k_func, "not main thread")) return;
        if (!Check(floe, EnterLogicalMainThread(), k_func, "multiple main threads")) return;
        DEFER { LeaveLogicalMainThread(); };
        if (!Check(floe, floe.initialised, k_func, "not initialised")) return;

        LogClapFunction(ClapFunctionType::Any, k_func);

        if (floe.app_window) OnPosixFd(*floe.app_window, fd);
    } catch (PanicException) {
    }
}

static clap_plugin_posix_fd_support const floe_posix_fd {
    .on_fd = ClapFdSupportOnFd,
};

static FloeClapExtension const floe_custom_ext {
    .state_change_is_pending = [](clap_plugin_t const* plugin) -> bool {
        ZoneScoped;
        if (PanicOccurred()) return false;

        try {
            auto& floe = *({
                auto f = ExtractFloe(plugin);
                if (!Check(f, "state_change_is_pending", "plugin ptr is invalid")) return false;
                f;
            });
            ScopedLogInstance const log_instance {floe.index};
            if (!Check(floe,
                       IsMainThread(floe.host) != IsThreadResult::No,
                       "state_change_is_pending",
                       "not main thread"))
                return false;
            if (!Check(floe, EnterLogicalMainThread(), "state_change_is_pending", "multiple main threads"))
                return false;
            DEFER { LeaveLogicalMainThread(); };
            if (!floe.engine) return false;
            return floe.engine->pending_state_change.HasValue() || PresetFileLoadInProgress(*floe.engine);
        } catch (PanicException) {
            return false;
        }
    },
    .save_gui_state = [](clap_plugin_t const* plugin, Writer& writer) -> bool {
        ZoneScoped;
        if (PanicOccurred()) return false;

        try {
            auto& floe = *({
                auto f = ExtractFloe(plugin);
                if (!Check(f, "save_gui_state", "plugin ptr is invalid")) return false;
                f;
            });
            ScopedLogInstance const log_instance {floe.index};
            if (!Check(floe,
                       IsMainThread(floe.host) != IsThreadResult::No,
                       "save_gui_state",
                       "not main thread"))
                return false;
            if (!Check(floe, EnterLogicalMainThread(), "save_gui_state", "multiple main threads"))
                return false;
            DEFER { LeaveLogicalMainThread(); };
            if (!floe.app_window || !floe.app_window->gui) return true;
            return !EncodeGuiState(*floe.app_window->gui, writer).HasError();
        } catch (PanicException) {
            return false;
        }
    },
    .load_gui_state = [](clap_plugin_t const* plugin, String bytes) -> bool {
        ZoneScoped;
        if (PanicOccurred()) return false;

        try {
            auto& floe = *({
                auto f = ExtractFloe(plugin);
                if (!Check(f, "load_gui_state", "plugin ptr is invalid")) return false;
                f;
            });
            ScopedLogInstance const log_instance {floe.index};
            if (!Check(floe,
                       IsMainThread(floe.host) != IsThreadResult::No,
                       "load_gui_state",
                       "not main thread"))
                return false;
            if (!Check(floe, EnterLogicalMainThread(), "load_gui_state", "multiple main threads"))
                return false;
            DEFER { LeaveLogicalMainThread(); };
            if (!floe.app_window || !floe.app_window->gui) return true;
            DecodeGuiState(*floe.app_window->gui, bytes);
            return true;
        } catch (PanicException) {
            return false;
        }
    },
    .request_screenshot = [](clap_plugin_t const* plugin, String id_name, String out_path) -> bool {
        ZoneScoped;
        if (PanicOccurred()) return false;

        try {
            auto& floe = *({
                auto f = ExtractFloe(plugin);
                if (!Check(f, "request_screenshot_region", "plugin ptr is invalid")) return false;
                f;
            });
            ScopedLogInstance const log_instance {floe.index};
            if (!Check(floe,
                       IsMainThread(floe.host) != IsThreadResult::No,
                       "request_screenshot_region",
                       "not main thread"))
                return false;
            if (!Check(floe, EnterLogicalMainThread(), "request_screenshot_region", "multiple main threads"))
                return false;
            DEFER { LeaveLogicalMainThread(); };
            if (!floe.app_window || !floe.app_window->gui) return false;
            auto base = id_name;
            bool full_window = false;
            constexpr String k_full_suffix = ":full"_s;
            if (base.size > k_full_suffix.size && EndsWithCaseInsensitiveAscii(base, k_full_suffix)) {
                base = base.SubSpan(0, base.size - k_full_suffix.size);
                full_window = true;
            }
            auto& frame_state = floe.app_window->frame_state;
            if (!TryAssign(frame_state.requested_screenshot_output_path, out_path)) return false;
            if (!TryAssign(frame_state.requested_screenshot_id_name, base)) return false;
            frame_state.requested_screenshot_full_window = full_window;
            frame_state.requested_screenshot_failed = false;
            return true;
        } catch (PanicException) {
            return false;
        }
    },
    .screenshot_request_pending = [](clap_plugin_t const* plugin) -> bool {
        ZoneScoped;
        if (PanicOccurred()) return false;

        try {
            auto& floe = *({
                auto f = ExtractFloe(plugin);
                if (!Check(f, "screenshot_request_pending", "plugin ptr is invalid")) return false;
                f;
            });
            ScopedLogInstance const log_instance {floe.index};
            if (!Check(floe,
                       IsMainThread(floe.host) != IsThreadResult::No,
                       "screenshot_request_pending",
                       "not main thread"))
                return false;
            if (!Check(floe, EnterLogicalMainThread(), "screenshot_request_pending", "multiple main threads"))
                return false;
            DEFER { LeaveLogicalMainThread(); };
            if (!floe.app_window || !floe.app_window->gui) return false;
            return floe.app_window->frame_state.requested_screenshot_id_name.size != 0;
        } catch (PanicException) {
            return false;
        }
    },
    .screenshot_request_failed = [](clap_plugin_t const* plugin) -> bool {
        ZoneScoped;
        if (PanicOccurred()) return false;

        try {
            auto& floe = *({
                auto f = ExtractFloe(plugin);
                if (!Check(f, "screenshot_request_failed", "plugin ptr is invalid")) return false;
                f;
            });
            ScopedLogInstance const log_instance {floe.index};
            if (!Check(floe,
                       IsMainThread(floe.host) != IsThreadResult::No,
                       "screenshot_request_failed",
                       "not main thread"))
                return false;
            if (!Check(floe, EnterLogicalMainThread(), "screenshot_request_failed", "multiple main threads"))
                return false;
            DEFER { LeaveLogicalMainThread(); };
            if (!floe.app_window || !floe.app_window->gui) return false;
            return floe.app_window->frame_state.requested_screenshot_failed;
        } catch (PanicException) {
            return false;
        }
    },
    .load_preset_file = [](clap_plugin_t const* plugin, String path) -> bool {
        ZoneScoped;
        if (PanicOccurred()) return false;

        try {
            auto& floe = *({
                auto f = ExtractFloe(plugin);
                if (!Check(f, "load_preset_file", "plugin ptr is invalid")) return false;
                f;
            });
            ScopedLogInstance const log_instance {floe.index};
            if (!Check(floe,
                       IsMainThread(floe.host) != IsThreadResult::No,
                       "load_preset_file",
                       "not main thread"))
                return false;
            if (!Check(floe, EnterLogicalMainThread(), "load_preset_file", "multiple main threads"))
                return false;
            DEFER { LeaveLogicalMainThread(); };
            if (!floe.engine) return false;

            ArenaStartingFixed<2000> path_arena {PageAllocator::Instance()};
            path = TRY_OR(AbsolutePath(path_arena, path), {
                ReportError(ErrorLevel::Error, SourceLocationHash(), "preset path could not be resolved");
                return false;
            });
            LoadPresetFromFile(*floe.engine, path);
            return true;
        } catch (PanicException) {
            return false;
        }
    },
    .set_ui_dump_path = [](clap_plugin_t const* plugin, String out_path) -> bool {
        ZoneScoped;
        if (PanicOccurred()) return false;

        try {
            auto& floe = *({
                auto f = ExtractFloe(plugin);
                if (!Check(f, "set_ui_dump_path", "plugin ptr is invalid")) return false;
                f;
            });
            ScopedLogInstance const log_instance {floe.index};
            if (!Check(floe,
                       IsMainThread(floe.host) != IsThreadResult::No,
                       "set_ui_dump_path",
                       "not main thread"))
                return false;
            if (!Check(floe, EnterLogicalMainThread(), "set_ui_dump_path", "multiple main threads"))
                return false;
            DEFER { LeaveLogicalMainThread(); };
            if (!floe.app_window) return false;
            return TryAssign(floe.app_window->frame_state.ui_dump_output_path, out_path);
        } catch (PanicException) {
            return false;
        }
    },
};

static bool ClapInit(const struct clap_plugin* plugin) {
    ZoneScoped;
    if (PanicOccurred()) return false;

    try {
        constexpr String k_func = "init";

        auto& floe = *({
            auto f = ExtractFloe(plugin);
            if (!Check(f, k_func, "plugin ptr is invalid")) return false;
            f;
        });
        ScopedLogInstance const log_instance {floe.index};
        if (!Check(floe, floe.host.name && floe.host.name[0], k_func, "host name is null")) return false;
        if (!Check(floe, floe.host.version && floe.host.version[0], k_func, "host version is null"))
            return false;

        if (!Check(floe, IsMainThread(floe.host) != IsThreadResult::No, k_func, "not main thread"))
            return false;

        if (!Check(floe, EnterLogicalMainThread(), k_func, "multiple main threads")) return false;
        DEFER { LeaveLogicalMainThread(); };

        LogClapFunction(ClapFunctionType::NonRecurring,
                        k_func,
                        "{} {}, thread ID: {}",
                        floe.host.name,
                        floe.host.version,
                        CurrentThreadId());

        auto const host_name = FromNullTerminated(floe.host.name);
        if (StartsWithSpan(host_name, "clap-validator"_s))
            g_plugin_host.Store(PluginHost::ClapValidator, StoreMemoryOrder::Relaxed);

        // Set by our validator test steps so that a panic fails the test run.
        {
            ArenaStartingFixed<64> env_arena {PageAllocator::Instance()};
            if (GetEnvironmentVariable("FLOE_PANIC_ABORT", env_arena)) SetPanicResponse(PanicResponse::Abort);
        }

        if (floe.initialised) return true;

        if (g_floe_instances_initialised++ == 0) {
            SetThreadName("main", FinalBinaryIsPlugin());

            sentry::SetGlobalTags([&floe](sentry::GlobalTags& tags) {
                sentry::AddGlobalTag(tags, "host_name"_s, FromNullTerminated(floe.host.name));
                sentry::AddGlobalTag(tags, "host_version"_s, FromNullTerminated(floe.host.version));
                if (floe.host.vendor)
                    sentry::AddGlobalTag(tags, "host_vendor"_s, FromNullTerminated(floe.host.vendor));
            });

            g_shared_engine_systems.Emplace();

            g_show_cutoff_in_semitones.Store(ShowCutoffInSemitones(g_shared_engine_systems->prefs),
                                             StoreMemoryOrder::Relaxed);

            LogInfo(ModuleName::Clap,
                    "host: {} {} {}",
                    floe.host.vendor ? FromNullTerminated(floe.host.vendor) : "(no vendor)"_s,
                    floe.host.name,
                    floe.host.version);
        }

        floe.engine.Emplace(floe.host, *g_shared_engine_systems, floe.index);

        // IMPORTANT: engine is initialised first
        g_shared_engine_systems->RegisterFloeInstance(floe.index);

        floe.initialised = true;
        return true;
    } catch (PanicException) {
        return false;
    }
}

static bool ClapActivate(const struct clap_plugin* plugin,
                         double sample_rate,
                         uint32_t min_frames_count,
                         uint32_t max_frames_count) {
    ZoneScoped;
    if (PanicOccurred()) return false;

    try {
        constexpr String k_func = "activate";
        auto& floe = *({
            auto f = ExtractFloe(plugin);
            if (!Check(f, k_func, "plugin ptr is invalid")) return false;
            f;
        });
        ScopedLogInstance const log_instance {floe.index};

        if (!Check(floe, IsMainThread(floe.host) != IsThreadResult::No, k_func, "not main thread"))
            return false;
        if (!Check(floe,
                   sample_rate > 0 && __builtin_isfinite(sample_rate),
                   k_func,
                   "sample rate is invalid"))
            return false;

        if (!Check(floe, EnterLogicalMainThread(), k_func, "multiple main threads")) return false;
        DEFER { LeaveLogicalMainThread(); };
        if (!Check(floe, floe.initialised, k_func, "not initialised")) return false;

        LogClapFunction(ClapFunctionType::NonRecurring,
                        k_func,
                        "sample rate: {.0}, block size: {} to {}",
                        sample_rate,
                        min_frames_count,
                        max_frames_count);

        if (floe.active) return true;

        ScopedFloatingPointEnvironment const fp_environment {{.mask_exceptions = true}};

        // The CLAP spec says neither min nor max can be 0. But we found this can be the case. It's easy
        // enough for us to handle this case so we do.

        // Let's be a little lenient and allow for min/max to be swapped.
        floe.min_block_size = Min(min_frames_count, max_frames_count);
        floe.max_block_size = Max(min_frames_count, max_frames_count);

        if (!Activate(floe.engine->processor,
                      {
                          .sample_rate = sample_rate,
                          .min_block_size = floe.min_block_size,
                          .max_block_size = floe.max_block_size,
                      }))
            return false;
        floe.active = true;
        return true;
    } catch (PanicException) {
        return false;
    }
}

static void ClapDeactivate(const struct clap_plugin* plugin) {
    ZoneScoped;
    if (PanicOccurred()) return;

    try {
        constexpr String k_func = "deactivate";
        auto& floe = *({
            auto f = ExtractFloe(plugin);
            if (!Check(f, k_func, "plugin ptr is invalid")) return;
            f;
        });
        ScopedLogInstance const log_instance {floe.index};

        if (!Check(floe, IsMainThread(floe.host) != IsThreadResult::No, k_func, "not main thread")) return;
        if (!Check(floe, EnterLogicalMainThread(), k_func, "multiple main threads")) return;
        DEFER { LeaveLogicalMainThread(); };
        if (!Check(floe, floe.initialised, k_func, "not initialised")) return;

        if (!floe.active) return;

        LogClapFunction(ClapFunctionType::NonRecurring, k_func);

        Deactivate(floe.engine->processor);
        floe.active = false;
    } catch (PanicException) {
    }
}

static void ClapDestroy(const struct clap_plugin* plugin) {
    ZoneScoped;
    if (PanicOccurred()) return;

    try {
        constexpr String k_func = "destroy";
        auto& floe = *({
            auto f = ExtractFloe(plugin);
            if (!Check(f, k_func, "plugin ptr is invalid")) return;
            f;
        });
        ScopedLogInstance const log_instance {floe.index};

        if (!Check(floe, IsMainThread(floe.host) != IsThreadResult::No, k_func, "not main thread")) return;
        if (!Check(floe, EnterLogicalMainThread(), k_func, "multiple main threads")) return;
        DEFER { LeaveLogicalMainThread(); };

        LogClapFunction(ClapFunctionType::NonRecurring, k_func);

        if (floe.initialised) {

            // These shouldn't be necessary, but we can easily handle them so we do.
            if (floe.active) ClapDeactivate(plugin);
            if (floe.app_window) ClapGuiDestroy(plugin);

            // IMPORTANT: engine is cleared after unregistration.
            g_shared_engine_systems->UnregisterFloeInstance(floe.index);

            floe.engine.Clear();

            ASSERT(g_floe_instances_initialised != 0);
            if (--g_floe_instances_initialised == 0) g_shared_engine_systems.Clear();
        }

        auto const index = floe.index;
        FloeInstanceAllocator().Delete(&floe);
        g_floe_instances[index] = nullptr;
        ReleaseInstanceSlot(index);
    } catch (PanicException) {
    }
}

static bool ClapStartProcessing(const struct clap_plugin* plugin) {
    ZoneScoped;
    if (PanicOccurred()) return false;

    try {
        constexpr String k_func = "start_processing";
        auto& floe = *({
            auto f = ExtractFloe(plugin);
            if (!Check(f, k_func, "plugin ptr is invalid")) return false;
            f;
        });
        ScopedLogInstance const log_instance {floe.index};

        // We support this call from the main thread too. Some hosts (July 2025) - Studio One and Reaper - may
        // call this from the main thread. This is not strictly correct according to the CLAP spec. In the
        // case of Studio One, we have confirmed with the developer: "start/stop-processing is called
        // before the first process call and behind the last process call - both form the main thread", so we
        // are safe to allow this.
        auto const not_audio_thread = IsAudioThread(floe.host) == IsThreadResult::No;
        if (not_audio_thread)
            if (!Check(floe, EnterLogicalMainThread(), k_func, "multiple main threads")) return false;
        DEFER {
            if (not_audio_thread) LeaveLogicalMainThread();
        };

        if (!floe.active) return false;

        if (floe.processing) return true;

        floe.processing = true;
        return true;
    } catch (PanicException) {
        return false;
    }
}

static void ClapStopProcessing(const struct clap_plugin* plugin) {
    ZoneScoped;
    if (PanicOccurred()) return;

    try {
        constexpr String k_func = "stop_processing";
        auto& floe = *({
            auto f = ExtractFloe(plugin);
            if (!Check(f, k_func, "plugin ptr is invalid")) return;
            f;
        });
        ScopedLogInstance const log_instance {floe.index};

        // See the comment in ClapStartProcessing().
        auto const not_audio_thread = IsAudioThread(floe.host) == IsThreadResult::No;
        if (not_audio_thread)
            if (!Check(floe, EnterLogicalMainThread(), k_func, "multiple main threads")) return;
        DEFER {
            if (not_audio_thread) LeaveLogicalMainThread();
        };

        if (!floe.active) return;

        if (!floe.processing) return;

        floe.processing = false;
    } catch (PanicException) {
    }
}

static void ClapReset(const struct clap_plugin* plugin) {
    if (PanicOccurred()) return;

    try {
        constexpr String k_func = "reset";
        auto& floe = *({
            auto f = ExtractFloe(plugin);
            if (!Check(f, k_func, "plugin ptr is invalid")) return;
            f;
        });
        ScopedLogInstance const log_instance {floe.index};

        if (!Check(floe, IsAudioThread(floe.host) != IsThreadResult::No, k_func, "not audio thread")) return;
        if (!floe.active) return;

        Reset(floe.engine->processor);
    } catch (PanicException) {
    }
}

static clap_process_status ClapProcess(const struct clap_plugin* plugin, clap_process_t const* process) {
    ZoneScoped;
    if (PanicOccurred()) return CLAP_PROCESS_ERROR;

    try {
        constexpr String k_func = "process";
        auto& floe = *({
            auto f = ExtractFloe(plugin);
            if (!Check(f, k_func, "plugin ptr is invalid")) return CLAP_PROCESS_ERROR;
            f;
        });
        ScopedLogInstance const log_instance {floe.index};

        ZoneKeyNum("instance", floe.index);
        ZoneKeyNum("events", process->in_events->size(process->in_events));
        ZoneKeyNum("num_frames", process->frames_count);

        if (!Check(floe, IsAudioThread(floe.host) != IsThreadResult::No, k_func, "not audio thread"))
            return CLAP_PROCESS_ERROR;
        if (!Check(floe, floe.active, k_func, "not active")) return CLAP_PROCESS_ERROR;
        if (!Check(floe, floe.processing, k_func, "not processing")) return CLAP_PROCESS_ERROR;
        if (!Check(floe, process, k_func, "process is null")) return CLAP_PROCESS_ERROR;
        if (!Check(floe, CheckInputEvents(process->in_events), k_func, "invalid events"))
            return CLAP_PROCESS_ERROR;
        if (!Check(floe,
                   process->frames_count <= floe.max_block_size,
                   k_func,
                   "given process block too large"))
            return CLAP_PROCESS_ERROR;

        // The CLAP spec says the process block size should also be >= the min_block_size passed to
        // activate(). For one, VST3-Validator on Windows will send blocks smaller than this. It's easy for us
        // to handle so we do.

        ScopedFloatingPointEnvironment const fp_environment {{.mask_exceptions = false}};
        return Process(floe.engine->processor, *process);
    } catch (PanicException) {
        return CLAP_PROCESS_ERROR;
    }
}

static void const* ClapGetExtension(const struct clap_plugin* plugin, char const* id) {
    ZoneScoped;
    if (PanicOccurred()) return nullptr;

    try {
        constexpr String k_func = "get_extension";
        auto& floe = *({
            auto f = ExtractFloe(plugin);
            if (!Check(f, k_func, "plugin ptr is invalid")) return nullptr;
            f;
        });
        ScopedLogInstance const log_instance {floe.index};
        if (!Check(id, k_func, "id is null")) return nullptr;
        LogClapFunction(ClapFunctionType::Any, k_func, "id: {}", id);

        if (NullTermStringsEqual(id, CLAP_EXT_STATE)) return &floe_plugin_state;
        if (NullTermStringsEqual(id, CLAP_EXT_GUI)) return &floe_gui;
        if (NullTermStringsEqual(id, CLAP_EXT_PARAMS)) return &floe_params;
        if (NullTermStringsEqual(id, CLAP_EXT_NOTE_PORTS)) return &floe_note_ports;
        if (NullTermStringsEqual(id, CLAP_EXT_AUDIO_PORTS)) return &floe_audio_ports;
        if (NullTermStringsEqual(id, CLAP_EXT_THREAD_POOL)) return &floe_thread_pool;
        if (NullTermStringsEqual(id, CLAP_EXT_TIMER_SUPPORT)) return &floe_timer;
        if (NullTermStringsEqual(id, CLAP_EXT_POSIX_FD_SUPPORT)) return &floe_posix_fd;
        if (NullTermStringsEqual(id, CLAP_PLUGIN_AUV2_PARAM_ORDERING)) return &floe_auv2_param_ordering;
        if (NullTermStringsEqual(id, k_floe_clap_extension_id)) return &floe_custom_ext;
    } catch (PanicException) {
    }

    return nullptr;
}

static void OnMainThread(FloePluginInstance& floe) {
    if (floe.engine) {
        prefs::PollForExternalChanges(g_shared_engine_systems->prefs);

        OnMainThread(floe.engine->processor);
        OnMainThread(*floe.engine);
    }
}

static void ClapOnMainThread(const struct clap_plugin* plugin) {
    ZoneScoped;
    if (PanicOccurred()) return;

    try {
        constexpr String k_func = "on_main_thread";
        auto& floe = *({
            auto f = ExtractFloe(plugin);
            if (!Check(f, k_func, "plugin ptr is invalid")) return;
            f;
        });
        ScopedLogInstance const log_instance {floe.index};

        if (!Check(floe, IsMainThread(floe.host) != IsThreadResult::No, k_func, "not main thread")) return;
        if (!Check(floe, EnterLogicalMainThread(), k_func, "multiple main threads")) return;
        DEFER { LeaveLogicalMainThread(); };

        LogClapFunction(ClapFunctionType::Any, k_func);
        OnMainThread(floe);
    } catch (PanicException) {
    }
}

clap_plugin const* CreateFloeInstance(clap_host const* host) {
    ZoneScoped;
    if (!Check(host, "create_plugin", "host is null")) return nullptr;

    auto const index = ClaimFreeInstanceSlot();
    if (!index) return nullptr;

    static clap_plugin const floe_plugin {
        .desc = &g_plugin_info,
        .plugin_data = nullptr,
        .init = ClapInit,
        .destroy = ClapDestroy,
        .activate = ClapActivate,
        .deactivate = ClapDeactivate,
        .start_processing = ClapStartProcessing,
        .stop_processing = ClapStopProcessing,
        .reset = ClapReset,
        .process = ClapProcess,
        .get_extension = ClapGetExtension,
        .on_main_thread = ClapOnMainThread,
    };

    auto result = FloeInstanceAllocator().New<FloePluginInstance>(*host, *index, floe_plugin);
    if (!result) {
        ReleaseInstanceSlot(*index);
        return nullptr;
    }

    g_floe_instances[*index] = result;
    return &result->clap_plugin;
}

void OnPollThread(FloeInstanceIndex index) {
    ZoneScoped;
    if (PanicOccurred()) return;
    // We're on the polling thread, but we can be sure that the engine is active because our
    // Register/Unregister calls are correctly before/after.
    auto& floe = *g_floe_instances[index];
    ScopedLogInstance const log_instance {index};
    ASSERT(floe.engine);
    OnPollThread(*floe.engine);

    if constexpr (IS_LINUX) {
        if (g_final_binary_type == FinalBinaryType::Vst3 && !floe.gui_opened) {
            // Reaper and Bitwig do not create a VST3 RunLoop until the GUI is opened. I'm not certain, but
            // this seems like an issue more that just to do with clap-wrapper. To workaround this, we can
            // pretend this is the main thread since we already have mechanisms to pretend we're on the main
            // thread.
            static_assert(PROTECT_MAIN_THREAD_WITH_MUTEX);
            if (EnterLogicalMainThread()) {
                DEFER { LeaveLogicalMainThread(); };
                OnMainThread(floe);
            }
        }
    }
}

static void
HandleSizePreferenceChanged(FloePluginInstance& floe, prefs::Key const& key, prefs::Value const* value) {
    if (!floe.app_window || floe.app_window->offscreen || HostFixedWindowSize(floe)) return;

    auto const& desc = SettingDescriptor(GuiPreference::WindowWidth);
    if (key != desc.key) return;

    auto const scale = ScaleOfWindow(*floe.app_window);

    auto const unclamped_size = ({
        Optional<UiSize> s {};
        if (value) {
            auto const validated = prefs::ValidatedOrDefault(*value, desc);
            if (!validated.is_default) s = ClapSizeFromLogicalWidth((u16)validated.value.Get<s64>(), scale);
        }
        s ? *s : DefaultClapSize(*floe.app_window);
    });

    // Clamp to the screen before comparing: an over-screen value (e.g. written by an instance on a larger
    // monitor, arriving via the prefs file watcher) that clamps to our current size must be a complete
    // no-op, otherwise instances on different screens would endlessly request resizes off each other.
    auto const new_size = ClampWindowSizeToScreen(unclamped_size, ScreenSizeForWindow(*floe.app_window));

    if (GetClapSize(*floe.app_window) != new_size) {
        LogInfo(ModuleName::Gui, "Requesting resize to {}x{}", new_size.width, new_size.height);
        RequestClapSizeFromHost(*floe.app_window, new_size);
    }
}

static void HandleCutoffDisplayUnitPreferenceChanged(FloePluginInstance& floe, prefs::Key const& key) {
    if (key != SettingDescriptor(GuiPreference::ShowCutoffInSemitones).key) return;

    g_show_cutoff_in_semitones.Store(ShowCutoffInSemitones(g_shared_engine_systems->prefs),
                                     StoreMemoryOrder::Relaxed);

    auto const host_params = (clap_host_params_t const*)floe.host.get_extension(&floe.host, CLAP_EXT_PARAMS);
    if (!host_params) return;

    host_params->rescan(&floe.host, CLAP_PARAM_RESCAN_TEXT);
}

void OnPreferenceChanged(FloeInstanceIndex index, prefs::Key const& key, prefs::Value const* value) {
    ZoneScoped;
    if (PanicOccurred()) return;
    auto& floe = *g_floe_instances[index];
    ScopedLogInstance const log_instance {index};
    ASSERT(g_is_logical_main_thread);
    ASSERT(floe.engine);

    HandleSizePreferenceChanged(floe, key, value);
    HandleCutoffDisplayUnitPreferenceChanged(floe, key);

    OnPreferenceChanged(*floe.engine, key, value);
}
