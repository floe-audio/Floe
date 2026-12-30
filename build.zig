// Copyright 2018-2025 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

const std = @import("std");
const builtin = @import("builtin");

const std_extras = @import("src/build/std_extras.zig");
const constants = @import("src/build/constants.zig");
const cdb = @import("src/build/combine_cdb_fragments.zig");
const check_steps = @import("src/build/check_steps.zig");
const configure_binaries = @import("src/build/configure_binaries.zig");
const release_artifacts = @import("src/build/release_artifacts.zig");
const bgfx_shaderc = @import("src/build/bgfx_shaderc.zig");
const gpu_shaders = @import("src/build/gpu_shaders.zig");
const build_context = @import("src/build/context.zig");

const BuildContext = build_context.BuildContext;
const Options = build_context.Options;
const TopLevelSteps = build_context.TopLevelSteps;
const TargetConfig = build_context.TargetConfig;

comptime {
    const current_zig = builtin.zig_version;
    const required_zig = std.SemanticVersion.parse("0.17.1") catch unreachable;
    if (current_zig.order(required_zig) != .eq) {
        @compileError(std.fmt.comptimePrint(
            "Floe requires Zig version {f}, but you are using version {f}.",
            .{ required_zig, current_zig },
        ));
    }
}

const FlagsBuilder = struct {
    allocator: std.mem.Allocator,
    flags: std.ArrayList([]const u8),

    const Options = struct {
        // Enable undefined behaviour sanitizer.
        ubsan: bool = false,

        // Generate JSON fragments for making compile_commands.json.
        gen_cdb_fragments: bool = false,

        // Reduce size of windows.h to speed up compilation. Although it can sometimes cut too much.
        minimise_windows: bool = true,

        // Add all reasonable warnings as possible.
        all_warnings: bool = false,

        // Language modes.
        cpp: bool = false,
        objcpp: bool = false,
    };

    pub fn init(
        ctx: *const BuildContext,
        cfg: *const TargetConfig,
        options: FlagsBuilder.Options,
    ) FlagsBuilder {
        var result = FlagsBuilder{
            .allocator = ctx.b.allocator,
            .flags = .empty,
        };
        result.addCoreFlags(ctx, cfg, options) catch @panic("OOM");
        return result;
    }

    fn addFlag(self: *FlagsBuilder, flag: []const u8) void {
        self.flags.append(self.allocator, flag) catch @panic("OOM");
    }

    fn addFlags(self: *FlagsBuilder, flags: []const []const u8) void {
        for (flags) |flag| self.addFlag(flag);
    }

    fn addCoreFlags(
        self: *FlagsBuilder,
        ctx: *const BuildContext,
        cfg: *const TargetConfig,
        options: FlagsBuilder.Options,
    ) !void {
        if (options.all_warnings) {
            try self.flags.appendSlice(self.allocator, &.{
                "-Werror",
                "-Wconversion",
                "-Wexit-time-destructors",
                "-Wglobal-constructors",
                "-Wall",
                "-Wextra",
                "-Wextra-semi",
                "-Wshadow",
                "-Wimplicit-fallthrough",
                "-Wunused-member-function",
                "-Wunused-template",
                "-Wcast-align",
                "-Wdouble-promotion",
                "-Woverloaded-virtual",
                "-Wno-missing-field-initializers",
            });
        }

        if (options.minimise_windows and cfg.target.os.tag == .windows) {
            // Minimise windows.h size for faster compile times:
            // "Define one or more of the NOapi symbols to exclude the API. For example, NOCOMM excludes
            // the serial communication API. For a list of support NOapi symbols, see Windows.h."
            try self.flags.appendSlice(self.allocator, &.{
                "-DWIN32_LEAN_AND_MEAN",
                "-DNOKANJI",
                "-DNOHELP",
                "-DNOMCX",
                "-DNOCLIPBOARD",
                "-DNOMEMMGR",
                "-DNOMETAFILE",
                "-DNOMINMAX",
                "-DNOOPENFILE",
                "-DNOSERVICE",
                "-DNOSOUND",
                "-DSTRICT",
                "-DNOMINMAX",
            });
        }

        try self.flags.append(self.allocator, "-fchar8_t");
        try self.flags.append(self.allocator, "-D_USE_MATH_DEFINES");
        try self.flags.append(self.allocator, "-D__USE_FILE_OFFSET64");
        try self.flags.append(self.allocator, "-D_FILE_OFFSET_BITS=64");
        if (ctx.time_trace) try self.flags.append(self.allocator, "-ftime-trace");
        try self.flags.append(self.allocator, "-fvisibility=hidden");

        // We want __builtin_FILE(), __FILE__ and debug info to be portable because we use this information in
        // stacktraces and logging so we change the absolute paths of all files to be relative to the build root.
        // __FILE__, __builtin_FILE(), and DWARF info should be made relative.
        // -ffile-prefix-map=OLD=NEW is an alias for both -fdebug-prefix-map and -fmacro-prefix-map
        try self.flags.append(self.allocator, ctx.b.fmt("-ffile-prefix-map={s}{s}=", .{
            std_extras.pathFromRoot(ctx.b, ""),
            std.fs.path.sep_str,
        }));

        switch (cfg.target.os.tag) {
            .windows => {
                // On Windows, fix compile errors related to deprecated usage of string in mingw.
                try self.flags.append(self.allocator, "-DSTRSAFE_NO_DEPRECATE");
                try self.flags.append(self.allocator, "-DUNICODE");
                try self.flags.append(self.allocator, "-D_UNICODE");
            },
            .macos => {
                try self.flags.append(self.allocator, "-DGL_SILENCE_DEPRECATION"); // disable opengl warnings on macos

                // Stop errors when compiling macOS obj-c SDK headers.
                try self.flags.appendSlice(self.allocator, &.{
                    "-Wno-elaborated-enum-base",
                    "-Wno-missing-method-return-type",
                    "-Wno-deprecated-declarations",
                    "-Wno-deprecated-anon-enum-enum-conversion",
                    "-Wno-enum-enum-conversion",
                    "-D__kernel_ptr_semantics=",
                    "-Wno-c99-extensions",
                });

                // Clang reports __has_feature(modules) for C++20 and later, which makes the macOS math.h get
                // INFINITY and NAN by including float.h in a partial mode. libc++'s float.h has an include
                // guard, so whichever of math.h or float.h comes first leaves the other's macros undefined.
                try self.flags.append(self.allocator, "-fno-cxx-modules");
            },
            .linux => {
                // NOTE(Sam, June 2024): workaround for a bug in Zig (most likely) where our shared library always causes a
                // crash after dlclose(), as described here: https://github.com/ziglang/zig/issues/17908
                // The workaround involves adding this flag and also adding a custom bit of code using
                // __attribute__((destructor)) to manually call __cxa_finalize():
                // https://stackoverflow.com/questions/34308720/where-is-dso-handle-defined/48256026#48256026
                try self.flags.append(self.allocator, "-fno-use-cxa-atexit");
            },
            else => {},
        }

        // A bit of information about debug symbols:
        // DWARF is a debugging information format. It is used widely, particularly on Linux and macOS.
        // Zig, which we use for getting nice stack traces can read DWARF information from the
        // executable on any OS. All we need to do is make sure that the DWARF info is available for
        // Zig to read.
        //
        // On Windows, there is the PDB format, this is a separate file that contains the debug information. Zig
        // generates this too, but we can tell it to also embed DWARF debug info into the executable, that's what the
        // -gdwarf flag does.
        //
        // On Linux, it's easy, just use the same flag.
        //
        // On macOS, there is a slightly different approach. DWARF info is embedded in the compiled .o flags. But
        // it's not aggregated into the final executable. Instead, the final executable contains a 'debug map' which
        // points to all of the object files and shows where the DWARF info is. You can see this map by running
        // 'dsymutil --dump-debug-map my-exe'.
        //
        // In order to aggregate the DWARF info into the final executable, we need to run 'dsymutil my-exe'. This
        // then outputs a .dSYM folder which contains the aggregated DWARF info. Zig looks for this
        // dSYM folder adjacent to the executable.

        // Include dwarf debug info, even on windows. This means we can use the Zig everywhere to get
        // really good stack traces.
        //
        // Production binaries don't carry debug info: it's uploaded to Sentry, which symbolicates for us. On
        // Windows, the PDB is all Sentry needs, so we don't embed DWARF.
        //
        // We use DWARF 4 because Zig has a problem with version 5: https://github.com/ziglang/zig/issues/23732
        if (!(ctx.build_mode == .production and cfg.target.os.tag == .windows))
            try self.flags.append(self.allocator, "-gdwarf-4");

        if (ctx.optimise != .fast) {
            if (options.ubsan) {
                // By default, zig enables UBSan (unless ReleaseFast mode) in trap mode. Meaning it will catch
                // undefined behaviour and trigger a trap which can be caught by signal handlers. UBSan also has a
                // mode where undefined behaviour will instead call various functions. This is called the UBSan
                // runtime. It's really easy to implement the 'minimal' version of this runtime: we just have to
                // declare a bunch of functions like __ubsan_handle_x. So that's what we do rather than trying to
                // link with the system's version. https://github.com/ziglang/zig/issues/5163#issuecomment-811606110
                try self.flags.append(self.allocator, "-fno-sanitize-trap=undefined"); // undo zig's default behaviour (trap mode)
                try self.flags.append(self.allocator, "-fno-sanitize=function");
                // Zig passes this itself in Debug but not in ReleaseSafe. Without it, clang embeds
                // /DEFAULTLIB directives for its UBSan runtime which lld-link then fails to find.
                if (cfg.target.os.tag == .windows)
                    try self.flags.append(self.allocator, "-fno-rtlib-defaultlib");
                const minimal_runtime_mode = false; // I think it's better performance. Certainly less information.
                if (minimal_runtime_mode) {
                    try self.flags.append(self.allocator, "-fsanitize-runtime"); // set it to 'minimal' mode
                }
            } else {
                try self.flags.append(self.allocator, "-fno-sanitize=all");
            }
        }

        // Mostly for third-party libraries.
        if (ctx.build_mode != .development) try self.flags.append(self.allocator, "-DNDEBUG");

        if (options.cpp) {
            try self.flags.append(self.allocator, "-std=c++2c");
        }

        if (options.objcpp) {
            try self.flags.append(self.allocator, "-std=c++2c");
            try self.flags.append(self.allocator, "-ObjC++");
            try self.flags.append(self.allocator, "-fobjc-arc");
        }

        if (options.gen_cdb_fragments)
            try cdb.addGenerateCdbFragmentFlags(self.allocator, &self.flags, cfg.cdb_fragments_dir);

        //
        // Library specific flags.

        try self.flags.appendSlice(self.allocator, &.{
            "-DFLAC__NO_DLL",
        });

        try self.flags.appendSlice(self.allocator, &.{
            "-DPUGL_DISABLE_DEPRECATED",
            "-DPUGL_STATIC",
        });

        try self.flags.append(self.allocator, ctx.b.fmt("-DBX_CONFIG_DEBUG={}", .{@intFromBool(ctx.build_mode == .development)}));

        try self.flags.appendSlice(self.allocator, &.{
            "-DMINIZ_USE_UNALIGNED_LOADS_AND_STORES=0",
            "-DMINIZ_NO_STDIO",
            "-DMINIZ_NO_ZLIB_COMPATIBLE_NAMES",
            ctx.b.fmt("-DMINIZ_LITTLE_ENDIAN={d}", .{@intFromBool(cfg.target.cpu.arch.endian() == .little)}),
            "-DMINIZ_HAS_64BIT_REGISTERS=1",
        });

        try self.flags.appendSlice(self.allocator, &.{
            "-DSTBI_NO_STDIO",
            "-DSTBI_MAX_DIMENSIONS=65535", // we use u16 for dimensions
        });

        if (ctx.build_mode != .production and ctx.enable_tracy) {
            try self.flags.append(self.allocator, "-DTRACY_ENABLE");
            try self.flags.append(self.allocator, "-DTRACY_MANUAL_LIFETIME");
            try self.flags.append(self.allocator, "-DTRACY_DELAYED_INIT");
            try self.flags.append(self.allocator, "-DTRACY_ONLY_LOCALHOST");
            // On Linux, sampling and system tracing require:
            //   echo -1 | sudo tee /proc/sys/kernel/perf_event_paranoid
            // Or on NixOS, set: boot.kernel.sysctl."kernel.perf_event_paranoid" = -1;
        }
    }
};

fn applyUniversalSettings(
    ctx: *const BuildContext,
    step: *std.Build.Step.Compile,
) void {
    var b = ctx.b;
    // NOTE (May 2025, Zig 0.14): LTO on Windows results in debug_info generation that fails to parse with Zig's
    // Dwarf parser (InvalidDebugInfo). We've previously had issues on macOS too. So we disable it for now.
    step.lto = .none;
    step.rdynamic = true;
    // Without LTO, the linker can only discard unreferenced code if each function and global has its own section.
    if (ctx.build_mode != .development) {
        step.link_function_sections = true;
        step.link_data_sections = true;
        step.link_gc_sections = true;
    }
    // We define our own UBSan runtime functions; Zig's would be duplicate symbols.
    step.bundle_ubsan_rt = false;
    // When targeting an old glibc, system libraries such as libasound reference newer glibc symbol versions than
    // the target's stubs provide. They resolve against the real glibc at runtime.
    if (step.rootModuleTarget().os.tag == .linux) step.linker_allow_shlib_undefined = true;

    // Sentry identifies ELF debug info by build ID. sha1 rather than uuid keeps builds reproducible.
    if (ctx.build_mode == .production and step.rootModuleTarget().os.tag == .linux) step.build_id = .sha1;
    step.root_module.link_libc = true;

    // Bake in the FLOE_DYNAMIC_LINKER and FLOE_RPATH that the Nix devshell exports. Plugins need the rpath
    // too: libraries they dlopen (Vulkan) are found through their own rpath, not the host executable's.
    const is_shared_lib = step.kind == .lib and step.linkage == .dynamic;
    if (ctx.nix_loader and step.rootModuleTarget().os.tag == .linux and (step.kind == .exe or is_shared_lib)) {
        if (step.kind == .exe) {
            if (std_extras.env(b, "FLOE_DYNAMIC_LINKER")) |dl|
                step.root_module.resolved_target.?.query.dynamic_linker = .init(dl);
        }
        if (std_extras.env(b, "FLOE_RPATH")) |rpath| {
            var it = std.mem.splitScalar(u8, rpath, ':');
            while (it.next()) |dir| {
                if (dir.len == 0) continue;
                step.root_module.addRPath(b.graph.cwdRelativePath(dir));
            }
        }
    }

    step.root_module.addIncludePath(ctx.dep_xxhash.path(""));
    step.root_module.addIncludePath(ctx.dep_stb.path(""));
    step.root_module.addIncludePath(ctx.dep_stb_sprintf.path(""));
    step.root_module.addIncludePath(ctx.dep_clap.path("include"));
    step.root_module.addIncludePath(ctx.dep_icon_font_cpp_headers.path(""));
    step.root_module.addIncludePath(ctx.dep_dr_libs.path(""));
    step.root_module.addIncludePath(ctx.dep_flac.path("include"));
    step.root_module.addIncludePath(ctx.dep_lua.path(""));
    step.root_module.addIncludePath(ctx.dep_pugl.path("include"));
    step.root_module.addIncludePath(ctx.dep_pugl.path("src"));
    step.root_module.addIncludePath(ctx.dep_clap_wrapper.path("include"));
    step.root_module.addIncludePath(ctx.dep_tracy.path("public"));
    step.root_module.addIncludePath(ctx.dep_valgrind_h.path(""));
    step.root_module.addIncludePath(ctx.dep_portmidi.path("pm_common"));
    step.root_module.addIncludePath(ctx.dep_miniz.path(""));
    step.root_module.addIncludePath(b.path("third_party_libs/miniz"));

    step.root_module.addIncludePath(b.path("."));
    step.root_module.addIncludePath(b.path("src"));
    step.root_module.addIncludePath(b.path("third_party_libs"));

    if (step.rootModuleTarget().os.tag == .macos) {
        // When using Apple codesign, the binary can silently become invalid. After much investigation it turned out
        // to be a problem with the Mach-O headers not having enough padding for additional load commands. Zig's
        // default is not enough for codesign's needs, and codesign doesn't tell you this is the problem. To resolve
        // this we increase the header padding size significantly. The binaries that had the most problem with this
        // issue were release-mode x86_64 builds. In the cases I tested, either of these 2 settings alone was enough
        // to fix the problem, but I see no harm in having both in case it covers more situations. While Apple's
        // codesign never complains about the problem (and you end up getting segfaults at runtime), an open-source
        // alternative called rcodesign correctly reports the error: "insufficient room to write code signature load
        // command". There's lengthy discussion about this issue here: https://github.com/ziglang/zig/issues/23704
        step.headerpad_size = 0x1000;
        step.headerpad_max_install_names = true;

        if (b.lazyDependency("macos_sdk", .{})) |sdk| {
            step.root_module.addSystemIncludePath(sdk.path("usr/include"));
            step.root_module.addLibraryPath(sdk.path("usr/lib"));
            step.root_module.addFrameworkPath(sdk.path("System/Library/Frameworks"));
        }
    }

    ctx.compile_all.dependOn(&step.step);

    if (step.rootModuleTarget().os.tag == .macos and step.kind == .exe) {
        // TODO: is dsymutil step needed
    }
}

// Floe only supports a certain set of arch/OS/CPU types.
fn resolveTargets(b: *std.Build, user_given_target_presets: ?[]const u8) !std.ArrayList(std.Build.ResolvedTarget) {
    var preset_strings: []const u8 = "native";
    if (user_given_target_presets != null) {
        preset_strings = user_given_target_presets.?;
    }

    const SupportedTargetId = enum {
        native,
        x86_64_windows,
        x86_64_linux,
        x86_64_macos,
        aarch64_macos,
    };

    // declare a hash map of target presets to SupportedTargetId
    var target_map = std.StringHashMap([]const SupportedTargetId).init(b.allocator);

    // the actual targets
    try target_map.put("native", &.{.native});
    try target_map.put("x86_64-windows", &.{.x86_64_windows});
    try target_map.put("x86_64-linux", &.{.x86_64_linux});
    try target_map.put("x86_64-macos", &.{.x86_64_macos});
    try target_map.put("aarch64-macos", &.{.aarch64_macos});

    // aliases/shortcuts
    try target_map.put("windows", &.{.x86_64_windows});
    try target_map.put("linux", &.{.x86_64_linux});
    try target_map.put("mac_x86", &.{.x86_64_macos});
    try target_map.put("mac_arm", &.{.aarch64_macos});
    if (builtin.target.os.tag == .linux) {
        try target_map.put("dev", &.{ .native, .x86_64_windows, .aarch64_macos });
    } else if (builtin.target.os.tag == .macos) {
        try target_map.put("dev", &.{ .native, .x86_64_windows });
    }

    var targets: std.ArrayList(std.Build.ResolvedTarget) = .empty;

    // I think Win10+ and macOS 11+ would allow us to target x86_64_v2 (which includes SSE3 and SSE4), but I can't
    // find definitive information on this. It's not a big deal for now; the baseline x86_64 target includes SSE2
    // which is the important feature for our performance-critical code.
    const x86_cpu = "x86_64";
    const apple_x86_cpu = "x86_64_v2";
    const apple_arm_cpu = "apple_m1";

    var it = std.mem.splitSequence(u8, preset_strings, ",");
    while (it.next()) |preset_string| {
        const target_ids = target_map.get(preset_string) orelse {
            std.log.err("unknown target preset: {s}\n", .{preset_string});
            @panic("unknown target preset");
        };

        for (target_ids) |t| {
            var arch_os_abi: []const u8 = undefined;
            var cpu_features: []const u8 = undefined;
            switch (t) {
                .native => {
                    arch_os_abi = "native";
                    // valgrind doesn't like some AVX instructions so we'll target the baseline x86_64 for now
                    cpu_features = if (builtin.target.cpu.arch == .x86_64) x86_cpu else "native";
                },
                .x86_64_windows => {
                    arch_os_abi = "x86_64-windows." ++ constants.min_windows_version;
                    cpu_features = x86_cpu;
                },
                .x86_64_linux => {
                    arch_os_abi = "x86_64-linux-gnu.2.31";
                    cpu_features = x86_cpu;
                },
                .x86_64_macos => {
                    arch_os_abi = "x86_64-macos." ++ constants.min_macos_version;
                    cpu_features = apple_x86_cpu;
                },
                .aarch64_macos => {
                    arch_os_abi = "aarch64-macos." ++ constants.min_macos_version;
                    cpu_features = apple_arm_cpu;
                },
            }

            try targets.append(b.allocator, b.resolveTargetQuery(try std.Target.Query.parse(.{
                .arch_os_abi = arch_os_abi,
                .cpu_features = cpu_features,
            })));
        }
    }

    return targets;
}

const linux_use_pkg_config = std.Build.Module.SystemLib.UsePkgConfig.yes;

const gen_doc_screenshots_step_name = "script:gen-doc-screenshots";
const dev_screenshots_dir = constants.floe_cache_relative ++ "/screenshots";
const generate_manual_step_name = "script:generate-manual";

// Where screenshots rendered from -Dscreenshot-presets go. The folder's name is also their URL path in the manual
// build of the site.
const manual_screenshots_dir = "website/build-manual-screenshots/manual-screenshots";

pub fn build(b: *std.Build) void {
    // The configure logic reads environment variables, .env, git and the filesystem, none of which the
    // configuration cache can track, so we opt out of it and configure on every run.
    b.graph.poisonCache();

    std_extras.loadDotEnv(b);

    // Another folder with the same layout can replace website/screenshot-presets, for example one whose presets
    // use a particular sample library. Screenshots that don't use a preset are skipped then, since they'd be the
    // same as the website's. Each screenshot then runs in a fresh FLOE_HOME so nothing installed on this machine
    // shows up; the folder's optional floe.ini becomes its preferences, with scan folder paths relative to the
    // folder.
    const screenshot_presets = b.option(
        []const u8,
        "screenshot-presets",
        "Folder of screenshot presets to use instead of website/screenshot-presets. The screenshots go to " ++
            manual_screenshots_dir ++ ", and " ++ generate_manual_step_name ++ " renders and uses them.",
    );
    // The build script can't see which steps were requested, so doc screenshot builds are opted into explicitly.
    // They leave out the git hash and fetch the Floe logos.
    const doc_screenshots_option = b.option(
        bool,
        "doc-screenshots",
        "Configure the build for " ++ gen_doc_screenshots_step_name ++ ". Implied by -Dscreenshot-presets.",
    ) orelse false;
    const rendering_doc_screenshots = doc_screenshots_option or screenshot_presets != null;

    const sanitize_thread = b.option(bool, "sanitize-thread", "Enable thread sanitiser") orelse false;

    const build_mode = b.option(
        build_context.BuildMode,
        "build-mode",
        "The preset for building the project, affects optimisation, debug settings, etc.",
    ) orelse .development;

    // Off in production so that release builds are simpler, and so that something catches a file that only compiles
    // because a precompiled header includes what the file itself forgot to.
    const precompiled_headers = b.option(
        bool,
        "precompiled-headers",
        "Use precompiled headers to compile faster. Default is true if not production build.",
    ) orelse (build_mode != .production);

    // IMPORTANT: if you add options here, you may need to also update the config_hash computation below.
    const options: Options = .{
        .build_mode = build_mode,

        // Installing plugins to global plugin folders requires admin rights but it's often easier to debug
        // things without requiring admin. For production builds it's always enabled.
        .windows_installer_require_admin = b.option(
            bool,
            "win-installer-elevated",
            "Whether the installer should be set to administrator-required mode",
        ) orelse false,
        .enable_tracy = b.option(bool, "tracy", "Enable Tracy profiler") orelse false,
        .time_trace = b.option(bool, "time-trace", "Write Clang -ftime-trace JSON for each source file") orelse false,
        .precompiled_headers = precompiled_headers,
        .sanitize_thread = sanitize_thread,

        // Our binaries link the devshell's libraries but start with the system's loader, which only works where
        // the system's glibc is at least as new as the devshell's (or on NixOS, through nix-ld). A host with an
        // older glibc sets FLOE_NIX_LOADER=1 once in its environment. TSan's interceptors need a glibc that
        // matches the one linked against, so it defaults to on there too.
        .nix_loader = b.option(
            bool,
            "nix-loader",
            "Linux: make executables use the Nix devshell's dynamic linker and libraries instead of the system's. Defaults to the FLOE_NIX_LOADER environment variable.",
        ) orelse (std_extras.envAsBool(b, "FLOE_NIX_LOADER") orelse sanitize_thread),
        .fetch_floe_logos = (b.option(
            bool,
            "fetch-floe-logos",
            "Fetch Floe logos from online - these may have a different licence to the rest of Floe",
        ) orelse false) or rendering_doc_screenshots,
        .no_runtime_safety_checks = b.option(
            bool,
            "no-runtime-safety-checks",
            "In optimised builds, don't include UBSAN or other runtime safety checks",
        ) orelse false,
        .include_git_hash = b.option(
            bool,
            "include-git-hash",
            "Include the git commit hash in the version string as semver build metadata. Default is true if not production build, unless generating doc screenshots.",
        ),
        .use_system_pluginval = b.option(
            bool,
            "use-system-pluginval",
            "Use a pluginval found on PATH rather than the build.zig.zon release artifact",
        ) orelse onNixOS(b.graph.io),
        .renderer = b.option(
            build_context.GuiRenderer,
            "renderer",
            "The GUI renderer. legacy: OpenGL/Direct3D 9, which is what we release. bgfx: Vulkan/Metal/Direct3D 11 through bgfx. native: our own Vulkan/Metal/Direct3D 11 renderer. Default is legacy for production builds, native otherwise.",
        ) orelse switch (build_mode) {
            .production => .legacy,
            .development, .performance_profiling => .native,
        },
        .split_debug_symbols = b.option(
            bool,
            "split-debug-symbols",
            "Move debug info out of binaries, ready for uploading to Sentry. Default is true for production builds.",
        ),
        .targets = b.option([]const u8, "targets", "Target operating system"),
        .screenshot_presets = screenshot_presets,
        .doc_screenshots = rendering_doc_screenshots,
        .screenshot_id = b.option(
            []const u8,
            "screenshot-id",
            "The screenshot to take: for the screenshot step, a name for floe-standalone's screenshot command (default: the whole window as it is); for " ++ gen_doc_screenshots_step_name ++ ", the output PNG stem of the only one to generate (default: all)",
        ),
        .screenshot_preset = b.option(
            []const u8,
            "screenshot-preset",
            "Preset for the screenshot step to load (default: test_files/presets/sine.floe-preset)",
        ),
        .screenshot_out = b.option(
            []const u8,
            "screenshot-out",
            "Where the screenshot step writes its PNG (default: " ++ dev_screenshots_dir ++ "/<screenshot-id or 'window'>.png)",
        ),
    };

    const floe_version_string = blk: {
        var ver: []const u8 = b.root.root_dir.handle.readFileAlloc(b.graph.io, "version.txt", b.allocator, .limited(256)) catch @panic("version.txt error");
        ver = std.mem.trim(u8, ver, " \r\n\t");

        var include_git_hash = options.build_mode != .production and !rendering_doc_screenshots;
        if (options.include_git_hash) |i| include_git_hash = i;

        if (include_git_hash) {
            ver = b.fmt("{s}+{s}", .{
                ver,
                std.mem.trim(u8, b.run(&.{ "git", "rev-parse", "--short", "HEAD" }), " \r\n\t"),
            });
        }
        break :blk ver;
    };
    const floe_version = std.SemanticVersion.parse(floe_version_string) catch @panic("invalid version");
    const floe_version_hash = std.hash.Fnv1a_32.hash(floe_version_string);

    var ctx: BuildContext = .{
        .b = b,
        .floe_version_string = floe_version_string,
        .floe_version = floe_version,
        .floe_version_hash = floe_version_hash,
        .native_archiver = null,
        .native_docs_generator = null,
        .enable_tracy = options.enable_tracy,
        .time_trace = options.time_trace,
        .precompiled_headers = options.precompiled_headers,
        .build_mode = options.build_mode,
        .optimise = switch (options.build_mode) {
            .development => std.lang.Optimize.debug,
            .performance_profiling, .production => if (options.no_runtime_safety_checks) std.lang.Optimize.fast else std.lang.Optimize.safe,
        },
        .windows_installer_require_admin = options.windows_installer_require_admin,
        .split_debug_symbols = options.split_debug_symbols orelse (options.build_mode == .production),
        .nix_loader = options.nix_loader,

        .dep_floe_logos = if (options.fetch_floe_logos)
            b.lazyDependency("floe_logos", .{})
        else
            null,
        .dep_xxhash = b.dependency("xxhash", .{}),
        .dep_stb = b.dependency("stb", .{}),
        .dep_stb_sprintf = b.dependency("stb_sprintf", .{}),
        .dep_au_sdk = b.dependency("audio_unit_sdk", .{}),
        .dep_miniaudio = b.dependency("miniaudio", .{}),
        .dep_clap = b.dependency("clap", .{}),
        .dep_clap_wrapper = b.dependency("clap_wrapper", .{}),
        .dep_dr_libs = b.dependency("dr_libs", .{}),
        .dep_flac = b.dependency("flac", .{}),
        .dep_icon_font_cpp_headers = b.dependency("icon_font_cpp_headers", .{}),
        .dep_miniz = b.dependency("miniz", .{}),
        .dep_pdfgen = b.dependency("pdfgen", .{}),
        .dep_lua = b.dependency("lua", .{}),
        .dep_pugl = b.dependency("pugl", .{}),
        .dep_pffft = b.dependency("pffft", .{}),
        .dep_valgrind_h = b.dependency("valgrind_h", .{}),
        .dep_portmidi = b.dependency("portmidi", .{}),
        .dep_tracy = b.dependency("tracy", .{}),
        .dep_vst3_sdk = b.dependency("vst3_sdk", .{}),
        .dep_bx = b.dependency("bx", .{}),
        .dep_bimg = b.dependency("bimg", .{}),
        .dep_bgfx = b.dependency("bgfx", .{}),

        // Steps are normally on TopLevelSteps, but compile-all is a special case.
        .compile_all = b.step("compile", "Compile all"),
    };

    var top_level_steps: TopLevelSteps = .{
        .build_release = b.step("release", "Create release artifacts (zipped, codesigned, etc.)"),
        .install_plugins = b.getInstallStep(),
        .install_clap = b.step("install:clap", "Install only the CLAP plugin"),
        .install_bin = b.step("install:bin", "Install only the binary executables"),
        .install_all = b.step("install:all", "Install all; development files as well as plugins"),

        .test_step = b.step("test", "Run unit tests"),
        .coverage = b.step("test-coverage", "Generate code coverage report of unit tests"),
        .clap_val = b.step("test:clap-val", "Test using clap-validator"),
        .test_vst3_validator = b.step("test:vst3-val", "Run VST3 Validator on built VST3 plugin"),
        .pluginval_au = b.step("test:pluginval-au", "Test AU using pluginval"),
        .auval = b.step("test:auval", "Test AU using auval"),
        .pluginval = b.step("test:pluginval", "Test using pluginval"),
        .valgrind = b.step("test:valgrind", "Test using Valgrind"),
        .test_windows_install = b.step("test:windows-install", "Test installation and uninstallation on Windows"),
        .benchmark = b.step("benchmark", "Run benchmarks"),
        .ci = b.step("script:ci", "Run CI checks"),
        .ci_basic = b.step("script:ci-basic", "Run basic CI checks"),

        .benchmark_ci = b.step("script:benchmark-ci", "Run benchmarks with hyperfine and track with Bencher"),
        .clang_tidy = b.step("check:clang-tidy", "Run clang-tidy on source files"),
        .format_step = b.step("script:format", "Format code with clang-format"),
        .create_gh_release = b.step("script:create-gh-release", "Create a GitHub release"),
        .close_released_issues = b.step("script:close-released-issues", "After a release: comment on, unlabel and close GitHub issues labelled awaiting-release"),
        .upload_errors = b.step("script:upload-errors", "Upload error reports to Sentry"),
        .shaderc = b.step("script:shaderc", "Compile shaders in src/plugin/gui/shaders into .bin.h"),
        .gpu_shaders = b.step("script:gpu-shaders", "Compile the shaders of our own GPU renderer (needs slangc and vkd3d-compiler)"),
        .website_gen = b.step("script:website-generate", "Generate the static JSON for the website"),
        .website_build = b.step("script:website-build", "Build the website"),
        .website_dev = b.step("script:website-dev", "Start website dev build locally"),
        .generate_manual = b.step(generate_manual_step_name, "Generate a PDF user manual (Floe or a sample library) from the docs (options after --, see website/scripts/generate-manual.mjs)"),
        .website_promote = b.step("script:website-promote-beta-to-stable", "Promote the 'beta' documentation to be the latest stable version"),
        .website_upload_assets = b.step("script:website-upload-assets", "Upload new website images/videos to assets.floe.audio and update the asset manifest (needs FLOE_ASSETS_* keys in the environment or .env)"),
        .update_copyright_years = b.step("script:update-copyright-years", "Update copyright years in source files based on git history"),
        .screenshot = b.step("screenshot", "Write a PNG of the GUI to " ++ dev_screenshots_dir ++ ", for checking GUI work: see -Dscreenshot-id, -Dscreenshot-preset and -Dscreenshot-out. Other options of floe-standalone's screenshot command go after --"),
        .gen_doc_screenshots = b.step(gen_doc_screenshots_step_name, "Regenerate website screenshot PNGs by running floe-standalone for each known GUI area"),
        .zon2nix = b.step("script:zon2nix", "Regenerate build.zig.zon.nix from build.zig.zon"),
        .gen_distortion_table = b.step("script:gen-distortion-table", "Regenerate distortion_norm_table.hpp"),
    };

    top_level_steps.install_all.dependOn(top_level_steps.install_bin);

    // The default is to compile everything.
    b.default_step = ctx.compile_all;

    b.root.root_dir.handle.createDir(b.graph.io, constants.floe_cache_relative, .default_dir) catch {};

    // Setting a dynamic linker makes the target query non-native, so the glibc ABI must be explicit.
    const default_targets: ?[]const u8 =
        if (options.nix_loader and builtin.target.os.tag == .linux and builtin.target.cpu.arch == .x86_64) "linux" else null;
    const targets = resolveTargets(b, options.targets orelse default_targets) catch @panic("OOM");

    // If we're building for multiple targets at the same time, we need to choose one that gets to be the
    // final compile_commands.json. We just say the first one.
    const target_for_compile_commands = targets.items[0];

    // Every top-level step is hidden behind a combine-CDB step. See insertHiddenCombineCdbStep.
    var cdb_steps: std.ArrayList(cdb.CombineCdbStep) = .empty;
    cdb.insertHiddenCombineCdbStep(b, &ctx.compile_all, &cdb_steps);
    inline for (@typeInfo(TopLevelSteps).@"struct".field_names) |field_name| {
        cdb.insertHiddenCombineCdbStep(b, &@field(&top_level_steps, field_name), &cdb_steps);
    }

    const artifacts_list = b.allocator.alloc(release_artifacts.Artifacts, targets.items.len) catch @panic("OOM");

    // Targets would write to the same paths if they all installed directly into the prefix, so only one does and
    // the rest install into a subfolder each. A single target therefore always gets the standard layout.
    const target_index_installed_at_prefix_root: usize = blk: {
        for (targets.items, 0..) |target, i|
            if (targetCanRunNatively(target.result)) break :blk i;
        break :blk 0;
    };

    // Compile/install steps
    for (targets.items, 0..) |target, i| {
        if (target.result.os.tag == .windows and options.sanitize_thread)
            @panic("thread sanitiser is not supported on Windows targets");

        if (target.result.os.tag == .linux and options.nix_loader and target.query.glibc_version == null)
            @panic("the thread sanitiser and -Dnix-loader require a pinned glibc ABI: pass -Dtargets=linux");

        var cfg = TargetConfig.create(&ctx, target, &options);
        if (i != target_index_installed_at_prefix_root)
            cfg.install_subdir = std_extras.archAndOsPair(b, target.result);

        const cdb_target_info: cdb.CdbTargetInfo = .{
            .fragments_dir = cfg.cdb_fragments_dir,
            .cdb_dir = cfg.cdb_dir,
            .set_as_active = target.query.eql(target_for_compile_commands.query),
        };
        cdb.combineAtConfigureTime(b, cdb_target_info);
        for (cdb_steps.items) |cdb_step| cdb_step.addTarget(cdb_target_info);

        artifacts_list[i] = doTarget(&ctx, &cfg, &top_level_steps, &options);
    }

    // check:* steps.
    check_steps.addGlobalCheckSteps(b);

    // Build scripts CLI program and add script steps
    {
        const exe = b.addExecutable(.{
            .name = "scripts",
            .root_module = b.createModule(.{
                .root_source_file = b.path("src/build/scripts.zig"),
                .optimize = .debug,
                .target = b.graph.host,
            }),
        });
        if (b.graph.host.result.os.tag == .windows) exe.root_module.link_libc = true; // GetTempPath2W

        addRunScript(exe, top_level_steps.benchmark_ci, "benchmark-ci");
        addRunScript(exe, top_level_steps.format_step, "format");
        addRunScript(exe, top_level_steps.create_gh_release, "create-gh-release");
        addRunScript(exe, top_level_steps.close_released_issues, "close-released-issues");
        addRunScript(exe, top_level_steps.upload_errors, "upload-errors");
        addRunScript(exe, top_level_steps.ci, "ci");
        addRunScript(exe, top_level_steps.ci_basic, "ci-basic");
        addRunScript(exe, top_level_steps.website_promote, "website-promote-beta-to-stable");
        addRunScript(exe, top_level_steps.update_copyright_years, "update-copyright-years");
    }

    // Tests for the build system's own code.
    {
        const build_code_tests = b.addTest(.{
            .root_module = b.createModule(.{
                .root_source_file = b.path("src/build/combine_cdb_fragments.zig"),
                .target = b.graph.host,
            }),
        });
        top_level_steps.test_step.dependOn(&b.addRunArtifact(build_code_tests).step);
    }

    // Shader compiler.
    {
        const target = if (builtin.target.os.tag == .linux)
            // It's only possible to compile DX11 shaders on Windows, so we try to use wine if we can.
            b.resolveTargetQuery(std.Target.Query.parse(.{
                .arch_os_abi = "x86_64-windows.win10",
                .cpu_features = "x86_64",
            }) catch unreachable)
        else
            b.graph.host;

        const cfg = TargetConfig.create(&ctx, target, &options);

        const shaderc = bgfx_shaderc.buildShaderC(&ctx, &cfg, .{
            .bx = buildBx(&ctx, &cfg),
        });
        const run = bgfx_shaderc.shaderCRunSteps(&ctx, target.result, shaderc);
        top_level_steps.shaderc.dependOn(run);
    }
    gpu_shaders.addCompileStep(b, top_level_steps.gpu_shaders);

    // Make release artifacts
    {
        const archiver = blk: {
            if (ctx.native_archiver) |a| break :blk a;

            const native_target_cfg = TargetConfig.create(&ctx, b.graph.host, &options);
            break :blk buildArchiver(&ctx, &native_target_cfg, .{
                .miniz = buildMiniz(&ctx, &native_target_cfg),
            });
        };

        if (builtin.target.os.tag != .windows) {
            for (targets.items) |target| {
                if (target.result.os.tag == .windows) {
                    const warn = std_extras.addWarn(b, "building Windows release on a non-Windows host, codesigning will be skipped");
                    top_level_steps.build_release.dependOn(&warn.step);
                    break;
                }
            }
        }

        for (artifacts_list, 0..) |artifacts, i| {
            const install_steps = release_artifacts.makeRelease(
                b,
                archiver,
                ctx.floe_version,
                targets.items[i].result,
                artifacts,
            );
            top_level_steps.build_release.dependOn(install_steps);
        }
    }

    // Docs generator
    {
        const docs_generator = blk: {
            if (ctx.native_docs_generator) |d| break :blk d;

            const native_target_cfg = TargetConfig.create(&ctx, b.graph.host, &options);
            break :blk buildDocsGenerator(&ctx, &native_target_cfg, .{
                .shared = buildShared(&ctx, &native_target_cfg, .{
                    .dr_wav = buildDrWav(&ctx, &native_target_cfg),
                    .flac = buildFlac(&ctx, &native_target_cfg),
                    .xxhash = buildXxhash(&ctx, &native_target_cfg),
                    .base = buildBase(&ctx, &native_target_cfg, .{
                        .stb_sprintf = buildStbSprintf(&ctx, &native_target_cfg),
                        .debug_info_lib = buildDebugInfo(&ctx, &native_target_cfg),
                        .zig_std = buildZigStd(&ctx, &native_target_cfg),
                        .tracy = buildTracy(&ctx, &native_target_cfg),
                    }),
                    .miniz = buildMiniz(&ctx, &native_target_cfg),
                }),
            });
        };

        // Run the docs generator. It takes no args but outputs JSON to stdout.
        {
            const run = std.Build.Step.Run.create(b, b.fmt("run {s}", .{docs_generator.name}));
            run.addFileArg2(docs_generator.getEmittedBin(), .{});

            const copy = b.addUpdateSourceFiles();
            copy.addCopyFileToSource(run.captureStdOut(.{}), "website/static/generated-data.json");
            top_level_steps.website_gen.dependOn(&copy.step);
        }

        // Distortion norm table generator
        {
            const native_target_cfg = TargetConfig.create(&ctx, b.graph.host, &options);
            const distortion_table_generator = buildDistortionTableGenerator(&ctx, &native_target_cfg, .{
                .shared = buildShared(&ctx, &native_target_cfg, .{
                    .dr_wav = buildDrWav(&ctx, &native_target_cfg),
                    .flac = buildFlac(&ctx, &native_target_cfg),
                    .xxhash = buildXxhash(&ctx, &native_target_cfg),
                    .base = buildBase(&ctx, &native_target_cfg, .{
                        .stb_sprintf = buildStbSprintf(&ctx, &native_target_cfg),
                        .debug_info_lib = buildDebugInfo(&ctx, &native_target_cfg),
                        .zig_std = buildZigStd(&ctx, &native_target_cfg),
                        .tracy = buildTracy(&ctx, &native_target_cfg),
                    }),
                    .miniz = buildMiniz(&ctx, &native_target_cfg),
                }),
            });

            // Run the generator. It takes no args but outputs the header source to stdout.
            const run = std.Build.Step.Run.create(b, b.fmt("run {s}", .{distortion_table_generator.name}));
            run.addFileArg2(distortion_table_generator.getEmittedBin(), .{});

            const copy = b.addUpdateSourceFiles();
            copy.addCopyFileToSource(run.captureStdOut(.{}), "src/plugin/dsp/distortion_norm_table.hpp");
            top_level_steps.gen_distortion_table.dependOn(&copy.step);
        }

        const npm_install = b.addSystemCommand(&.{ "npm", "install" });
        npm_install.setCwd(b.path("website"));
        npm_install.expectExitCode(0);
        npm_install.has_side_effects = true;

        // Build the site for production
        {
            const create_api = blk: {
                const latest_release_args = [_][]const u8{
                    "gh", "release", "list", "--limit", "1", "--json", "tagName", "--jq", ".[].tagName",
                };
                const latest_stable = b.addSystemCommand(
                    latest_release_args ++ &[_][]const u8{"--exclude-pre-releases"},
                ).captureStdOut(.{});
                const latest_edge = b.addSystemCommand(&latest_release_args).captureStdOut(.{});

                const run = std_extras.addStepCmd(b, "website-api-version");
                run.addArg("website/static/api/v1/version");
                run.addFileArg2(latest_stable, .{});
                run.addFileArg2(latest_edge, .{});
                run.has_side_effects = true;
                break :blk run;
            };

            const run = std_extras.createCommandWithStdoutToStderr(b, builtin.target, "run docusaurus build");
            run.addArgs(&.{ "npm", "run", "build" });
            run.setCwd(b.path("website"));
            run.step.dependOn(top_level_steps.website_gen);
            run.step.dependOn(&npm_install.step);
            run.step.dependOn(&create_api.step);
            run.expectExitCode(0);
            top_level_steps.website_build.dependOn(&run.step);
        }

        // Start the website locally
        {
            const run = std_extras.createCommandWithStdoutToStderr(b, builtin.target, "run docusaurus start");
            run.addArgs(&.{ "npm", "run", "start" });
            run.setCwd(b.path("website"));
            run.step.dependOn(top_level_steps.website_gen);
            run.step.dependOn(&npm_install.step);

            top_level_steps.website_dev.dependOn(&run.step);
        }

        {
            const run = std_extras.createCommandWithStdoutToStderr(b, builtin.target, "upload website assets");
            run.addArgs(&.{ "node", "scripts/upload-assets.mjs" });
            run.setCwd(b.path("website"));
            run.expectExitCode(0);
            top_level_steps.website_upload_assets.dependOn(&run.step);
        }

        // Generate the user manual. No cwd is set so that relative paths in the forwarded args
        // resolve from where zig build was invoked.
        {
            const run = std_extras.createCommandWithStdoutToStderr(b, builtin.target, "generate manual");
            run.addArg("node");
            run.addFileArg2(b.path("website/scripts/generate-manual.mjs"), .{});
            if (options.screenshot_presets != null) {
                run.addArg("--screenshots-dir");
                run.addDirectoryArg2(b.path(manual_screenshots_dir), .{ .make_absolute = true });
                run.step.dependOn(top_level_steps.gen_doc_screenshots);
            }
            run.addPassthruArgs();
            run.step.dependOn(top_level_steps.website_gen);
            run.step.dependOn(&npm_install.step);
            run.expectExitCode(0);
            run.has_side_effects = true;
            top_level_steps.generate_manual.dependOn(&run.step);
        }
    }

    // Regenerate the Nix expression for the Zig dependencies.
    {
        const run = b.addSystemCommand(&.{ "zon2nix", "--17", "build.zig.zon", "--nix", "build.zig.zon.nix" });
        // zon2nix panics when the global cache dir is relative, as it is in our dev shell.
        run.removeEnvironmentVariable("ZIG_GLOBAL_CACHE_DIR");
        run.expectExitCode(0);
        top_level_steps.zon2nix.dependOn(&run.step);
    }
}

// Wraps the precompiled header in a real object file, since Zig passes it through the linker like any other object.
const pch_format_flags = [_][]const u8{ "-Xclang", "-fmodule-format=obj" };

const PrecompiledHeader = struct {
    step: *std.Build.Step,
    path: []const u8, // Absolute since it's passed to clang.

    // Clang reports the headers inside a precompiled header as dependencies of the file being compiled, so Zig still
    // recompiles the right files when a header changes.
    fn addTo(self: PrecompiledHeader, b: *std.Build, lib: *std.Build.Step.Compile, flags: []const []const u8) []const []const u8 {
        lib.step.dependOn(self.step);
        return std.mem.concat(b.allocator, []const u8, &.{ flags, &pch_format_flags, &.{ "-include-pch", self.path } }) catch @panic("OOM");
    }
};

// Zig's build system doesn't support precompiled headers. Instead, we compile the header as if it were a source file so
// that it gets the same target flags as the files that will use it, but tell clang to emit a precompiled header rather
// than an object file. Flags can't refer to a path in Zig's cache, so we copy it to a path that's known upfront.
fn buildFoundationPch(ctx: *const BuildContext, cfg: *const TargetConfig) ?PrecompiledHeader {
    if (!ctx.precompiled_headers) return null;

    const obj = ctx.b.addObject(.{
        .name = "foundation_pch",
        .root_module = ctx.b.createModule(cfg.module_options),
    });
    var flags = FlagsBuilder.init(ctx, cfg, .{
        .all_warnings = true,
        .ubsan = true,
        .cpp = true,
    });
    flags.addFlags(&pch_format_flags);
    flags.addFlags(&.{
        "-Xclang", "-emit-pch",
        // Zig decides what's out-of-date using file contents. Clang would additionally reject the precompiled header if a
        // file's modification time changed, which happens when switching git branches.
        "-Xclang", "-fno-pch-timestamp",
    });
    obj.root_module.addCSourceFile(.{
        .file = ctx.b.path("src/base/foundation/foundation.hpp"),
        .flags = flags.flags.items,
        .language = .cpp,
    });
    obj.root_module.addConfigHeader(cfg.floe_config_h);
    obj.root_module.link_libcpp = true;
    applyUniversalSettings(ctx, obj);
    obj.rdynamic = false; // the linker rejects it for objects
    obj.link_gc_sections = false; // nothing references the section holding the precompiled header

    const path = ctx.b.pathJoin(&.{ cfg.precompiled_headers_dir, "foundation.pch" });
    const copy = ctx.b.addUpdateSourceFiles();
    copy.addCopyFileToSource(obj.getEmittedBin(), path);
    return .{ .step = &copy.step, .path = std_extras.pathFromRoot(ctx.b, path) };
}

fn buildStbSprintf(ctx: *const BuildContext, cfg: *const TargetConfig) *std.Build.Step.Compile {
    const obj = ctx.b.addObject(.{
        .name = "stb_sprintf",
        .root_module = ctx.b.createModule(cfg.module_options),
    });
    obj.root_module.addCSourceFile(.{
        .file = ctx.b.path("third_party_libs/stb_sprintf.c"),
        .flags = FlagsBuilder.init(ctx, cfg, .{
            .gen_cdb_fragments = true,
        }).flags.items,
    });
    obj.root_module.addIncludePath(ctx.dep_stb_sprintf.path(""));
    return obj;
}

fn buildXxhash(ctx: *const BuildContext, cfg: *const TargetConfig) *std.Build.Step.Compile {
    const obj = ctx.b.addObject(.{
        .name = "xxhash",
        .root_module = ctx.b.createModule(cfg.module_options),
    });
    obj.root_module.addCSourceFile(.{
        .file = ctx.dep_xxhash.path("xxhash.c"),
        .flags = FlagsBuilder.init(ctx, cfg, .{
            .gen_cdb_fragments = true,
        }).flags.items,
    });
    obj.root_module.link_libc = true;
    return obj;
}

fn buildTracy(ctx: *const BuildContext, cfg: *const TargetConfig) *std.Build.Step.Compile {
    const lib = ctx.b.addLibrary(.{
        .linkage = .static,
        .name = "tracy",
        .root_module = ctx.b.createModule(cfg.module_options),
    });
    lib.root_module.addCSourceFile(.{
        .file = ctx.dep_tracy.path("public/TracyClient.cpp"),
        .flags = FlagsBuilder.init(ctx, cfg, .{
            .gen_cdb_fragments = true,
        }).flags.items,
    });

    switch (cfg.target.os.tag) {
        .windows => {
            lib.root_module.linkSystemLibrary("ws2_32", .{});
            lib.root_module.linkSystemLibrary("secur32", .{});
        },
        .macos => {},
        .linux => {},
        else => {
            unreachable;
        },
    }
    lib.root_module.link_libcpp = true;
    applyUniversalSettings(ctx, lib);

    return lib;
}

fn buildVitfx(ctx: *const BuildContext, cfg: *const TargetConfig) *std.Build.Step.Compile {
    const lib = ctx.b.addLibrary(.{
        .linkage = .static,
        .name = "vitfx",
        .root_module = ctx.b.createModule(cfg.module_options),
    });
    const path = "third_party_libs/vitfx";
    lib.root_module.addCSourceFiles(.{
        .root = ctx.b.path(path),
        .files = &.{
            "unity.cpp",
        },
        .flags = FlagsBuilder.init(ctx, cfg, .{
            .gen_cdb_fragments = true,
        }).flags.items,
    });
    lib.root_module.addIncludePath(ctx.b.path(path ++ "/src/synthesis"));
    lib.root_module.addIncludePath(ctx.b.path(path ++ "/src/synthesis/framework"));
    lib.root_module.addIncludePath(ctx.b.path(path ++ "/src/synthesis/filters"));
    lib.root_module.addIncludePath(ctx.b.path(path ++ "/src/synthesis/lookups"));
    lib.root_module.addIncludePath(ctx.b.path(path ++ "/src/common"));
    lib.root_module.link_libcpp = true;

    lib.root_module.addIncludePath(ctx.dep_tracy.path("public"));

    return lib;
}

fn buildPugl(ctx: *const BuildContext, cfg: *const TargetConfig) *std.Build.Step.Compile {
    const lib = ctx.b.addLibrary(.{
        .linkage = .static,
        .name = "pugl",
        .root_module = ctx.b.createModule(cfg.module_options),
    });
    const src_path = ctx.dep_pugl.path("src");
    const pugl_ver_hash = std.hash.Fnv1a_32.hash(ctx.dep_pugl.builder.pkg_hash);

    const pugl_flags = FlagsBuilder.init(ctx, cfg, .{
        .gen_cdb_fragments = true,
        .minimise_windows = false,
    }).flags.items;

    lib.root_module.addCSourceFiles(.{
        .root = src_path,
        .files = &.{
            "common.c",
            "internal.c",
            "internal.c",
        },
        .flags = pugl_flags,
    });

    switch (cfg.target.os.tag) {
        .windows => {
            lib.root_module.addCSourceFiles(.{
                .root = src_path,
                .files = &.{
                    "win.c",
                    "win_stub.c",
                },
                .flags = pugl_flags,
            });
            lib.root_module.linkSystemLibrary("opengl32", .{});
            lib.root_module.linkSystemLibrary("gdi32", .{});
            lib.root_module.linkSystemLibrary("dwmapi", .{});
        },
        .macos => {
            lib.root_module.addCSourceFiles(.{
                .root = src_path,
                .files = &.{
                    "mac.m",
                    "mac_gl.m",
                    "mac_stub.m",
                },
                .flags = pugl_flags,
            });
            lib.root_module.addCMacro("PuglWindow", ctx.b.fmt("PuglWindow{d}", .{pugl_ver_hash}));
            lib.root_module.addCMacro("PuglWindowDelegate", ctx.b.fmt("PuglWindowDelegate{d}", .{pugl_ver_hash}));
            lib.root_module.addCMacro("PuglWrapperView", ctx.b.fmt("PuglWrapperView{d}", .{pugl_ver_hash}));
            lib.root_module.addCMacro("PuglOpenGLView", ctx.b.fmt("PuglOpenGLView{d}", .{pugl_ver_hash}));

            lib.root_module.linkFramework("OpenGL", .{});
            lib.root_module.linkFramework("CoreVideo", .{});
        },
        .linux => {
            lib.root_module.addCSourceFiles(.{
                .root = src_path,
                .files = &[_][]const u8{
                    "x11.c",
                    "x11_stub.c",
                    "x11_gl.c",
                },
                .flags = pugl_flags,
            });
            lib.root_module.addCMacro("USE_XRANDR", "0");
            lib.root_module.addCMacro("USE_XSYNC", "1");
            lib.root_module.addCMacro("USE_XCURSOR", "1");

            lib.root_module.linkSystemLibrary("gl", .{ .use_pkg_config = linux_use_pkg_config });
            lib.root_module.linkSystemLibrary("glx", .{ .use_pkg_config = linux_use_pkg_config });
            lib.root_module.linkSystemLibrary("x11", .{ .use_pkg_config = linux_use_pkg_config });
            lib.root_module.linkSystemLibrary("xcursor", .{ .use_pkg_config = linux_use_pkg_config });
            lib.root_module.linkSystemLibrary("xext", .{ .use_pkg_config = linux_use_pkg_config });
        },
        else => {},
    }

    lib.root_module.addCMacro("PUGL_DISABLE_DEPRECATED", "1");
    lib.root_module.addCMacro("PUGL_STATIC", "1");

    applyUniversalSettings(ctx, lib);

    return lib;
}

fn buildDebugInfo(ctx: *const BuildContext, cfg: *const TargetConfig) *std.Build.Step.Compile {
    var opts = cfg.module_options;
    // Loading the debug info parses every DWARF unit in the binary. That takes seconds unoptimised, or minutes
    // under Valgrind, and it happens each time a Floe binary or plugin is loaded.
    if (opts.optimize == .debug) opts.optimize = .safe;
    opts.root_source_file = ctx.b.path("src/base/diagnostics/debug_info.zig");
    const lib = ctx.b.addObject(.{
        .name = "debug_info_lib",
        .root_module = ctx.b.createModule(opts),
    });
    lib.root_module.link_libc = true; // Means better debug info on Linux
    lib.root_module.addImport("c", translateC(ctx, cfg, ctx.b.path("src/base/diagnostics/debug_info.h")));
    return lib;
}

// A module of Zig declarations for a C header. Import it as "c".
fn translateC(ctx: *const BuildContext, cfg: *const TargetConfig, header: std.Build.LazyPath) *std.Build.Module {
    return ctx.b.addTranslateC(.{
        .root_source_file = header,
        .target = cfg.resolved_target,
        .optimize = ctx.optimise,
    }).createModule();
}

fn buildZigStd(ctx: *const BuildContext, cfg: *const TargetConfig) *std.Build.Step.Compile {
    var opts = cfg.module_options;
    opts.root_source_file = ctx.b.path("src/base/foundation/zig_std/zig_std.zig");
    const lib = ctx.b.addObject(.{
        .name = "zig_std",
        .root_module = ctx.b.createModule(opts),
    });
    lib.root_module.link_libc = true;
    return lib;
}

// IMPROVE: does this need to be a library? is foundation/os/plugin all linked together?
fn buildBase(ctx: *const BuildContext, cfg: *const TargetConfig, deps: struct {
    stb_sprintf: *std.Build.Step.Compile,
    debug_info_lib: *std.Build.Step.Compile,
    zig_std: *std.Build.Step.Compile,
    tracy: *std.Build.Step.Compile,
    foundation_pch: ?PrecompiledHeader = null,
}) *std.Build.Step.Compile {
    const lib = ctx.b.addLibrary(.{
        .linkage = .static,
        .name = "base",
        .root_module = ctx.b.createModule(cfg.module_options),
    });

    const common_source_files = .{
        "src/base/diagnostics/debug.cpp",
        "src/base/cli/cli_arg_parse.cpp",
        "src/base/diagnostics/leak_detecting_allocator.cpp",
        "src/base/foundation/container/no_hash.cpp",
        "src/base/testing/test_framework.cpp",
        "src/base/testing/benchmark_framework.cpp",
        "src/base/diagnostics/logger.cpp",
        "src/base/foundation/utils/format.cpp",
        "src/base/foundation/utils/string.cpp",
        "src/base/json/json_reader.cpp",
        "src/base/json/json_writer.cpp",
        "src/base/os/filesystem.cpp",
        "src/base/os/misc.cpp",
        "src/base/os/web.cpp",
        "src/base/os/threading.cpp",
        "src/base/threading/error_notifications.cpp",
        "src/base/threading/thread_pool.cpp",
    };

    const unix_source_files = .{
        "src/base/os/filesystem_unix.cpp",
        "src/base/os/misc_unix.cpp",
        "src/base/os/threading_pthread.cpp",
    };

    const windows_source_files = .{
        "src/base/os/filesystem_windows.cpp",
        "src/base/os/misc_windows.cpp",
        "src/base/os/threading_windows.cpp",
        "src/base/os/web_windows.cpp",
    };

    const macos_source_files = .{
        "src/base/os/filesystem_mac.mm",
        "src/base/os/misc_mac.mm",
        "src/base/os/threading_mac.cpp",
        "src/base/os/web_mac.mm",
    };

    const linux_source_files = .{
        "src/base/os/filesystem_linux.cpp",
        "src/base/os/misc_linux.cpp",
        "src/base/os/threading_linux.cpp",
        "src/base/os/web_linux.cpp",
    };

    const library_flags = blk: {
        const flags = FlagsBuilder.init(ctx, cfg, .{
            .all_warnings = true,
            .ubsan = true,
            .cpp = true,
            .gen_cdb_fragments = true,
        }).flags.items;
        break :blk if (deps.foundation_pch) |pch| pch.addTo(ctx.b, lib, flags) else flags;
    };

    switch (cfg.target.os.tag) {
        .windows => {
            lib.root_module.addCSourceFiles(.{
                .files = &windows_source_files,
                .flags = library_flags,
            });
            lib.root_module.linkSystemLibrary("dbghelp", .{});
            lib.root_module.linkSystemLibrary("shlwapi", .{});
            lib.root_module.linkSystemLibrary("ole32", .{});
            lib.root_module.linkSystemLibrary("crypt32", .{});
            lib.root_module.linkSystemLibrary("uuid", .{});
            lib.root_module.linkSystemLibrary("winhttp", .{});

            // synchronization.lib (https://github.com/ziglang/zig/issues/14919)
            lib.root_module.linkSystemLibrary("api-ms-win-core-synch-l1-2-0", .{});
        },
        .macos => {
            lib.root_module.addCSourceFiles(.{
                .files = &unix_source_files,
                .flags = library_flags,
            });
            lib.root_module.addCSourceFiles(.{
                .files = &macos_source_files,
                .flags = FlagsBuilder.init(ctx, cfg, .{
                    .all_warnings = true,
                    .ubsan = true,
                    .objcpp = true,
                    .gen_cdb_fragments = true,
                }).flags.items,
            });
            lib.root_module.linkFramework("Cocoa", .{});
            lib.root_module.linkFramework("CoreFoundation", .{});
            lib.root_module.linkFramework("AppKit", .{});
        },
        .linux => {
            lib.root_module.addCSourceFiles(.{ .files = &unix_source_files, .flags = library_flags });
            lib.root_module.addCSourceFiles(.{ .files = &linux_source_files, .flags = library_flags });
            lib.root_module.linkSystemLibrary("libcurl", .{ .use_pkg_config = linux_use_pkg_config });
        },
        else => {
            unreachable;
        },
    }

    lib.root_module.addCSourceFiles(.{ .files = &common_source_files, .flags = library_flags });
    lib.root_module.addConfigHeader(cfg.floe_config_h);
    lib.root_module.link_libc = true;
    lib.root_module.linkLibrary(deps.tracy);
    lib.root_module.addObject(deps.debug_info_lib);
    lib.root_module.addObject(deps.zig_std);
    lib.root_module.addObject(deps.stb_sprintf);
    applyUniversalSettings(ctx, lib);

    return lib;
}

fn buildStbImage(ctx: *const BuildContext, cfg: *const TargetConfig) *std.Build.Step.Compile {
    const obj = ctx.b.addObject(.{
        .name = "stb_image",
        .root_module = ctx.b.createModule(cfg.module_options),
    });
    obj.root_module.addCSourceFile(.{
        .file = ctx.b.path("third_party_libs/stb_image_impls.c"),
        .flags = FlagsBuilder.init(ctx, cfg, .{
            .gen_cdb_fragments = true,
        }).flags.items,
    });
    obj.root_module.addIncludePath(ctx.dep_stb.path(""));
    obj.root_module.link_libc = true;
    return obj;
}

fn buildDrWav(ctx: *const BuildContext, cfg: *const TargetConfig) *std.Build.Step.Compile {
    const obj = ctx.b.addObject(.{
        .name = "dr_wav",
        .root_module = ctx.b.createModule(cfg.module_options),
    });
    obj.root_module.addCSourceFile(
        .{
            .file = ctx.b.path("third_party_libs/dr_wav_implementation.c"),
            .flags = FlagsBuilder.init(ctx, cfg, .{
                .gen_cdb_fragments = true,
            }).flags.items,
        },
    );
    obj.root_module.addIncludePath(ctx.dep_dr_libs.path(""));
    obj.root_module.link_libc = true;
    return obj;
}

fn buildMiniz(ctx: *const BuildContext, cfg: *const TargetConfig) *std.Build.Step.Compile {
    const lib = ctx.b.addLibrary(.{
        .linkage = .static,
        .name = "miniz",
        .root_module = ctx.b.createModule(cfg.module_options),
    });
    lib.root_module.addCSourceFiles(.{
        .root = ctx.dep_miniz.path(""),
        .files = &.{
            "miniz.c",
            "miniz_tdef.c",
            "miniz_tinfl.c",
            "miniz_zip.c",
        },
        .flags = FlagsBuilder.init(ctx, cfg, .{
            .gen_cdb_fragments = true,
        }).flags.items,
    });
    lib.root_module.addIncludePath(ctx.dep_miniz.path(""));
    lib.root_module.link_libc = true;
    lib.root_module.addIncludePath(ctx.b.path("third_party_libs/miniz"));

    return lib;
}

fn buildArchiver(ctx: *const BuildContext, cfg: *const TargetConfig, deps: struct {
    miniz: *std.Build.Step.Compile,
}) *std.Build.Step.Compile {
    var opts = cfg.module_options;
    opts.root_source_file = ctx.b.path("src/build/archiver.zig");
    const exe = ctx.b.addExecutable(.{
        .name = "archiver",
        .root_module = ctx.b.createModule(opts),
    });
    exe.root_module.linkLibrary(deps.miniz);
    exe.root_module.link_libc = true;
    exe.root_module.addImport("c", blk: {
        const translate_c = ctx.b.addTranslateC(.{
            .root_source_file = ctx.dep_miniz.path("miniz.h"),
            .target = cfg.resolved_target,
            .optimize = ctx.optimise,
        });
        translate_c.addIncludePath(ctx.dep_miniz.path(""));
        translate_c.addIncludePath(ctx.b.path("third_party_libs/miniz"));
        break :blk translate_c.createModule();
    });
    applyUniversalSettings(ctx, exe);

    return exe;
}

fn buildFlac(ctx: *const BuildContext, cfg: *const TargetConfig) *std.Build.Step.Compile {
    const lib = ctx.b.addLibrary(.{
        .linkage = .static,
        .name = "flac",
        .root_module = ctx.b.createModule(cfg.module_options),
    });
    const flags = FlagsBuilder.init(ctx, cfg, .{
        .gen_cdb_fragments = true,
    }).flags.items;

    lib.root_module.addCSourceFiles(.{
        .root = ctx.dep_flac.path("src/libFLAC"),
        .files = &.{
            "bitmath.c",
            "bitreader.c",
            "bitwriter.c",
            "cpu.c",
            "crc.c",
            "fixed.c",
            "fixed_intrin_sse2.c",
            "fixed_intrin_ssse3.c",
            "fixed_intrin_sse42.c",
            "fixed_intrin_avx2.c",
            "float.c",
            "format.c",
            "lpc.c",
            "lpc_intrin_neon.c",
            "lpc_intrin_sse2.c",
            "lpc_intrin_sse41.c",
            "lpc_intrin_avx2.c",
            "lpc_intrin_fma.c",
            "md5.c",
            "memory.c",
            "metadata_iterators.c",
            "metadata_object.c",
            "stream_decoder.c",
            "stream_encoder.c",
            "stream_encoder_intrin_sse2.c",
            "stream_encoder_intrin_ssse3.c",
            "stream_encoder_intrin_avx2.c",
            "stream_encoder_framing.c",
            "window.c",
        },
        .flags = flags,
    });

    const config_header = ctx.b.addConfigHeader(
        .{
            .style = .{ .cmake = ctx.dep_flac.path("config.cmake.h.in") },
            .include_path = "config.h",
        },
        .{
            .CPU_IS_BIG_ENDIAN = cfg.target.cpu.arch.endian() == .big,
            .ENABLE_64_BIT_WORDS = cfg.target.ptrBitWidth() == 64,
            .FLAC__ALIGN_MALLOC_DATA = cfg.target.cpu.arch.isX86(),
            .FLAC__CPU_ARM64 = cfg.target.cpu.arch.isAARCH64(),
            .FLAC__HAS_X86INTRIN = cfg.target.cpu.arch.isX86(),
            .WITH_AVX = cfg.target.cpu.arch.isX86(),
            .FLAC__SYS_DARWIN = cfg.target.os.tag == .macos,
            .FLAC__SYS_LINUX = cfg.target.os.tag == .linux,
            .HAVE_BYTESWAP_H = cfg.target.os.tag == .linux,
            .HAVE_CPUID_H = cfg.target.cpu.arch.isX86(),
            .HAVE_FSEEKO = true,
            .HAVE_ICONV = cfg.target.os.tag != .windows,
            .HAVE_INTTYPES_H = true,
            .HAVE_MEMORY_H = true,
            .HAVE_STDINT_H = true,
            .HAVE_STRING_H = true,
            .HAVE_STDLIB_H = true,
            .HAVE_TYPEOF = true,
            .HAVE_UNISTD_H = true,
            .GIT_COMMIT_DATE = "",
            .GIT_COMMIT_HASH = "",
            .GIT_COMMIT_TAG = "",
            .PROJECT_VERSION = "1.0.0",
        },
    );

    lib.root_module.link_libc = true;
    lib.root_module.addCMacro("HAVE_CONFIG_H", "");
    lib.root_module.addConfigHeader(config_header);
    lib.root_module.addIncludePath(ctx.dep_flac.path("include"));
    lib.root_module.addIncludePath(ctx.dep_flac.path("src/libFLAC/include"));
    if (cfg.target.os.tag == .windows) {
        lib.root_module.addCMacro("FLAC__NO_DLL", "");
        lib.root_module.addCSourceFile(.{
            .file = ctx.dep_flac.path("src/share/win_utf8_io/win_utf8_io.c"),
            .flags = flags,
        });
    }

    return lib;
}

fn bgfxFlags(ctx: *const BuildContext, cfg: *const TargetConfig) []const []const u8 {
    var flags_builder: FlagsBuilder = FlagsBuilder.init(ctx, cfg, .{
        .ubsan = false,
        .gen_cdb_fragments = true,
    });
    flags_builder.addFlags(&[_][]const u8{
        ctx.b.fmt("-DBX_CONFIG_DEBUG={}", .{@intFromBool(ctx.build_mode == .development)}),
        "-std=c++20",
        "-fno-sanitize=all",
        "-Wno-date-time",
        "-fno-strict-aliasing",
        "-fno-exceptions",
        "-fno-rtti",
        "-Wno-tautological-constant-compare",
        "-DBGFX_CONFIG_MULTITHREADED=1",
        "-DBGFX_CONFIG_PROFILER=1", // the profiler callbacks tell us when a frame is finished
        "-DBIMG_DECODE_ASTC=0", // we don't use ASTC textures and astc-encoder is slow to compile
        switch (cfg.bgfx_api) {
            .vulkan => "-DBGFX_CONFIG_RENDERER_VULKAN=1",
            .metal => "-DBGFX_CONFIG_RENDERER_METAL=1",
            .direct3d11 => "-DBGFX_CONFIG_RENDERER_DIRECT3D11=1",
        },
    });
    return flags_builder.flags.items;
}

fn buildBx(ctx: *const BuildContext, cfg: *const TargetConfig) *std.Build.Step.Compile {
    const lib = ctx.b.addLibrary(.{
        .linkage = .static,
        .name = "bx",
        .root_module = ctx.b.createModule(cfg.module_options),
    });
    lib.root_module.addCSourceFile(.{
        .file = ctx.dep_bx.path("src/amalgamated.cpp"),
        .flags = bgfxFlags(ctx, cfg),
    });
    lib.root_module.addIncludePath(ctx.dep_bx.path("include"));
    lib.root_module.addIncludePath(ctx.dep_bx.path("3rdparty"));
    switch (cfg.target.os.tag) {
        .macos => {
            lib.root_module.linkFramework("CoreFoundation", .{});
            lib.root_module.linkFramework("Foundation", .{});
            lib.root_module.addIncludePath(ctx.dep_bx.path("include/compat/osx"));
        },
        .windows => {
            lib.root_module.linkSystemLibrary("gdi32", .{});
            lib.root_module.addIncludePath(ctx.dep_bx.path("include/compat/mingw"));
        },
        .linux => {
            lib.root_module.addIncludePath(ctx.dep_bx.path("include/compat/linux"));
        },
        else => {},
    }
    lib.root_module.link_libcpp = true;
    applyUniversalSettings(ctx, lib);
    return lib;
}

fn buildBimg(ctx: *const BuildContext, cfg: *const TargetConfig, deps: struct {
    bx: *std.Build.Step.Compile,
}) *std.Build.Step.Compile {
    const lib = ctx.b.addLibrary(.{
        .linkage = .static,
        .name = "bimg",
        .root_module = ctx.b.createModule(cfg.module_options),
    });

    const flags = bgfxFlags(ctx, cfg);

    lib.root_module.addCSourceFiles(.{
        .root = ctx.dep_bimg.path("src"),
        .files = &.{
            "image.cpp",
            "image_gnf.cpp",
        },
        .flags = flags,
    });

    lib.root_module.linkLibrary(deps.bx);
    lib.root_module.addIncludePath(ctx.dep_bx.path("include"));
    lib.root_module.addIncludePath(ctx.dep_bx.path("3rdparty"));
    lib.root_module.addIncludePath(ctx.dep_bimg.path("include"));
    lib.root_module.addIncludePath(ctx.dep_bimg.path("3rdparty"));
    lib.root_module.addIncludePath(ctx.dep_bimg.path("3rdparty/astc-encoder/include"));
    lib.root_module.link_libcpp = true;
    applyUniversalSettings(ctx, lib);

    return lib;
}

fn buildBgfx(ctx: *const BuildContext, cfg: *const TargetConfig, deps: struct {
    bx: *std.Build.Step.Compile,
    bimg: *std.Build.Step.Compile,
}) *std.Build.Step.Compile {
    const flags = bgfxFlags(ctx, cfg);

    const lib = ctx.b.addLibrary(.{
        .linkage = .static,
        .name = "bgfx",
        .root_module = ctx.b.createModule(cfg.module_options),
    });

    lib.root_module.addCSourceFile(.{
        .file = ctx.dep_bgfx.path(
            if (cfg.target.os.tag == .macos) "src/amalgamated.mm" else "src/amalgamated.cpp",
        ),
        .flags = flags,
    });

    switch (cfg.target.os.tag) {
        .linux => {
            lib.root_module.linkSystemLibrary("x11", .{ .use_pkg_config = linux_use_pkg_config });
            lib.root_module.linkSystemLibrary("xcb", .{ .use_pkg_config = linux_use_pkg_config });
            lib.root_module.linkSystemLibrary("vulkan", .{ .use_pkg_config = linux_use_pkg_config });
        },
        .windows => {
            lib.root_module.addIncludePath(ctx.dep_bgfx.path("3rdparty/directx-headers/include/directx"));
        },
        .macos => {
            lib.root_module.linkFramework("QuartzCore", .{});
            lib.root_module.linkFramework("IOKit", .{});
            lib.root_module.linkFramework("Metal", .{});
            lib.root_module.linkFramework("OpenGL", .{});
            lib.root_module.linkFramework("Cocoa", .{});
        },
        else => {},
    }

    lib.root_module.linkLibrary(deps.bx);
    lib.root_module.linkLibrary(deps.bimg);
    lib.root_module.addIncludePath(ctx.dep_bx.path("include"));
    lib.root_module.addIncludePath(ctx.dep_bimg.path("include"));
    lib.root_module.addIncludePath(ctx.dep_bgfx.path("include"));
    lib.root_module.addIncludePath(ctx.dep_bgfx.path("3rdparty"));
    lib.root_module.addIncludePath(ctx.dep_bgfx.path("3rdparty/khronos"));
    applyUniversalSettings(ctx, lib);
    return lib;
}

fn buildFftConvolver(ctx: *const BuildContext, cfg: *const TargetConfig) *std.Build.Step.Compile {
    const lib = ctx.b.addLibrary(.{
        .linkage = .static,
        .name = "fftconvolver",
        .root_module = ctx.b.createModule(cfg.module_options),
    });
    var flags_builder: FlagsBuilder = FlagsBuilder.init(ctx, cfg, .{
        .gen_cdb_fragments = true,
    });
    if (cfg.target.os.tag == .macos) {
        lib.root_module.linkFramework("Accelerate", .{});
        flags_builder.addFlag("-DAUDIOFFT_APPLE_ACCELERATE");
        flags_builder.addFlag("-ObjC++");
    } else {
        lib.root_module.addCSourceFile(.{
            .file = ctx.dep_pffft.path("pffft.c"),
            .flags = FlagsBuilder.init(ctx, cfg, .{
                .gen_cdb_fragments = true,
            }).flags.items,
        });
        flags_builder.addFlag("-DAUDIOFFT_PFFFT");
    }

    lib.root_module.addCSourceFiles(.{
        .files = &.{
            "third_party_libs/FFTConvolver/AudioFFT.cpp",
            "third_party_libs/FFTConvolver/FFTConvolver.cpp",
            "third_party_libs/FFTConvolver/TwoStageFFTConvolver.cpp",
            "third_party_libs/FFTConvolver/Utilities.cpp",
            "third_party_libs/FFTConvolver/wrapper.cpp",
        },
        .flags = flags_builder.flags.items,
    });
    lib.root_module.link_libcpp = true;
    lib.root_module.addIncludePath(ctx.dep_pffft.path(""));
    applyUniversalSettings(ctx, lib);

    return lib;
}

fn buildShared(ctx: *const BuildContext, cfg: *const TargetConfig, deps: struct {
    dr_wav: *std.Build.Step.Compile,
    flac: *std.Build.Step.Compile,
    xxhash: *std.Build.Step.Compile,
    base: *std.Build.Step.Compile,
    miniz: *std.Build.Step.Compile,
    foundation_pch: ?PrecompiledHeader = null,
}) *std.Build.Step.Compile {
    const lua = blk2: {
        const lib = ctx.b.addLibrary(.{
            .linkage = .static,
            .name = "lua",
            .root_module = ctx.b.createModule(.{
                .target = cfg.resolved_target,
                .optimize = ctx.optimise,
            }),
        });
        const flags = [_][]const u8{
            switch (cfg.target.os.tag) {
                .linux => "-DLUA_USE_LINUX",
                .macos => "-DLUA_USE_MACOSX",
                .windows => "-DLUA_USE_WINDOWS",
                else => "-DLUA_USE_POSIX",
            },
            if (ctx.optimise == .debug) "-DLUA_USE_APICHECK" else "",
        };

        // compile as C++ so it uses exceptions instead of setjmp/longjmp. we use try/catch when handling lua
        lib.root_module.addCSourceFile(.{
            .file = ctx.b.path("third_party_libs/lua.cpp"),
            .flags = &flags,
        });
        lib.root_module.addIncludePath(ctx.dep_lua.path(""));
        lib.root_module.link_libc = true;

        break :blk2 lib;
    };

    const src_root = ctx.b.path("src/shared");

    const lib = ctx.b.addLibrary(.{
        .linkage = .static,
        .name = "shared",
        .root_module = ctx.b.createModule(cfg.module_options),
    });
    lib.root_module.addCSourceFiles(.{
        .root = src_root,
        .files = &.{
            "audio/audio_utils.cpp",
            "app/autosave.cpp",
            "packages/checksum_crc32_file.cpp",
            "app/common_errors.cpp",
            "packages/encrypted_package.cpp",
            "descriptors/param_descriptors.cpp",
            "app/error_reporting.cpp",
            "sample_library/attribution_requirements.cpp",
            "sample_library/folder_node.cpp",
            "app/global.cpp",
            "packages/license.cpp",
            "packages/package_format.cpp",
            "app/paths.cpp",
            "app/performance_profile.cpp",
            "app/persistent_store.cpp",
            "app/preferences.cpp",
            "packages/preset_bank_info.cpp",
            "state/curve_map.cpp",
            "state/preset_description.cpp",
            "sample_library/audio_file.cpp",
            "sample_library/library_dump.cpp",
            "sample_library/library_id_cache.cpp",
            "sample_library/sample_library.cpp",
            "sample_library/sample_library_lua.cpp",
            "sample_library/sample_library_mdata.cpp",
            "sample_library/tags.cpp",
            "app/sentry.cpp",
            "state/legacy_param_logic.cpp",
            "state/macros.cpp",
            "state/preset_tool_lua_codec.cpp",
            "state/section_preset.cpp",
            "state/state_coding.cpp",
            "state/state_snapshot.cpp",
        },
        .flags = blk: {
            const flags = FlagsBuilder.init(ctx, cfg, .{
                .all_warnings = true,
                .ubsan = true,
                .cpp = true,
                .gen_cdb_fragments = true,
            }).flags.items;
            break :blk if (deps.foundation_pch) |pch| pch.addTo(ctx.b, lib, flags) else flags;
        },
    });

    lib.root_module.linkLibrary(lua);
    lib.root_module.addObject(deps.dr_wav);
    lib.root_module.linkLibrary(deps.flac);
    lib.root_module.addObject(deps.xxhash);
    lib.root_module.addConfigHeader(cfg.floe_config_h);
    lib.root_module.linkLibrary(deps.base);
    lib.root_module.linkLibrary(deps.miniz);
    applyUniversalSettings(ctx, lib);

    return lib;
}

fn buildEmbeddedFiles(ctx: *const BuildContext, cfg: *const TargetConfig) *std.Build.Step.Compile {
    var opts = cfg.module_options;
    const root_path = "build_resources/embedded_files.zig";
    opts.root_source_file = ctx.b.path(root_path);
    const obj = ctx.b.addObject(.{
        .name = "embedded_files",
        .root_module = ctx.b.createModule(opts),
    });
    {
        var embedded_files_options = ctx.b.addOptions();
        if (ctx.dep_floe_logos) |logos| {
            const update = ctx.b.addUpdateSourceFiles();

            // Zig's @embedFile only works with paths lower than the root_source_file, so we have to copy them
            // into a subfolder and work out the relative paths.
            const logo_path = "build_resources/external/logo.png";
            update.addCopyFileToSource(logos.path("rasterized/plugin-gui-logo.png"), logo_path);
            const icon_path = "build_resources/external/icon.png";
            update.addCopyFileToSource(logos.path("rasterized/icon-background-256px.png"), icon_path);
            embedded_files_options.step.dependOn(&update.step);

            const root_dir = std.fs.path.dirname(root_path).?;

            embedded_files_options.addOption(?[]const u8, "logo_file", std.fs.path.relative(ctx.b.allocator, std_extras.pathFromRoot(ctx.b, ""), null, root_dir, logo_path) catch unreachable);
            embedded_files_options.addOption(?[]const u8, "icon_file", std.fs.path.relative(ctx.b.allocator, std_extras.pathFromRoot(ctx.b, ""), null, root_dir, icon_path) catch unreachable);
        } else {
            embedded_files_options.addOption(?[]const u8, "logo_file", null);
            embedded_files_options.addOption(?[]const u8, "icon_file", null);
        }
        obj.root_module.addOptions("build_options", embedded_files_options);
    }
    obj.root_module.link_libc = true;
    obj.root_module.addImport("c", translateC(ctx, cfg, ctx.b.path("build_resources/embedded_files.h")));
    return obj;
}

fn buildPluginLib(ctx: *const BuildContext, cfg: *const TargetConfig, deps: struct {
    shared: *std.Build.Step.Compile,
    base: *std.Build.Step.Compile,
    fft_convolver: *std.Build.Step.Compile,
    embedded_files: *std.Build.Step.Compile,
    tracy: *std.Build.Step.Compile,
    pugl: *std.Build.Step.Compile,
    stb_image: *std.Build.Step.Compile,
    vitfx: *std.Build.Step.Compile,
    bgfx: *std.Build.Step.Compile,
    foundation_pch: ?PrecompiledHeader = null,
}) *std.Build.Step.Compile {
    const lib = ctx.b.addLibrary(.{
        .linkage = .static,
        .name = "plugin",
        .root_module = ctx.b.createModule(cfg.module_options),
    });
    const src_root = ctx.b.path("src/plugin");

    const base_flags = FlagsBuilder.init(ctx, cfg, .{
        .all_warnings = true,
        .ubsan = true,
        .cpp = true,
        .gen_cdb_fragments = true,
    }).flags.items;
    const flags = if (deps.foundation_pch) |pch| pch.addTo(ctx.b, lib, base_flags) else base_flags;

    lib.root_module.addCSourceFiles(.{
        .root = src_root,
        .files = &(.{
            "engine/check_for_update.cpp",
            "engine/engine.cpp",
            "engine/default_preset.cpp",
            "engine/favourite_items.cpp",
            "engine/loop_modes.cpp",
            "engine/package_installation.cpp",
            "engine/preset_render.cpp",
            "engine/random_variation.cpp",
            "engine/shared_engine_systems.cpp",
            "engine/undo.cpp",
            "gui/controls/gui_arp_step_sequencer.cpp",
            "gui/controls/gui_bit_crush_display.cpp",
            "gui/controls/gui_curve_map.cpp",
            "gui/controls/gui_envelope.cpp",
            "gui/controls/gui_filter_graph_draw.cpp",
            "gui/controls/gui_distortion_display.cpp",
            "gui/controls/gui_compressor_display.cpp",
            "gui/controls/gui_limiter_display.cpp",
            "gui/controls/gui_stereo_widen_display.cpp",
            "gui/controls/gui_chorus_display.cpp",
            "gui/controls/gui_reverb_display.cpp",
            "gui/controls/gui_delay_display.cpp",
            "gui/controls/gui_phaser_display.cpp",
            "gui/controls/gui_filter_graphs.cpp",
            "gui/controls/gui_graph_handle.cpp",
            "gui/controls/gui_keyboard.cpp",
            "gui/controls/gui_lfo_display.cpp",
            "gui/controls/gui_pinned_view_toggle.cpp",
            "gui/controls/gui_spectrum.cpp",
            "gui/controls/gui_waveform.cpp",
            "gui/core/gui_actions.cpp",
            "gui/core/gui_file_picker.cpp",
            "gui/core/gui_library_images.cpp",
            "gui/core/gui_prefs.cpp",
            "gui/core/gui_preset_description.cpp",
            "gui/core/gui_screenshot.cpp",
            "gui/core/gui_state.cpp",
            "gui/core/gui_item_previews.cpp",
            "gui/core/gui_waveform_images.cpp",
            "gui/debug/gui_developer_panel.cpp",
            "gui/elements/gui_common_elements.cpp",
            "gui/elements/gui_element_drawing.cpp",
            "gui/elements/gui_modal.cpp",
            "gui/elements/gui_param_elements.cpp",
            "gui/elements/gui_popup_menu.cpp",
            "gui/overlays/gui_confirmation_dialog.cpp",
            "gui/overlays/gui_notifications.cpp",
            "gui/overlays/gui_rename_preset_dialog.cpp",
            "gui/panels/gui_bot_panel.cpp",
            "gui/panels/gui_common_browser.cpp",
            "gui/panels/gui_effects.cpp",
            "gui/panels/gui_feedback_panel.cpp",
            "gui/panels/gui_info_panel.cpp",
            "gui/panels/gui_inst_browser.cpp",
            "gui/panels/gui_ir_browser.cpp",
            "gui/panels/gui_layer_common.cpp",
            "gui/panels/gui_layer_subtabbed.cpp",
            "gui/panels/gui_legacy_params_panel.cpp",
            "gui/panels/gui_library_dev_panel.cpp",
            "gui/panels/gui_macros.cpp",
            "gui/panels/gui_mid_panel.cpp",
            "gui/panels/gui_mid_panel_layers.cpp",
            "gui/panels/gui_package_install.cpp",
            "gui/panels/gui_perform.cpp",
            "gui/panels/gui_performance_controls_panel.cpp",
            "gui/panels/gui_prefs_panel.cpp",
            "gui/panels/gui_preset_browser.cpp",
            "gui/panels/gui_save_preset_panel.cpp",
            "gui/panels/gui_section_menu.cpp",
            "gui/panels/gui_top_panel.cpp",
            "gui/framework/app_window.cpp",
            "gui/framework/app_window_sizes.cpp",
            "gui/framework/draw_list.cpp",
            "gui/framework/fonts.cpp",
            "gui/framework/gui_builder.cpp",
            "gui/framework/gui_frame.cpp",
            "gui/framework/gui_imgui.cpp",
            "gui/framework/image.cpp",
            "gui/framework/layout.cpp",
            "gui/framework/renderer.cpp",
            "gui/framework/renderer_native.cpp",
            "gui/framework/renderer_bgfx.cpp",
            "clap_interface/hosting_tests.cpp",
            "clap_interface/plugin.cpp",
            "clap_interface/plugin_benchmarks.cpp",
            "clap_interface/offline_render.cpp",
            "servers/preset_server.cpp",
            "servers/sample_library_server.cpp",
            "servers/scan_folders.cpp",
            "dsp/arpeggiator.cpp",
            "dsp/audio_processing_context.cpp",
            "dsp/bandlimited_oscillator.cpp",
            "dsp/distortion.cpp",
            "dsp/filters.cpp",
            "dsp/lfo.cpp",
            "dsp/limiter.cpp",
            "dsp/loudness_meter.cpp",
            "dsp/midi.cpp",
            "dsp/mpe.cpp",
            "dsp/peak_meter.cpp",
            "dsp/resonator.cpp",
            "dsp/scoped_fp_environment.cpp",
            "dsp/true_peak_detector.cpp",
            "dsp/volume_fade.cpp",
            "processor/effect_bitcrush.cpp",
            "processor/effect_chorus.cpp",
            "processor/effect_compressor.cpp",
            "processor/effect_convo.cpp",
            "processor/effect_delay.cpp",
            "processor/effect_distortion.cpp",
            "processor/effect_eq.cpp",
            "processor/effect_filter_iir.cpp",
            "processor/effect_limiter.cpp",
            "processor/effect_phaser.cpp",
            "processor/effect_reverb.cpp",
            "processor/effect_stereo_widen.cpp",
            "processor/layer_processor.cpp",
            "processor/param.cpp",
            "processor/param_activity.cpp",
            "processor/processor.cpp",
            "processor/sample_preview.cpp",
            "processor/sample_processing.cpp",
            "processor/voices.cpp",
        }),
        .flags = flags,
    });

    switch (cfg.target.os.tag) {
        .windows => {
            lib.root_module.addCSourceFiles(.{
                .root = src_root,
                .files = &[_][]const u8{
                    "gui/framework/app_window_windows.cpp",
                    "gui/framework/renderer_direct3d9.cpp",
                    "gui/framework/renderer_direct3d11.cpp",
                    "gui/framework/renderer_bgfx_init_window_windows.cpp",
                },
                .flags = flags,
            });
            lib.root_module.linkSystemLibrary("d3d9", .{});
            lib.root_module.linkSystemLibrary("d3d11", .{});
        },
        .linux => {
            lib.root_module.addCSourceFiles(.{
                .root = src_root,
                .files = &[_][]const u8{
                    "gui/framework/app_window_linux.cpp",
                    "gui/framework/renderer_opengl.cpp",
                    "gui/framework/renderer_bgfx_init_window_linux.cpp",
                    "gui/framework/renderer_vulkan.cpp",
                },
                .flags = flags,
            });
        },
        .macos => {
            lib.root_module.addCSourceFiles(.{
                .root = src_root,
                .files = &[_][]const u8{
                    "gui/framework/app_window_mac.mm",
                    "gui/framework/renderer_opengl.cpp",
                    "gui/framework/renderer_bgfx_init_window_macos.mm",
                    "gui/framework/renderer_metal.mm",
                },
                .flags = FlagsBuilder.init(ctx, cfg, .{
                    .all_warnings = true,
                    .ubsan = true,
                    .objcpp = true,
                    .gen_cdb_fragments = true,
                }).flags.items,
            });
            lib.root_module.linkFramework("Metal", .{});
            lib.root_module.linkFramework("QuartzCore", .{});
        },
        else => {
            unreachable;
        },
    }

    {
        const license_files = [_]struct {
            variable: []const u8,
            file: []const u8,
        }{
            .{ .variable = "gpl_3_0_or_later", .file = "GPL-3.0-or-later.txt" },
            .{ .variable = "apache_2_0", .file = "Apache-2.0.txt" },
            .{ .variable = "fftpack", .file = "LicenseRef-FFTPACK.txt" },
            .{ .variable = "ofl_1_1", .file = "OFL-1.1.txt" },
            .{ .variable = "bsd_3_clause", .file = "BSD-3-Clause.txt" },
            .{ .variable = "bsd_2_clause", .file = "BSD-2-Clause.txt" },
            .{ .variable = "isc", .file = "ISC.txt" },
            .{ .variable = "mit", .file = "MIT.txt" },
        };

        lib.root_module.addCSourceFile(.{
            .file = ctx.b.addWriteFiles().add("licenses.c", file_content: {
                var data: std.ArrayList(u8) = .empty;
                for (license_files) |l| {
                    data.print(ctx.b.allocator,
                        \\const char {[vari]s}_license[] = {{
                        \\#embed "LICENSES/{[file]s}"
                        \\}};
                        \\const unsigned {[vari]s}_license_size = sizeof({[vari]s}_license);
                        \\
                    , .{ .vari = l.variable, .file = l.file }) catch @panic("OOM");
                }
                break :file_content data.toOwnedSlice(ctx.b.allocator) catch @panic("OOM");
            }),
            .flags = &.{"-std=c23"},
        });

        const generated_include_dir = ctx.b.addWriteFiles();
        _ = generated_include_dir.add("license_texts.h", file_content: {
            var data: std.ArrayList(u8) = .empty;
            for (license_files) |l| {
                data.print(ctx.b.allocator,
                    \\extern const char {[vari]s}_license[];
                    \\extern const unsigned {[vari]s}_license_size;
                , .{ .vari = l.variable }) catch @panic("OOM");
            }
            break :file_content data.toOwnedSlice(ctx.b.allocator) catch @panic("OOM");
        });
        lib.root_module.addIncludePath(generated_include_dir.getDirectory());
    }

    lib.root_module.addIncludePath(ctx.b.path("src/plugin"));
    lib.root_module.addIncludePath(ctx.b.path("src"));
    lib.root_module.addConfigHeader(cfg.floe_config_h);
    lib.root_module.linkLibrary(deps.base);
    lib.root_module.linkLibrary(deps.shared);
    lib.root_module.linkLibrary(deps.fft_convolver);
    lib.root_module.addObject(deps.embedded_files);
    lib.root_module.linkLibrary(deps.tracy);
    lib.root_module.linkLibrary(deps.pugl);
    lib.root_module.linkLibrary(deps.bgfx);
    lib.root_module.addIncludePath(ctx.dep_bx.path("include"));
    lib.root_module.addIncludePath(ctx.dep_bimg.path("include"));
    lib.root_module.addIncludePath(ctx.dep_bgfx.path("include"));
    lib.root_module.addObject(deps.stb_image);
    lib.root_module.linkLibrary(deps.vitfx);
    applyUniversalSettings(ctx, lib);

    return lib;
}

fn buildDocsGenerator(ctx: *const BuildContext, cfg: *const TargetConfig, deps: struct {
    shared: *std.Build.Step.Compile,
}) *std.Build.Step.Compile {
    const exe = ctx.b.addExecutable(.{
        .name = "docs_generator",
        .root_module = ctx.b.createModule(cfg.module_options),
    });
    exe.root_module.addCSourceFiles(.{
        .files = &.{
            "src/tools/docs_generator/docs_generator.cpp",
            "src/shared/app/final_binary_type.cpp",
        },
        .flags = FlagsBuilder.init(ctx, cfg, .{
            .all_warnings = true,
            .ubsan = true,
            .cpp = true,
            .gen_cdb_fragments = true,
        }).flags.items,
    });
    exe.root_module.addCMacro("FINAL_BINARY_TYPE", "DocsGenerator");
    exe.root_module.linkLibrary(deps.shared);
    exe.root_module.addIncludePath(ctx.b.path("src"));
    exe.root_module.addConfigHeader(cfg.floe_config_h);
    applyUniversalSettings(ctx, exe);

    return exe;
}

fn buildDistortionTableGenerator(ctx: *const BuildContext, cfg: *const TargetConfig, deps: struct {
    shared: *std.Build.Step.Compile,
}) *std.Build.Step.Compile {
    // This tool is a batch of offline DSP measurements, not shipped code, so it always compiles optimised
    // regardless of the top-level build mode: unoptimised it takes minutes to run.
    var fast_module_options = cfg.module_options;
    fast_module_options.optimize = .fast;

    const exe = ctx.b.addExecutable(.{
        .name = "distortion_table_generator",
        .root_module = ctx.b.createModule(fast_module_options),
    });
    exe.root_module.addCSourceFiles(.{
        .files = &.{
            "src/tools/distortion_table_generator/distortion_table_generator.cpp",
            "src/shared/app/final_binary_type.cpp",
        },
        .flags = FlagsBuilder.init(ctx, cfg, .{
            .all_warnings = true,
            .ubsan = false,
            .cpp = true,
            .gen_cdb_fragments = true,
        }).flags.items,
    });
    exe.root_module.addCMacro("FINAL_BINARY_TYPE", "DistortionTableGenerator");
    exe.root_module.linkLibrary(deps.shared);
    exe.root_module.addIncludePath(ctx.b.path("src"));
    exe.root_module.addIncludePath(ctx.b.path("src/plugin"));
    exe.root_module.addConfigHeader(cfg.floe_config_h);
    applyUniversalSettings(ctx, exe);

    return exe;
}

fn buildPackager(ctx: *const BuildContext, cfg: *const TargetConfig, deps: struct {
    shared: *std.Build.Step.Compile,
    embedded_files: *std.Build.Step.Compile,
}) *std.Build.Step.Compile {
    var exe = ctx.b.addExecutable(.{
        .name = "floe-packager",
        .root_module = ctx.b.createModule(cfg.module_options),
        .version = ctx.floe_version,
        .win32_manifest = ctx.b.addWriteFiles().add("xml.manifest", windows_tool_manifest),
    });
    exe.root_module.addCSourceFiles(.{
        .files = &.{
            "src/tools/packager/packager.cpp",
            "src/shared/app/final_binary_type.cpp",
        },
        .flags = FlagsBuilder.init(ctx, cfg, .{
            .all_warnings = true,
            .ubsan = true,
            .cpp = true,
            .gen_cdb_fragments = true,
        }).flags.items,
    });
    exe.root_module.addCSourceFile(.{
        .file = ctx.dep_pdfgen.path("pdfgen.c"),
        .flags = FlagsBuilder.init(ctx, cfg, .{}).flags.items,
    });
    exe.root_module.addCMacro("FINAL_BINARY_TYPE", "Packager");
    exe.root_module.linkLibrary(deps.shared);
    exe.root_module.addIncludePath(ctx.b.path("src"));
    exe.root_module.addIncludePath(ctx.dep_pdfgen.path(""));
    exe.root_module.addConfigHeader(cfg.floe_config_h);
    exe.root_module.addObject(deps.embedded_files);

    applyUniversalSettings(ctx, exe);

    return exe;
}

fn buildLicenseTool(ctx: *const BuildContext, cfg: *const TargetConfig, deps: struct {
    shared: *std.Build.Step.Compile,
}) *std.Build.Step.Compile {
    var exe = ctx.b.addExecutable(.{
        .name = "floe-license-tool",
        .root_module = ctx.b.createModule(cfg.module_options),
        .version = ctx.floe_version,
        .win32_manifest = ctx.b.addWriteFiles().add("xml.manifest", windows_tool_manifest),
    });
    exe.root_module.addCSourceFiles(.{
        .files = &.{
            "src/tools/license_tool/license_tool.cpp",
            "src/shared/app/final_binary_type.cpp",
        },
        .flags = FlagsBuilder.init(ctx, cfg, .{
            .all_warnings = true,
            .ubsan = true,
            .cpp = true,
            .gen_cdb_fragments = true,
        }).flags.items,
    });
    exe.root_module.addCMacro("FINAL_BINARY_TYPE", "LicenseTool");
    exe.root_module.linkLibrary(deps.shared);
    exe.root_module.addIncludePath(ctx.b.path("src"));
    exe.root_module.addConfigHeader(cfg.floe_config_h);

    applyUniversalSettings(ctx, exe);

    return exe;
}

fn buildPresetTool(ctx: *const BuildContext, cfg: *const TargetConfig, deps: struct {
    shared: *std.Build.Step.Compile,
    embedded_files: *std.Build.Step.Compile,
}) *std.Build.Step.Compile {
    var exe = ctx.b.addExecutable(.{
        .name = "floe-preset-tool",
        .root_module = ctx.b.createModule(cfg.module_options),
        .version = ctx.floe_version,
        .win32_manifest = ctx.b.addWriteFiles().add("xml.manifest", windows_tool_manifest),
    });
    exe.root_module.addCSourceFiles(.{
        .files = &.{
            "src/tools/preset_tool/preset_tool.cpp",
            "src/shared/app/final_binary_type.cpp",
        },
        .flags = FlagsBuilder.init(ctx, cfg, .{
            .all_warnings = true,
            .ubsan = true,
            .cpp = true,
            .gen_cdb_fragments = true,
        }).flags.items,
    });
    exe.root_module.addCMacro("FINAL_BINARY_TYPE", "PresetTool");
    exe.root_module.linkLibrary(deps.shared);
    exe.root_module.addIncludePath(ctx.b.path("src"));
    exe.root_module.addConfigHeader(cfg.floe_config_h);
    exe.root_module.addObject(deps.embedded_files);
    applyUniversalSettings(ctx, exe);
    return exe;
}

fn buildLibraryInspector(ctx: *const BuildContext, cfg: *const TargetConfig, deps: struct {
    shared: *std.Build.Step.Compile,
}) *std.Build.Step.Compile {
    var exe = ctx.b.addExecutable(.{
        .name = "floe-library-inspector",
        .root_module = ctx.b.createModule(cfg.module_options),
        .version = ctx.floe_version,
        .win32_manifest = ctx.b.addWriteFiles().add("xml.manifest", windows_tool_manifest),
    });
    exe.root_module.addCSourceFiles(.{
        .files = &.{
            "src/tools/library_inspector/library_inspector.cpp",
            "src/shared/app/final_binary_type.cpp",
        },
        .flags = FlagsBuilder.init(ctx, cfg, .{
            .all_warnings = true,
            .ubsan = true,
            .cpp = true,
            .gen_cdb_fragments = true,
        }).flags.items,
    });
    exe.root_module.addCMacro("FINAL_BINARY_TYPE", "LibraryInspector");
    exe.root_module.linkLibrary(deps.shared);
    exe.root_module.addIncludePath(ctx.b.path("src"));
    exe.root_module.addConfigHeader(cfg.floe_config_h);
    applyUniversalSettings(ctx, exe);
    return exe;
}

fn buildClap(ctx: *const BuildContext, cfg: *const TargetConfig, deps: struct {
    plugin: *std.Build.Step.Compile,
}) *std.Build.Step.Compile {
    const dso = ctx.b.addLibrary(.{
        .linkage = .dynamic,
        .name = "Floe.clap",
        .root_module = ctx.b.createModule(cfg.module_options),
        .version = ctx.floe_version,
    });
    dso.root_module.addCSourceFiles(.{
        .files = &.{
            "src/plugin/clap_interface/plugin_entry.cpp",
            "src/shared/app/final_binary_type.cpp",
        },
        .flags = FlagsBuilder.init(ctx, cfg, .{
            .all_warnings = true,
            .ubsan = true,
            .cpp = true,
            .gen_cdb_fragments = true,
        }).flags.items,
    });
    dso.root_module.addCMacro("FINAL_BINARY_TYPE", "Clap");
    dso.root_module.addConfigHeader(cfg.floe_config_h);
    dso.root_module.addIncludePath(ctx.b.path("src"));
    dso.root_module.linkLibrary(deps.plugin);

    applyUniversalSettings(ctx, dso);
    addWindowsEmbedInfo(dso, .{
        .name = "Floe CLAP",
        .description = constants.floe_description,
        .icon_path = null,
    }) catch @panic("OOM");

    return dso;
}

fn buildStandalone(ctx: *const BuildContext, cfg: *const TargetConfig, deps: struct {
    plugin: *std.Build.Step.Compile,
}) *std.Build.Step.Compile {
    const miniaudio_defines = &.{
        "-DMA_NO_DECODING",
        "-DMA_NO_ENCODING",
    };

    const miniaudio = blk: {
        const lib = ctx.b.addLibrary(.{
            .linkage = .static,
            .name = "miniaudio",
            .root_module = ctx.b.createModule(cfg.module_options),
        });
        var flags = FlagsBuilder.init(ctx, cfg, .{
            .gen_cdb_fragments = true,
        });
        flags.addFlags(miniaudio_defines);
        lib.root_module.addCSourceFile(.{
            .file = ctx.dep_miniaudio.path("miniaudio.c"),
            .flags = flags.flags.items,
        });
        lib.root_module.link_libc = true;
        lib.root_module.addIncludePath(ctx.dep_miniaudio.path(""));
        switch (cfg.target.os.tag) {
            .macos => {
                lib.root_module.linkFramework("CoreAudio", .{});
            },
            .windows => {
                lib.root_module.linkSystemLibrary("dsound", .{});
            },
            .linux => {
                lib.root_module.linkSystemLibrary("alsa", .{ .use_pkg_config = linux_use_pkg_config });
            },
            else => {
                unreachable;
            },
        }
        applyUniversalSettings(ctx, lib);

        break :blk lib;
    };

    const portmidi = blk: {
        const lib = ctx.b.addLibrary(.{
            .linkage = .static,
            .name = "portmidi",
            .root_module = ctx.b.createModule(cfg.module_options),
        });
        const pm_root = ctx.dep_portmidi.path("");
        const pm_flags = FlagsBuilder.init(ctx, cfg, .{
            .gen_cdb_fragments = true,
            .minimise_windows = false,
        }).flags.items;
        lib.root_module.addCSourceFiles(.{
            .root = pm_root,
            .files = &.{
                "pm_common/portmidi.c",
                "pm_common/pmutil.c",
                "porttime/porttime.c",
            },
            .flags = pm_flags,
        });
        switch (cfg.target.os.tag) {
            .macos => {
                lib.root_module.addCSourceFiles(.{
                    .root = pm_root,
                    .files = &.{
                        "pm_mac/pmmacosxcm.c",
                        "pm_mac/pmmac.c",
                        "porttime/ptmacosx_cf.c",
                        "porttime/ptmacosx_mach.c",
                    },
                    .flags = pm_flags,
                });
                lib.root_module.linkFramework("CoreAudio", .{});
                lib.root_module.linkFramework("CoreMIDI", .{});
            },
            .windows => {
                lib.root_module.addCSourceFiles(.{
                    .root = pm_root,
                    .files = &.{
                        "pm_win/pmwin.c",
                        "pm_win/pmwinmm.c",
                        "porttime/ptwinmm.c",
                    },
                    .flags = pm_flags,
                });
                lib.root_module.linkSystemLibrary("winmm", .{});
            },
            .linux => {
                lib.root_module.addCSourceFiles(.{
                    .root = pm_root,
                    .files = &.{
                        "pm_linux/pmlinux.c",
                        "pm_linux/pmlinuxalsa.c",
                        "porttime/ptlinux.c",
                    },
                    .flags = pm_flags,
                });
                lib.root_module.addCMacro("PMALSA", "1");
                lib.root_module.linkSystemLibrary("alsa", .{ .use_pkg_config = linux_use_pkg_config });
            },
            else => {
                unreachable;
            },
        }

        lib.root_module.link_libc = true;
        lib.root_module.addIncludePath(ctx.dep_portmidi.path("porttime"));
        lib.root_module.addIncludePath(ctx.dep_portmidi.path("pm_common"));
        applyUniversalSettings(ctx, lib);

        break :blk lib;
    };

    const exe = ctx.b.addExecutable(.{
        .name = "floe-standalone",
        .root_module = ctx.b.createModule(cfg.module_options),
    });

    var flags = FlagsBuilder.init(ctx, cfg, .{
        .all_warnings = true,
        .ubsan = true,
        .cpp = true,
        .gen_cdb_fragments = true,
    });
    flags.addFlags(miniaudio_defines);

    exe.root_module.addCSourceFiles(.{
        .files = &.{
            "src/standalone/standalone_wrapper.cpp",
            "src/standalone/standalone_device_manager.cpp",
            "src/plugin/clap_interface/plugin_entry.cpp",
            "src/shared/app/final_binary_type.cpp",
        },
        .flags = flags.flags.items,
    });

    exe.root_module.addCMacro("FINAL_BINARY_TYPE", "Standalone");
    exe.root_module.addConfigHeader(cfg.floe_config_h);
    exe.root_module.addIncludePath(ctx.b.path("src"));
    exe.root_module.linkLibrary(portmidi);
    exe.root_module.linkLibrary(miniaudio);
    exe.root_module.addIncludePath(ctx.dep_miniaudio.path(""));
    exe.root_module.linkLibrary(deps.plugin);
    applyUniversalSettings(ctx, exe);

    return exe;
}

fn vst3Flags(ctx: *const BuildContext, cfg: *const TargetConfig) [][]const u8 {
    var flags = FlagsBuilder.init(ctx, cfg, .{
        .ubsan = false,
        .gen_cdb_fragments = true,
        .minimise_windows = false,
    });
    if (ctx.optimise == .debug) {
        flags.addFlag("-DDEVELOPMENT=1");
    } else {
        flags.addFlag("-DRELEASE=1");
    }
    // Ignore warning about non-reproducible __DATE__ usage.
    flags.addFlag("-Wno-date-time");

    return flags.flags.items;
}

fn buildVst3Sdk(ctx: *const BuildContext, cfg: *const TargetConfig) *std.Build.Step.Compile {
    const lib = ctx.b.addLibrary(.{
        .linkage = .static,
        .name = "VST3",
        .root_module = ctx.b.createModule(cfg.module_options),
    });
    lib.root_module.addCSourceFiles(.{
        .root = ctx.dep_vst3_sdk.path(""),
        .files = &.{
            "base/source/baseiids.cpp",
            "base/source/fbuffer.cpp",
            "base/source/fdebug.cpp",
            "base/source/fdynlib.cpp",
            "base/source/fobject.cpp",
            "base/source/fstreamer.cpp",
            "base/source/fstring.cpp",
            "base/source/timer.cpp",
            "base/source/updatehandler.cpp",

            "base/thread/source/fcondition.cpp",
            "base/thread/source/flock.cpp",

            "public.sdk/source/common/commoniids.cpp",
            "public.sdk/source/common/memorystream.cpp",
            "public.sdk/source/common/openurl.cpp",
            "public.sdk/source/common/pluginview.cpp",
            "public.sdk/source/common/readfile.cpp",
            "public.sdk/source/common/systemclipboard_linux.cpp",
            "public.sdk/source/common/systemclipboard_mac.mm",
            "public.sdk/source/common/systemclipboard_win32.cpp",
            "public.sdk/source/common/threadchecker_linux.cpp",
            "public.sdk/source/common/threadchecker_mac.mm",
            "public.sdk/source/common/threadchecker_win32.cpp",

            "pluginterfaces/base/conststringtable.cpp",
            "pluginterfaces/base/coreiids.cpp",
            "pluginterfaces/base/funknown.cpp",
            "pluginterfaces/base/ustring.cpp",

            "public.sdk/source/main/pluginfactory.cpp",
            "public.sdk/source/main/moduleinit.cpp",
            "public.sdk/source/vst/vstinitiids.cpp",
            "public.sdk/source/vst/vstnoteexpressiontypes.cpp",
            "public.sdk/source/vst/vstsinglecomponenteffect.cpp",
            "public.sdk/source/vst/vstaudioeffect.cpp",
            "public.sdk/source/vst/vstcomponent.cpp",
            "public.sdk/source/vst/vstsinglecomponenteffect.cpp",
            "public.sdk/source/vst/vstcomponentbase.cpp",
            "public.sdk/source/vst/vstbus.cpp",
            "public.sdk/source/vst/vstparameters.cpp",
            "public.sdk/source/vst/utility/stringconvert.cpp",
        },
        .flags = vst3Flags(ctx, cfg),
    });

    switch (cfg.target.os.tag) {
        .windows => {},
        .linux => {},
        .macos => {
            lib.root_module.linkFramework("CoreFoundation", .{});
            lib.root_module.linkFramework("Foundation", .{});
        },
        else => {},
    }

    lib.root_module.addIncludePath(ctx.dep_vst3_sdk.path(""));
    lib.root_module.link_libcpp = true;
    applyUniversalSettings(ctx, lib);

    return lib;
}

fn buildVst3Validator(ctx: *const BuildContext, cfg: *const TargetConfig, deps: struct {
    base: *std.Build.Step.Compile,
    vst3_sdk: *std.Build.Step.Compile,
}) *std.Build.Step.Compile {
    const exe = ctx.b.addExecutable(.{
        .name = "VST3-Validator",
        .root_module = ctx.b.createModule(cfg.module_options),
    });

    const flags = vst3Flags(ctx, cfg);

    exe.root_module.addCSourceFiles(.{
        .root = ctx.dep_vst3_sdk.path("public.sdk"),
        .files = &.{
            "source/common/memorystream.cpp",
            "source/main/moduleinit.cpp",
            "source/vst/moduleinfo/moduleinfoparser.cpp",
            "source/vst/hosting/test/connectionproxytest.cpp",
            "source/vst/hosting/test/eventlisttest.cpp",
            "source/vst/hosting/test/hostclassestest.cpp",
            "source/vst/hosting/test/parameterchangestest.cpp",
            "source/vst/hosting/test/pluginterfacesupporttest.cpp",
            "source/vst/hosting/test/processdatatest.cpp",
            "source/vst/hosting/plugprovider.cpp",
            "source/vst/testsuite/bus/busactivation.cpp",
            "source/vst/testsuite/bus/busconsistency.cpp",
            "source/vst/testsuite/bus/businvalidindex.cpp",
            "source/vst/testsuite/bus/checkaudiobusarrangement.cpp",
            "source/vst/testsuite/bus/scanbusses.cpp",
            "source/vst/testsuite/bus/sidechainarrangement.cpp",
            "source/vst/testsuite/general/editorclasses.cpp",
            "source/vst/testsuite/general/midilearn.cpp",
            "source/vst/testsuite/general/midimapping.cpp",
            "source/vst/testsuite/general/plugcompat.cpp",
            "source/vst/testsuite/general/scanparameters.cpp",
            "source/vst/testsuite/general/suspendresume.cpp",
            "source/vst/testsuite/general/terminit.cpp",
            "source/vst/testsuite/noteexpression/keyswitch.cpp",
            "source/vst/testsuite/noteexpression/noteexpression.cpp",
            "source/vst/testsuite/processing/automation.cpp",
            "source/vst/testsuite/processing/process.cpp",
            "source/vst/testsuite/processing/processcontextrequirements.cpp",
            "source/vst/testsuite/processing/processformat.cpp",
            "source/vst/testsuite/processing/processinputoverwriting.cpp",
            "source/vst/testsuite/processing/processtail.cpp",
            "source/vst/testsuite/processing/processthreaded.cpp",
            "source/vst/testsuite/processing/silenceflags.cpp",
            "source/vst/testsuite/processing/silenceprocessing.cpp",
            "source/vst/testsuite/processing/speakerarrangement.cpp",
            "source/vst/testsuite/processing/variableblocksize.cpp",
            "source/vst/testsuite/state/bypasspersistence.cpp",
            "source/vst/testsuite/state/invalidstatetransition.cpp",
            "source/vst/testsuite/state/repeatidenticalstatetransition.cpp",
            "source/vst/testsuite/state/validstatetransition.cpp",
            "source/vst/testsuite/testbase.cpp",
            "source/vst/testsuite/unit/checkunitstructure.cpp",
            "source/vst/testsuite/unit/scanprograms.cpp",
            "source/vst/testsuite/unit/scanunits.cpp",
            "source/vst/testsuite/vsttestsuite.cpp",
            "source/vst/utility/testing.cpp",

            "samples/vst-hosting/validator/source/main.cpp",
            "samples/vst-hosting/validator/source/usediids.cpp",
            "samples/vst-hosting/validator/source/validator.cpp",

            "source/vst/hosting/connectionproxy.cpp",
            "source/vst/hosting/eventlist.cpp",
            "source/vst/hosting/hostclasses.cpp",
            "source/vst/hosting/module.cpp",
            "source/vst/hosting/parameterchanges.cpp",
            "source/vst/hosting/pluginterfacesupport.cpp",
            "source/vst/hosting/processdata.cpp",
            "source/vst/vstpresetfile.cpp",
        },
        .flags = flags,
    });

    switch (cfg.target.os.tag) {
        .windows => {
            exe.root_module.addCSourceFiles(.{
                .root = ctx.dep_vst3_sdk.path(""),
                .files = &.{"public.sdk/source/vst/hosting/module_win32.cpp"},
                .flags = flags,
            });
            exe.root_module.linkSystemLibrary("ole32", .{});
        },
        .linux => {
            exe.root_module.addCSourceFiles(.{
                .root = ctx.dep_vst3_sdk.path(""),
                .files = &.{"public.sdk/source/vst/hosting/module_linux.cpp"},
                .flags = flags,
            });
        },
        .macos => {
            exe.root_module.addCSourceFiles(.{
                .root = ctx.dep_vst3_sdk.path(""),
                .files = &.{"public.sdk/source/vst/hosting/module_mac.mm"},
                .flags = FlagsBuilder.init(ctx, cfg, .{
                    .objcpp = true,
                    .gen_cdb_fragments = true,
                }).flags.items,
            });
        },
        else => {},
    }

    exe.root_module.addIncludePath(ctx.dep_vst3_sdk.path(""));
    exe.root_module.link_libcpp = true;
    exe.root_module.linkLibrary(deps.vst3_sdk);
    exe.root_module.linkLibrary(deps.base); // for ubsan runtime
    applyUniversalSettings(ctx, exe);

    return exe;
}

fn buildVst3(ctx: *const BuildContext, cfg: *const TargetConfig, deps: struct {
    plugin: *std.Build.Step.Compile,
    vst3_sdk: *std.Build.Step.Compile,
}) *std.Build.Step.Compile {
    const dso = ctx.b.addLibrary(.{
        .linkage = .dynamic,
        .name = "Floe.vst3",
        .version = ctx.floe_version,
        .root_module = ctx.b.createModule(cfg.module_options),
    });
    switch (cfg.target.os.tag) {
        .windows => {
            dso.root_module.addCMacro("WIN", "1");
        },
        .linux => {
            dso.root_module.addCMacro("LIN", "1");
        },
        .macos => {
            dso.root_module.addCMacro("MAC", "1");
        },
        else => {},
    }
    if (ctx.optimise == .debug) {
        dso.root_module.addCMacro("DEVELOPMENT", "1");
    } else {
        dso.root_module.addCMacro("RELEASE", "1");
    }
    dso.root_module.addCMacro("MACOS_USE_STD_FILESYSTEM", "1");
    dso.root_module.addCMacro("CLAP_WRAPPER_VERSION", "\"0.18.0\"");
    dso.root_module.addCMacro("STATICALLY_LINKED_CLAP_ENTRY", "1");
    dso.root_module.addCMacro("CLAP_WRAPPER_BUILD_FOR_VST3", "1");

    var flags = FlagsBuilder.init(ctx, cfg, .{
        .ubsan = false,
        .gen_cdb_fragments = true,
    });
    flags.addFlag("-fno-char8_t");

    dso.root_module.addCSourceFiles(.{
        .files = &.{
            "src/plugin/clap_interface/plugin_entry.cpp",
            "src/shared/app/final_binary_type.cpp",
        },
        .flags = FlagsBuilder.init(ctx, cfg, .{
            .all_warnings = true,
            .ubsan = true,
            .cpp = true,
            .gen_cdb_fragments = true,
        }).flags.items,
    });
    dso.root_module.addCMacro("FINAL_BINARY_TYPE", "Vst3");

    const wrapper_src_path = ctx.dep_clap_wrapper.path("src");
    dso.root_module.addCSourceFiles(.{
        .root = wrapper_src_path,
        .files = &.{
            "wrapasvst3.cpp",
            "wrapasvst3_entry.cpp",
            "wrapasvst3_export_entry.cpp",
            "detail/vst3/parameter.cpp",
            "detail/vst3/plugview.cpp",
            "detail/vst3/process.cpp",
            "detail/vst3/categories.cpp",
            "detail/vst3/channelmap.cpp",
            "clap_proxy.cpp",
            "detail/shared/sha1.cpp",
            "detail/shared/util.cpp",
            "detail/clap/fsutil.cpp",
            "detail/clap/preset_discovery.cpp",
        },
        .flags = flags.flags.items,
    });

    switch (cfg.target.os.tag) {
        .windows => {
            dso.root_module.addCSourceFile(.{
                .file = ctx.dep_clap_wrapper.path("src/detail/os/windows.cpp"),
                .flags = flags.flags.items,
            });
            dso.root_module.addCSourceFiles(.{
                .root = ctx.dep_vst3_sdk.path(""),
                .files = &.{"public.sdk/source/main/dllmain.cpp"},
                .flags = flags.flags.items,
            });
        },
        .linux => {
            dso.root_module.addCSourceFile(.{
                .file = ctx.dep_clap_wrapper.path("src/detail/os/linux.cpp"),
                .flags = flags.flags.items,
            });
            dso.root_module.addCSourceFiles(.{
                .root = ctx.dep_vst3_sdk.path(""),
                .files = &.{"public.sdk/source/main/linuxmain.cpp"},
                .flags = flags.flags.items,
            });
        },
        .macos => {
            dso.root_module.addCSourceFiles(.{
                .root = wrapper_src_path,
                .files = &.{
                    "detail/os/macos.mm",
                    "detail/clap/mac_helpers.mm",
                },
                .flags = flags.flags.items,
            });
            dso.root_module.addCSourceFiles(.{
                .root = ctx.dep_vst3_sdk.path(""),
                .files = &.{"public.sdk/source/main/macmain.cpp"},
                .flags = flags.flags.items,
            });
        },
        else => {},
    }

    dso.root_module.addIncludePath(ctx.dep_clap_wrapper.path("include"));
    dso.root_module.addIncludePath(ctx.dep_clap_wrapper.path("libs/fmt"));
    dso.root_module.addIncludePath(ctx.dep_clap_wrapper.path("libs/psl"));
    dso.root_module.addIncludePath(ctx.dep_clap_wrapper.path("src"));
    dso.root_module.addIncludePath(ctx.dep_vst3_sdk.path(""));
    dso.root_module.link_libcpp = true;

    dso.root_module.linkLibrary(deps.plugin);
    dso.root_module.linkLibrary(deps.vst3_sdk);

    dso.root_module.addConfigHeader(cfg.floe_config_h);
    dso.root_module.addIncludePath(ctx.b.path("src"));

    applyUniversalSettings(ctx, dso);
    addWindowsEmbedInfo(dso, .{
        .name = "Floe VST3",
        .description = constants.floe_description,
        .icon_path = null,
    }) catch @panic("OOM");

    return dso;
}

fn buildAu(ctx: *const BuildContext, cfg: *const TargetConfig, deps: struct {
    plugin: *std.Build.Step.Compile,
}) *std.Build.Step.Compile {
    const au_sdk = blk2: {
        const lib = ctx.b.addLibrary(.{
            .linkage = .static,
            .name = "AU",
            .root_module = ctx.b.createModule(cfg.module_options),
        });

        lib.root_module.addCSourceFiles(.{
            .root = ctx.dep_au_sdk.path("src/AudioUnitSDK"),
            .files = &.{
                "AUBuffer.cpp",
                "AUBufferAllocator.cpp",
                "AUEffectBase.cpp",
                "AUInputElement.cpp",
                "AUMIDIBase.cpp",
                "AUBase.cpp",
                "AUMIDIEffectBase.cpp",
                "AUOutputElement.cpp",
                "AUPlugInDispatch.cpp",
                "AUScopeElement.cpp",
                "ComponentBase.cpp",
                "MusicDeviceBase.cpp",
            },
            .flags = FlagsBuilder.init(ctx, cfg, .{
                .cpp = true,
                .gen_cdb_fragments = true,
            }).flags.items,
        });
        lib.root_module.addIncludePath(ctx.dep_au_sdk.path("include"));
        lib.root_module.link_libcpp = true;
        applyUniversalSettings(ctx, lib);

        break :blk2 lib;
    };

    const flags = blk2: {
        var flags = FlagsBuilder.init(ctx, cfg, .{
            .gen_cdb_fragments = true,
        });
        switch (cfg.target.os.tag) {
            .windows => {
                flags.addFlag("-DWIN=1");
            },
            .linux => {
                flags.addFlag("-DLIN=1");
            },
            .macos => {
                flags.addFlag("-DMAC=1");
            },
            else => {},
        }
        if (ctx.optimise == .debug) {
            flags.addFlag("-DDEVELOPMENT=1");
        } else {
            flags.addFlag("-DRELEASE=1");
        }
        flags.addFlag("-fno-char8_t");
        flags.addFlag("-DMACOS_USE_STD_FILESYSTEM=1");
        flags.addFlag("-DCLAP_WRAPPER_VERSION=\"0.18.0\"");
        flags.addFlag("-DSTATICALLY_LINKED_CLAP_ENTRY=1");
        break :blk2 flags.flags.items;
    };

    const dso = ctx.b.addLibrary(.{
        .linkage = .dynamic,
        .name = "Floe.component",
        .root_module = ctx.b.createModule(cfg.module_options),
        .version = ctx.floe_version,
    });
    dso.root_module.addCSourceFiles(.{
        .files = &.{
            "src/plugin/clap_interface/plugin_entry.cpp",
            "src/shared/app/final_binary_type.cpp",
        },
        .flags = FlagsBuilder.init(ctx, cfg, .{
            .all_warnings = true,
            .ubsan = true,
            .objcpp = true,
            .gen_cdb_fragments = true,
        }).flags.items,
    });
    dso.root_module.addCMacro("FINAL_BINARY_TYPE", "AuV2");

    const wrapper_src_path = ctx.dep_clap_wrapper.path("src");

    dso.root_module.addCSourceFiles(.{
        .root = wrapper_src_path,
        .files = &.{
            "clap_proxy.cpp",
            "detail/shared/sha1.cpp",
            "detail/shared/util.cpp",
            "detail/clap/fsutil.cpp",
            "detail/clap/preset_discovery.cpp",
            "detail/os/macos.mm",
            "detail/clap/mac_helpers.mm",
            "wrapasauv2.cpp",
            "detail/auv2/process.cpp",
            "detail/auv2/wrappedview.mm",
            "detail/auv2/parameter.cpp",
            "detail/auv2/auv2_shared.mm",
        },
        .flags = flags,
    });

    {
        const generated_files = ctx.b.addWriteFiles();

        _ = generated_files.add("generated_entrypoints.hxx", ctx.b.fmt(
            \\ #pragma once
            \\ #include "detail/auv2/auv2_base_classes.h"
            \\
            \\ struct {[factory_function]s} : free_audio::auv2_wrapper::WrapAsAUV2 {{
            \\     {[factory_function]s}(AudioComponentInstance ci) : 
            \\         free_audio::auv2_wrapper::WrapAsAUV2("{[clap_name]s}",
            \\                                              "{[clap_id]s}",
            \\                                              0,
            \\                                              ci) {{
            \\     }}
            \\ }};
            \\ AUSDK_COMPONENT_ENTRY(ausdk::AUMusicDeviceFactory, {[factory_function]s});
        , .{
            .factory_function = constants.floe_au_factory_function,
            .clap_name = "Floe",
            .clap_id = constants.floe_clap_id,
        }));

        _ = generated_files.add("generated_cocoaclasses.hxx", ctx.b.fmt(
            \\ #pragma once
            \\
            \\ #define CLAP_WRAPPER_COCOA_CLASS_NSVIEW {[name]s}_nsview
            \\ #define CLAP_WRAPPER_COCOA_CLASS {[name]s}
            \\ #define CLAP_WRAPPER_TIMER_CALLBACK timerCallback_{[name]s}
            \\ #define CLAP_WRAPPER_FILL_AUCV fillAUCV_{[name]s}
            \\ #define CLAP_WRAPPER_EDITOR_NAME "Floe"
            \\ #include "detail/auv2/wrappedview.asinclude.mm"
            \\ #undef CLAP_WRAPPER_COCOA_CLASS_NSVIEW
            \\ #undef CLAP_WRAPPER_COCOA_CLASS
            \\ #undef CLAP_WRAPPER_TIMER_CALLBACK
            \\ #undef CLAP_WRAPPER_FILL_AUCV
            \\ #undef CLAP_WRAPPER_EDITOR_NAME
            \\
            \\ bool fillAudioUnitCocoaView(AudioUnitCocoaViewInfo* viewInfo, 
            \\                             std::shared_ptr<Clap::Plugin> _plugin) {{
            \\     if (strcmp(_plugin->_plugin->desc->id, "{[clap_id]s}") == 0) {{
            \\         if (!_plugin->_ext._gui) return false;
            \\         return fillAUCV_{[name]s}(viewInfo);
            \\     }}
            \\ }}
        , .{
            .name = ctx.b.fmt("Floe{d}", .{ctx.floe_version_hash}),
            .clap_id = constants.floe_clap_id,
        }));

        dso.root_module.addIncludePath(generated_files.getDirectory());
    }

    dso.root_module.addIncludePath(ctx.b.path("third_party_libs/clap/include"));
    dso.root_module.addIncludePath(ctx.dep_au_sdk.path("include"));
    dso.root_module.addIncludePath(ctx.dep_clap_wrapper.path("include"));
    dso.root_module.addIncludePath(ctx.dep_clap_wrapper.path("libs/fmt"));
    dso.root_module.addIncludePath(ctx.dep_clap_wrapper.path("src"));
    dso.root_module.link_libcpp = true;

    dso.root_module.linkLibrary(deps.plugin);
    dso.root_module.linkLibrary(au_sdk);
    dso.root_module.linkFramework("AudioToolbox", .{});
    dso.root_module.linkFramework("CoreMIDI", .{});

    dso.root_module.addConfigHeader(cfg.floe_config_h);
    dso.root_module.addIncludePath(ctx.b.path("src"));

    applyUniversalSettings(ctx, dso);

    return dso;
}

fn buildWindowsUninstaller(ctx: *const BuildContext, cfg: *const TargetConfig, deps: struct {
    base: *std.Build.Step.Compile,
    stb_image: *std.Build.Step.Compile,
    shared: *std.Build.Step.Compile,
}) *std.Build.Step.Compile {
    const exe = ctx.b.addExecutable(.{
        .name = "Floe-Uninstaller",
        .root_module = ctx.b.createModule(cfg.module_options),
        .version = ctx.floe_version,
        .win32_manifest = ctx.b.addWriteFiles().add("xml.manifest", windowsManifestContent(ctx.b, .{
            .name = "Uninstaller",
            .description = "Uninstaller for Floe plugins",
            .require_admin = if (ctx.build_mode == .production) true else ctx.windows_installer_require_admin,
        })),
    });
    exe.subsystem = .windows;

    exe.root_module.addCMacro(
        "UNINSTALLER_BINARY_NAME",
        ctx.b.fmt("\"{s}\"", .{exe.out_filename}),
    );

    exe.root_module.addCSourceFiles(.{
        .files = &.{
            "src/windows_installer/uninstaller.cpp",
            "src/windows_installer/gui.cpp",
            "src/shared/app/final_binary_type.cpp",
        },
        .flags = FlagsBuilder.init(ctx, cfg, .{
            .all_warnings = true,
            .ubsan = true,
            .cpp = true,
            .gen_cdb_fragments = true,
        }).flags.items,
    });
    exe.root_module.addCMacro("FINAL_BINARY_TYPE", "WindowsUninstaller");
    exe.root_module.linkSystemLibrary("gdi32", .{});
    exe.root_module.linkSystemLibrary("version", .{});
    exe.root_module.linkSystemLibrary("comctl32", .{});
    exe.root_module.addConfigHeader(cfg.floe_config_h);
    exe.root_module.addIncludePath(ctx.b.path("src"));
    exe.root_module.addObject(deps.stb_image);
    exe.root_module.linkLibrary(deps.base);
    exe.root_module.linkLibrary(deps.shared);
    applyUniversalSettings(ctx, exe);

    return exe;
}

fn buildWindowsInstaller(ctx: *const BuildContext, cfg: *const TargetConfig, deps: struct {
    base: *std.Build.Step.Compile,
    stb_image: *std.Build.Step.Compile,
    shared: *std.Build.Step.Compile,
    configured_vst3: ?configure_binaries.ConfiguredPlugin,
    configured_clap: ?configure_binaries.ConfiguredPlugin,
    uninstaller: *std.Build.Step.Compile,
    codesigned_uninstaller: std.Build.LazyPath,
}) *std.Build.Step.Compile {
    const description = "Installer for Floe plugins";

    const exe = ctx.b.addExecutable(.{
        .name = ctx.b.fmt("Floe-Installer-v{s}", .{ .version = ctx.floe_version_string }),
        .root_module = ctx.b.createModule(cfg.module_options),
        .version = ctx.floe_version,
        .win32_manifest = ctx.b.addWriteFiles().add("xml.manifest", windowsManifestContent(ctx.b, .{
            .name = "Installer",
            .description = description,
            .require_admin = if (ctx.build_mode == .production) true else ctx.windows_installer_require_admin,
        })),
    });
    exe.subsystem = .windows;

    // Add resources.
    {
        var rc_include_path_buffer: [5]std.Build.LazyPath = undefined;
        var rc_include_path = std.ArrayList(std.Build.LazyPath).initBuffer(&rc_include_path_buffer);

        if (ctx.dep_floe_logos) |logos| {
            const sidebar_img = "rasterized/win-installer-sidebar.png";
            const sidebar_img_lazy_path = logos.path(sidebar_img);
            rc_include_path.appendBounded(sidebar_img_lazy_path.dirname()) catch @panic("OOM");
            exe.root_module.addCMacro(
                "SIDEBAR_IMAGE_PATH",
                ctx.b.fmt("\"{s}\"", .{std.fs.path.basename(sidebar_img)}),
            );
        }

        if (deps.configured_vst3) |vst3_plugin| {
            exe.root_module.addCMacro("VST3_PLUGIN_BINARY_NAME", "\"Floe.vst3\"");
            rc_include_path.appendBounded(vst3_plugin.plugin_path.dirname()) catch @panic("OOM");
        }

        if (deps.configured_clap) |clap_plugin| {
            exe.root_module.addCMacro("CLAP_PLUGIN_BINARY_NAME", "\"Floe.clap\"");
            rc_include_path.appendBounded(clap_plugin.plugin_path.dirname()) catch @panic("OOM");
        }

        {
            exe.root_module.addCMacro(
                "UNINSTALLER_BINARY_NAME",
                ctx.b.fmt("\"{s}\"", .{deps.uninstaller.out_filename}),
            );
            rc_include_path.appendBounded(deps.codesigned_uninstaller.dirname()) catch @panic("OOM");
        }

        exe.root_module.addWin32ResourceFile(.{
            .file = ctx.b.path("src/windows_installer/resources.rc"),
            .include_paths = rc_include_path.items,
            .flags = exe.root_module.c_macros.items,
        });
    }

    exe.root_module.addCSourceFiles(.{
        .files = &.{
            "src/windows_installer/installer.cpp",
            "src/windows_installer/gui.cpp",
            "src/shared/app/final_binary_type.cpp",
        },
        .flags = FlagsBuilder.init(ctx, cfg, .{
            .all_warnings = true,
            .ubsan = true,
            .cpp = true,
            .gen_cdb_fragments = true,
        }).flags.items,
    });

    exe.root_module.addCMacro("FINAL_BINARY_TYPE", "WindowsInstaller");
    exe.root_module.linkSystemLibrary("gdi32", .{});
    exe.root_module.linkSystemLibrary("version", .{});
    exe.root_module.linkSystemLibrary("comctl32", .{});
    exe.root_module.linkSystemLibrary("rstrtmgr", .{});

    addWindowsEmbedInfo(exe, .{
        .name = "Floe Installer",
        .description = description,
        .icon_path = if (ctx.dep_floe_logos) |logos| logos.path("rasterized/icon.ico") else null,
    }) catch @panic("OOM");
    exe.root_module.addConfigHeader(cfg.floe_config_h);
    exe.root_module.addIncludePath(ctx.b.path("src"));
    exe.root_module.addObject(deps.stb_image);
    exe.root_module.linkLibrary(deps.base);
    exe.root_module.linkLibrary(deps.shared);
    applyUniversalSettings(ctx, exe);

    return exe;
}

fn buildTests(ctx: *const BuildContext, cfg: *const TargetConfig, deps: struct {
    plugin: *std.Build.Step.Compile,
}) *std.Build.Step.Compile {
    const exe = ctx.b.addExecutable(.{
        .name = "floe-tests",
        .root_module = ctx.b.createModule(cfg.module_options),
    });
    exe.root_module.addCSourceFiles(.{
        .files = &.{
            "src/shared/app/final_binary_type.cpp",
            "src/base/foundation/container/array_list.cpp",
            "src/base/foundation/container/bitset.cpp",
            "src/base/foundation/container/bounded_list.cpp",
            "src/base/foundation/container/bounded_string.cpp",
            "src/base/foundation/container/circular_buffer.cpp",
            "src/base/foundation/container/function.cpp",
            "src/base/foundation/container/function_queue.cpp",
            "src/base/foundation/container/hash_table.cpp",
            "src/base/foundation/container/optional.cpp",
            "src/base/foundation/container/owned_span.cpp",
            "src/base/foundation/container/path_pool.cpp",
            "src/base/foundation/container/tagged_union.cpp",
            "src/base/foundation/error/assert_f.cpp",
            "src/base/foundation/error/error_code.cpp",
            "src/base/foundation/memory/allocators.cpp",
            "src/base/foundation/utils/algorithm.cpp",
            "src/base/foundation/utils/geometry.cpp",
            "src/base/foundation/utils/linked_list.cpp",
            "src/base/foundation/utils/maths.cpp",
            "src/base/foundation/utils/memory.cpp",
            "src/base/foundation/utils/path.cpp",
            "src/base/foundation/utils/random.cpp",
            "src/base/foundation/utils/version.cpp",
            "src/base/foundation/utils/writer.cpp",
            "src/plugin/clap_interface/plugin_entry.cpp",
            "src/tests/tests_main.cpp",
            "src/base/threading/async_operation.cpp",
            "src/base/threading/atomic_queue.cpp",
            "src/base/threading/atomic_ref_list.cpp",
            "src/base/threading/atomic_swap_buffer.cpp",
        },
        .flags = FlagsBuilder.init(ctx, cfg, .{
            .all_warnings = true,
            .ubsan = true,
            .cpp = true,
            .gen_cdb_fragments = true,
        }).flags.items,
    });
    exe.root_module.addCMacro("FINAL_BINARY_TYPE", "Tests");
    exe.root_module.addConfigHeader(cfg.floe_config_h);
    exe.root_module.linkLibrary(deps.plugin);
    applyUniversalSettings(ctx, exe);

    return exe;
}

fn buildBenchmarks(ctx: *const BuildContext, cfg: *const TargetConfig, deps: struct {
    plugin: *std.Build.Step.Compile,
}) *std.Build.Step.Compile {
    const exe = ctx.b.addExecutable(.{
        .name = "floe-benchmarks",
        .root_module = ctx.b.createModule(cfg.module_options),
    });
    exe.root_module.addCSourceFiles(.{
        .files = &.{
            "src/shared/app/final_binary_type.cpp",
            "src/tests/benchmarks_main.cpp",
            "src/base/foundation/memory/allocators.cpp",
            "src/plugin/clap_interface/plugin_entry.cpp",
        },
        .flags = FlagsBuilder.init(ctx, cfg, .{
            .all_warnings = true,
            .ubsan = true,
            .cpp = true,
            .gen_cdb_fragments = true,
        }).flags.items,
    });
    exe.root_module.addCMacro("FINAL_BINARY_TYPE", "Benchmarks");
    exe.root_module.addConfigHeader(cfg.floe_config_h);
    exe.root_module.linkLibrary(deps.plugin);
    applyUniversalSettings(ctx, exe);

    return exe;
}

fn debugSymbolsSlice(
    b: *std.Build,
    maybe_debug_symbols: []const ?configure_binaries.DebugSymbols,
) []const configure_binaries.DebugSymbols {
    var result: std.ArrayList(configure_binaries.DebugSymbols) = .empty;
    for (maybe_debug_symbols) |d| if (d) |debug_symbols| result.append(b.allocator, debug_symbols) catch @panic("OOM");
    return result.items;
}

fn doTarget(
    ctx: *BuildContext,
    cfg: *const TargetConfig,
    top_level_steps: *const TopLevelSteps,
    options: *const Options,
) release_artifacts.Artifacts {
    const stb_sprintf = buildStbSprintf(ctx, cfg);
    const xxhash = buildXxhash(ctx, cfg);
    const tracy = buildTracy(ctx, cfg);
    const vitfx = buildVitfx(ctx, cfg);
    const pugl = buildPugl(ctx, cfg);
    const debug_info_lib = buildDebugInfo(ctx, cfg);
    const stb_image = buildStbImage(ctx, cfg);
    const dr_wav = buildDrWav(ctx, cfg);
    const miniz = buildMiniz(ctx, cfg);
    const flac = buildFlac(ctx, cfg);
    const fft_convolver = buildFftConvolver(ctx, cfg);

    const embedded_files = buildEmbeddedFiles(ctx, cfg);

    const zig_std = buildZigStd(ctx, cfg);

    const foundation_pch = buildFoundationPch(ctx, cfg);

    const base = buildBase(ctx, cfg, .{
        .stb_sprintf = stb_sprintf,
        .tracy = tracy,
        .debug_info_lib = debug_info_lib,
        .zig_std = zig_std,
        .foundation_pch = foundation_pch,
    });

    if (targetCanRunNatively(cfg.target)) {
        ctx.native_archiver = buildArchiver(ctx, cfg, .{ .miniz = miniz });
    }

    const bx = buildBx(ctx, cfg);
    const bimg = buildBimg(ctx, cfg, .{ .bx = bx });
    const bgfx = buildBgfx(ctx, cfg, .{ .bx = bx, .bimg = bimg });

    const shared = buildShared(ctx, cfg, .{
        .dr_wav = dr_wav,
        .flac = flac,
        .base = base,
        .miniz = miniz,
        .xxhash = xxhash,
        .foundation_pch = foundation_pch,
    });

    const plugin = buildPluginLib(ctx, cfg, .{
        .shared = shared,
        .base = base,
        .fft_convolver = fft_convolver,
        .embedded_files = embedded_files,
        .tracy = tracy,
        .pugl = pugl,
        .stb_image = stb_image,
        .vitfx = vitfx,
        .bgfx = bgfx,
        .foundation_pch = foundation_pch,
    });

    if (targetCanRunNatively(cfg.target)) {
        ctx.native_docs_generator = buildDocsGenerator(ctx, cfg, .{
            .shared = shared,
        });
    }

    const configured_packager = blk: {
        const exe = buildPackager(ctx, cfg, .{
            .shared = shared,
            .embedded_files = embedded_files,
        });

        const installed = configure_binaries.installProcessedExecutable(
            exe,
            .{ .description = "Floe Packager" },
            ctx.split_debug_symbols,
            cfg.install_subdir,
        );
        top_level_steps.install_bin.dependOn(installed.step);

        break :blk release_artifacts.Artifact{
            .out_filename = exe.out_filename,
            .path = installed.path,
            .debug_symbols = debugSymbolsSlice(ctx.b, &.{installed.debug_symbols}),
        };
    };

    {
        const exe = buildLicenseTool(ctx, cfg, .{
            .shared = shared,
        });

        const installed = configure_binaries.installProcessedExecutable(exe, null, false, cfg.install_subdir);
        top_level_steps.install_bin.dependOn(installed.step);
    }

    {
        const exe = buildPresetTool(ctx, cfg, .{
            .shared = shared,
            .embedded_files = embedded_files,
        });

        const installed = configure_binaries.installProcessedExecutable(exe, null, false, cfg.install_subdir);
        top_level_steps.install_bin.dependOn(installed.step);

        // IMPROVE: export preset-tool as a production artifact?
    }

    const configured_library_inspector = blk: {
        const exe = buildLibraryInspector(ctx, cfg, .{
            .shared = shared,
        });

        const installed = configure_binaries.installProcessedExecutable(
            exe,
            .{ .description = "Floe Library Inspector" },
            ctx.split_debug_symbols,
            cfg.install_subdir,
        );
        top_level_steps.install_bin.dependOn(installed.step);

        break :blk release_artifacts.Artifact{
            .out_filename = exe.out_filename,
            .path = installed.path,
            .debug_symbols = debugSymbolsSlice(ctx.b, &.{installed.debug_symbols}),
        };
    };

    const configured_clap: ?configure_binaries.ConfiguredPlugin = blk: {
        if (!options.sanitize_thread) {
            const dso = buildClap(ctx, cfg, .{ .plugin = plugin });

            const clap = configure_binaries.addConfiguredPlugin(
                ctx.b,
                .clap,
                dso,
                configure_binaries.CodesignInfo{ .description = "Floe CLAP Plugin" },
                ctx.split_debug_symbols,
                cfg.install_subdir,
            );
            top_level_steps.install_plugins.dependOn(clap.install_step);
            top_level_steps.install_clap.dependOn(clap.install_step);
            top_level_steps.install_all.dependOn(clap.install_step);
            break :blk clap;
        } else {
            break :blk null;
        }
    };

    // Standalone is for development-only at the moment, so we can save a bit of time by not building it
    // in production builds.
    {
        const exe = buildStandalone(ctx, cfg, .{ .plugin = plugin });

        const installed = configure_binaries.installProcessedExecutable(exe, null, false, cfg.install_subdir);
        top_level_steps.install_bin.dependOn(installed.step);

        const screenshot_id = options.screenshot_id;

        // Sees the test libraries and the real library and preset folders, but none of the real preferences, and
        // loads a preset that needs nothing installed unless another is given.
        if (targetCanRunNatively(cfg.target)) {
            const preset = options.screenshot_preset orelse "test_files/presets/sine.floe-preset";
            const out_path = options.screenshot_out orelse blk: {
                const stem = ctx.b.allocator.dupe(u8, screenshot_id orelse "window") catch @panic("OOM");
                std.mem.replaceScalar(u8, stem, ':', '-');
                ctx.b.root.root_dir.handle.createDirPath(ctx.b.graph.io, dev_screenshots_dir) catch |err|
                    std.debug.panic("Failed to create {s}: {s}", .{ dev_screenshots_dir, @errorName(err) });
                break :blk ctx.b.fmt("{s}/{s}.png", .{ dev_screenshots_dir, stem });
            };

            const home_path = std_extras.pathFromRoot(ctx.b, ctx.b.pathJoin(&.{
                constants.floe_cache_relative,
                "screenshot-floe-homes",
                "dev",
                "Floe",
            }));
            const real_home = realFloeHome(ctx.b);
            const make_home = std_extras.addStepCmd(ctx.b, "screenshot-home");
            make_home.addArgs(&.{ home_path, websiteScreenshotPrefs(ctx.b, real_home), real_home });
            make_home.has_side_effects = true;

            const run = ctx.b.addRunArtifact(exe);
            run.has_side_effects = true;
            run.step.dependOn(&make_home.step);
            run.setEnvironmentVariable("FLOE_HOME", home_path);
            run.addArgs(&.{
                "screenshot",
                if (std.fs.path.isAbsolute(out_path)) out_path else std_extras.pathFromRoot(ctx.b, out_path),
            });
            if (screenshot_id) |id| run.addArg(id);
            run.addFileArg2(
                if (std.fs.path.isAbsolute(preset)) ctx.b.graph.cwdRelativePath(preset) else ctx.b.path(preset),
                .{ .prefix = "--preset=" },
            );
            run.addArg("--log-level=warning");
            run.addPassthruArgs();
            top_level_steps.screenshot.dependOn(&run.step);
        }

        if (targetCanRunNatively(cfg.target)) doc_screenshots: {
            const screenshot_filter = screenshot_id;
            if (!options.doc_screenshots) {
                top_level_steps.gen_doc_screenshots.dependOn(&ctx.b.addFail(
                    gen_doc_screenshots_step_name ++ " needs -Ddoc-screenshots (or -Dscreenshot-presets)",
                ).step);
                break :doc_screenshots;
            }
            const custom_presets_dir = options.screenshot_presets;
            const presets_dir = custom_presets_dir orelse "website/screenshot-presets";
            // Source trees without the website folder, such as the nix package's, can't generate doc screenshots.
            if (custom_presets_dir == null) {
                ctx.b.root.root_dir.handle.access(ctx.b.graph.io, presets_dir, .{}) catch break :doc_screenshots;
            }
            const out_dir = if (custom_presets_dir != null) manual_screenshots_dir else "website/static/images/screenshots";
            // Each screenshot loads <presets dir>/<output stem>.floe-preset, or the only preset inside a
            // <output stem>/ subfolder, unless no_preset is set, for screenshots that don't show anything from the
            // preset.
            const DocScreenshot = struct {
                id_name: []const u8,
                out_name: ?[]const u8 = null, // output filename stem; defaults to id_name
                no_preset: bool = false,
                chord: []const u8 = &.{}, // MIDI note numbers to hold as note-ons on channel 1
            };
            const doc_screenshots = [_]DocScreenshot{
                .{ .id_name = "top-panel" },
                .{ .id_name = "top-panel-overview" },
                .{ .id_name = "main-menu", .no_preset = true },
                .{ .id_name = "save-preset" },
                .{ .id_name = "layer-top-controls" },
                .{ .id_name = "layer-main" },
                .{ .id_name = "layer-playback" },
                .{ .id_name = "layer-playback-granular-fixed" },
                .{ .id_name = "layer-lfo" },
                .{ .id_name = "layer-eq" },
                .{ .id_name = "layer-resonator" },
                .{ .id_name = "layer-arp" },
                .{ .id_name = "layer-config" },
                .{ .id_name = "layer-tab-menu" },
                .{ .id_name = "granular-controls" },
                .{ .id_name = "granular-random" },
                .{ .id_name = "granular-harmony" },
                .{ .id_name = "granular-variation" },
                .{ .id_name = "arp-step-settings" },
                .{ .id_name = "arp-sequence" },
                .{ .id_name = "arp-config" },
                .{ .id_name = "arp-fixed-notes" },
                .{ .id_name = "arp-sliced" },
                .{ .id_name = "layers" },
                .{ .id_name = "page-perform" },
                .{ .id_name = "perform-tab-and-arrows" },
                .{ .id_name = "page-layers" },
                .{ .id_name = "page-effects" },
                .{ .id_name = "knob" },
                .{ .id_name = "knob-menu" },
                .{ .id_name = "macros" },
                .{ .id_name = "macros-play" },
                .{ .id_name = "perform" },
                .{ .id_name = "perform-variation-strip" },
                .{ .id_name = "effects" },
                .{ .id_name = "effect-distortion" },
                .{ .id_name = "effect-bit-crush" },
                .{ .id_name = "effect-compressor" },
                .{ .id_name = "effect-filter" },
                .{ .id_name = "effect-stereo-widen" },
                .{ .id_name = "effect-chorus" },
                .{ .id_name = "effect-reverb" },
                .{ .id_name = "effect-delay" },
                .{ .id_name = "effect-convolution-reverb" },
                .{ .id_name = "effect-phaser" },
                .{ .id_name = "effect-eq" },
                .{ .id_name = "effect-limiter" },
                .{ .id_name = "key-range-controls" },
                .{ .id_name = "velocity-curve", .chord = &.{60} },
                .{ .id_name = "loop-mode-menu" },
                .{ .id_name = "looping" },
                .{ .id_name = "key-range-bars" },
                .{ .id_name = "key-range-enlarged" },
                .{ .id_name = "keyboard", .chord = &.{ 48, 55, 64, 71 } },
                .{ .id_name = "check-for-updates", .no_preset = true },
                .{ .id_name = "update-indicator" },
                .{ .id_name = "install-packages", .no_preset = true },
                .{ .id_name = "folders", .no_preset = true },
                .{ .id_name = "performance-controls", .no_preset = true },
                .{ .id_name = "reproducibility", .no_preset = true },
                .{ .id_name = "midi-cc", .no_preset = true },
                .{ .id_name = "mpe", .no_preset = true },
                .{ .id_name = "uninstall-preset-bank", .no_preset = true },
                .{ .id_name = "uninstall-library", .no_preset = true },
                .{ .id_name = "browser-full" },
                .{ .id_name = "browser-menu" },
                .{ .id_name = "browser-browse" },
                .{ .id_name = "preset-browser" },
                .{ .id_name = "perform:full", .out_name = "floe-whole-gui-1" },
                .{ .id_name = "layers:full", .out_name = "floe-whole-gui-2", .chord = &.{60} },
                .{ .id_name = "effects:full", .out_name = "floe-whole-gui-3" },
                .{ .id_name = "perform:full", .out_name = "floe-whole-gui-4" },
                .{ .id_name = "layer-eq:full", .out_name = "floe-whole-gui-5" },
                .{ .id_name = "browser-full:full", .out_name = "floe-whole-gui-6" },
                .{ .id_name = "folders:full", .out_name = "floe-whole-gui-7" },
            };

            const real_home: ?[]const u8 = if (custom_presets_dir == null) realFloeHome(ctx.b) else null;
            const isolated_prefs =
                if (custom_presets_dir) |dir| screenshotPrefs(ctx.b, dir) else websiteScreenshotPrefs(ctx.b, real_home.?);
            ctx.b.root.root_dir.handle.createDirPath(ctx.b.graph.io, out_dir) catch |err|
                std.debug.panic("Failed to create {s}: {s}", .{ out_dir, @errorName(err) });

            var matched_any = false;
            for (doc_screenshots) |shot| {
                const out_stem = shot.out_name orelse shot.id_name;
                if (screenshot_filter) |filter| {
                    if (!std.mem.eql(u8, filter, out_stem)) continue;
                }
                matched_any = true;
                if (shot.no_preset and custom_presets_dir != null) continue;
                const out_path = std_extras.pathFromRoot(ctx.b, ctx.b.fmt("{s}/{s}.png", .{ out_dir, out_stem }));
                const run = ctx.b.addRunArtifact(exe);
                run.has_side_effects = true;
                run.addArgs(&.{ "screenshot", out_path, shot.id_name });
                if (!shot.no_preset) {
                    const preset_path = docScreenshotPresetPath(ctx.b, presets_dir, out_stem);
                    run.addFileArg2(
                        if (std.fs.path.isAbsolute(preset_path))
                            ctx.b.graph.cwdRelativePath(preset_path)
                        else
                            ctx.b.path(preset_path),
                        .{ .prefix = "--preset=" },
                    );
                }
                // Named Floe, like a real home, since some screenshots show its folder paths.
                const home_path = std_extras.pathFromRoot(ctx.b, ctx.b.pathJoin(&.{
                    constants.floe_cache_relative,
                    "screenshot-floe-homes",
                    out_stem,
                    "Floe",
                }));
                const make_home = std_extras.addStepCmd(ctx.b, "screenshot-home");
                make_home.setName(ctx.b.fmt("make FLOE_HOME for {s}", .{out_stem}));
                make_home.addArgs(&.{ home_path, isolated_prefs });
                if (real_home) |h| make_home.addArg(h);
                make_home.has_side_effects = true;
                run.step.dependOn(&make_home.step);
                run.setEnvironmentVariable("FLOE_HOME", home_path);
                run.addArg("--fixed-window-size=1800");
                run.addArg("--log-level=warning");
                if (shot.chord.len != 0) {
                    run.addArg("--midi-stdin");
                    var midi_bytes = ctx.b.allocator.alloc(u8, shot.chord.len * 3) catch @panic("OOM");
                    for (shot.chord, 0..) |note, note_index| {
                        midi_bytes[note_index * 3 + 0] = 0x90; // Note On, channel 1
                        midi_bytes[note_index * 3 + 1] = note;
                        midi_bytes[note_index * 3 + 2] = 100; // velocity
                    }
                    run.setStdIn(.{ .bytes = midi_bytes });
                }
                top_level_steps.gen_doc_screenshots.dependOn(&run.step);
            }
            if (screenshot_filter) |filter| {
                if (!matched_any) {
                    std.debug.panic("No screenshot found matching '{s}'", .{filter});
                }
            }
        }
    }

    const vst3_sdk = buildVst3Sdk(ctx, cfg);
    const vst3_validator = buildVst3Validator(ctx, cfg, .{
        .base = base,
        .vst3_sdk = vst3_sdk,
    });

    const configured_vst3: ?configure_binaries.ConfiguredPlugin = blk: {
        if (!options.sanitize_thread) {
            const dso = buildVst3(ctx, cfg, .{
                .vst3_sdk = vst3_sdk,
                .plugin = plugin,
            });

            const vst3 = configure_binaries.addConfiguredPlugin(
                ctx.b,
                .vst3,
                dso,
                configure_binaries.CodesignInfo{ .description = "Floe VST3 Plugin" },
                ctx.split_debug_symbols,
                cfg.install_subdir,
            );
            top_level_steps.install_plugins.dependOn(vst3.install_step);
            top_level_steps.install_all.dependOn(vst3.install_step);

            // Test VST3
            {
                const run_tests = std_extras.createCommandWithStdoutToStderr(
                    ctx.b,
                    cfg.target,
                    "run VST3-Validator",
                );
                run_tests.addFileArg2(vst3_validator.getEmittedBin(), .{});
                vst3.addToRunStepArgs(run_tests);
                run_tests.setEnvironmentVariable("FLOE_PANIC_ABORT", "1");
                run_tests.expectExitCode(0);

                top_level_steps.test_vst3_validator.dependOn(&run_tests.step);
            }

            break :blk vst3;
        } else {
            top_level_steps.test_vst3_validator.dependOn(&ctx.b.addFail("VST3 tests not allowed with this configuration").step);
            break :blk null;
        }
    };

    const configured_au: ?configure_binaries.ConfiguredPlugin = blk: {
        if (cfg.target.os.tag == .macos and !options.sanitize_thread) {
            const dso = buildAu(ctx, cfg, .{ .plugin = plugin });

            const au = configure_binaries.addConfiguredPlugin(
                ctx.b,
                .au,
                dso,
                null,
                ctx.split_debug_symbols,
                cfg.install_subdir,
            );
            top_level_steps.install_plugins.dependOn(au.install_step);
            top_level_steps.install_all.dependOn(au.install_step);

            if (builtin.target.os.tag == .macos) {
                const install_prefix: std.Build.LazyPath = .{ .relative = .{ .base = .install_prefix } };
                const installed_au_path = install_prefix.path(
                    ctx.b,
                    configure_binaries.installSubPath(ctx.b, cfg.install_subdir, "Components/Floe.component"),
                );

                // The install prefix is only known at make time, so it's checked then.
                const check_prefix = std_extras.addStepCmd(ctx.b, "check-au-prefix");
                check_prefix.addDirectoryArg2(install_prefix, .{ .make_absolute = true });

                // We need to make sure that the audio component service is aware of the new AU.
                // Unfortunately, it doesn't do this automatically sometimes and if we were to run a validator
                // right now it might not find the component. We need to kill the service so
                // that it will rescan for installed AUs. The command on the terminal to do this is:
                // killall -9 AudioComponentRegistrar. That is, send SIGKILL to the process named
                // AudioComponentRegistrar.
                const kill_registrar = ctx.b.addSystemCommand(&.{ "killall", "-9", "AudioComponentRegistrar" });
                // We explicitly set the 'check' to an empty array which means that we do not care
                // about the exit code or output of this command. Sometimes it can fail with: "No
                // matching processes belonging to you were found" - which is fine.
                kill_registrar.stdio = .{
                    .check = std.ArrayList(std.Build.Step.Run.StdIo.Check).empty,
                };
                kill_registrar.has_side_effects = true;
                kill_registrar.step.dependOn(&check_prefix.step);
                kill_registrar.step.dependOn(au.install_step);

                // Pluginval AU
                {
                    // Pluginval puts all of it's output in stdout, not stderr.
                    const run = std_extras.createCommandWithStdoutToStderr(ctx.b, cfg.target, "run pluginval AU");

                    addPluginvalCommand(run, cfg.target, options.use_system_pluginval);

                    run.addArg("--validate");
                    run.addDirectoryArg2(installed_au_path, .{ .make_absolute = true });
                    run.setEnvironmentVariable("FLOE_PANIC_ABORT", "1");

                    run.step.dependOn(&kill_registrar.step);
                    run.expectExitCode(0);

                    top_level_steps.pluginval_au.dependOn(&run.step);
                }

                // auval
                {
                    const run_auval = std_extras.createCommandWithStdoutToStderr(ctx.b, cfg.target, "run auval");
                    run_auval.addArgs(&.{
                        "auval",
                        "-v",
                        constants.floe_au_type,
                        constants.floe_au_subtype,
                        constants.floe_au_manufacturer_code,
                    });
                    run_auval.setEnvironmentVariable("FLOE_PANIC_ABORT", "1");
                    run_auval.step.dependOn(&kill_registrar.step);
                    run_auval.expectExitCode(0);

                    top_level_steps.auval.dependOn(&run_auval.step);
                }
            } else {
                const fail = ctx.b.addFail("AU tests can only be run on macOS hosts");
                top_level_steps.pluginval_au.dependOn(&fail.step);
                top_level_steps.auval.dependOn(&fail.step);
            }

            break :blk au;
        } else {
            const fail = ctx.b.addFail("AU tests not allowed with this configuration");
            top_level_steps.pluginval_au.dependOn(&fail.step);
            top_level_steps.auval.dependOn(&fail.step);
            break :blk null;
        }
    };

    const configured_windows_installer: ?release_artifacts.Artifact = blk: {
        if (cfg.target.os.tag == .windows) {
            const uninstaller = blk2: {
                const exe = buildWindowsUninstaller(ctx, cfg, .{
                    .base = base,
                    .shared = shared,
                    .stb_image = stb_image,
                });

                const codesigned_exe = configure_binaries.maybeAddWindowsCodesign(
                    exe,
                    .{ .description = "Floe Uninstaller" },
                );

                const install = configure_binaries.addInstallBinFile(ctx.b, cfg.install_subdir, codesigned_exe, exe.out_filename);
                top_level_steps.install_bin.dependOn(&install.step);

                break :blk2 .{
                    .step = exe,
                    .codesigned_path = codesigned_exe,
                    .debug_symbols = configure_binaries.splitDebugSymbols(
                        exe,
                        exe.out_filename,
                        ctx.split_debug_symbols,
                    ).debug_symbols,
                };
            };

            const installer = buildWindowsInstaller(ctx, cfg, .{
                .stb_image = stb_image,
                .shared = shared,
                .base = base,
                .uninstaller = uninstaller.step,
                .codesigned_uninstaller = uninstaller.codesigned_path,
                .configured_clap = configured_clap,
                .configured_vst3 = configured_vst3,
            });

            const codesigned_path = configure_binaries.maybeAddWindowsCodesign(
                installer,
                .{ .description = "Floe Installer" },
            );

            // Installer tests
            {
                const run_installer = std.Build.Step.Run.create(ctx.b, ctx.b.fmt("run {s}", .{installer.name}));
                run_installer.addFileArg2(codesigned_path, .{});
                run_installer.addArg("--autorun");
                run_installer.expectExitCode(0);

                // IMPROVE actually test for installation

                const run_uninstaller = std.Build.Step.Run.create(
                    ctx.b,
                    ctx.b.fmt("run {s}", .{uninstaller.step.name}),
                );
                run_uninstaller.addFileArg2(uninstaller.codesigned_path, .{});
                run_uninstaller.addArg("--autorun");
                run_uninstaller.expectExitCode(0);
                run_uninstaller.step.dependOn(&run_installer.step);

                top_level_steps.test_windows_install.dependOn(&run_uninstaller.step);
            }

            // Install
            {
                const install = configure_binaries.addInstallBinFile(ctx.b, cfg.install_subdir, codesigned_path, installer.out_filename);
                top_level_steps.install_bin.dependOn(&install.step);
            }

            break :blk release_artifacts.Artifact{
                .out_filename = installer.out_filename,
                .path = codesigned_path,
                .debug_symbols = debugSymbolsSlice(ctx.b, &.{
                    configure_binaries.splitDebugSymbols(
                        installer,
                        installer.out_filename,
                        ctx.split_debug_symbols,
                    ).debug_symbols,
                    uninstaller.debug_symbols,
                }),
            };
        } else {
            top_level_steps.test_windows_install.dependOn(
                &ctx.b.addFail("Windows installer tests not allowed with this configuration").step,
            );
            break :blk null;
        }
    };

    // We don't need tests in production builds so we can save some build time here.
    if (ctx.build_mode != .production) {
        const exe = buildTests(ctx, cfg, .{ .plugin = plugin });

        const test_binary = exe.getEmittedBin();

        const install = configure_binaries.addInstallBinFile(ctx.b, cfg.install_subdir, test_binary, exe.out_filename);
        top_level_steps.install_bin.dependOn(&install.step);

        const add_tests_args = struct {
            pub fn do(run: *std.Build.Step.Run, clap_plugin: ?configure_binaries.ConfiguredPlugin) void {
                const b2 = run.step.owner;
                run.addArg("--log-level=debug");

                // We output JUnit XML in a unique location so test runs don't clobber each other. These files
                // can be collected by searching the .zig-cache directory for .junit.xml files.
                _ = run.addOutputFileArg2("unit-tests.junit.xml", .{ .prefix = "--junit-xml-output-path=" });

                if (clap_plugin) |p|
                    p.addToRunStepArgsWithPrefix(run, "--clap-plugin-path=");

                run.addDirectoryArg2(b2.path("test_files"), .{ .prefix = "--test-files-folder-path=" });

                // Add additional arguments to the tests that were given to zig build after "--".
                run.addPassthruArgs();
            }
        }.do;

        // Run unit tests
        {
            const run_tests = std.Build.Step.Run.create(ctx.b, "run unit tests");
            run_tests.addFileArg2(test_binary, .{});
            add_tests_args(run_tests, configured_clap);

            run_tests.expectExitCode(0);

            top_level_steps.test_step.dependOn(&run_tests.step);
        }

        // Coverage tests
        if (builtin.target.os.tag == .linux) {
            const run_coverage = ctx.b.addSystemCommand(&.{
                "kcov",
                ctx.b.fmt("--include-pattern={s}", .{std_extras.pathFromRoot(ctx.b, "src")}),
                ctx.b.fmt("{s}/coverage-out", .{constants.floe_cache_relative}),
            });
            run_coverage.addFileArg2(test_binary, .{});
            add_tests_args(run_coverage, configured_clap);
            run_coverage.expectExitCode(0);
            top_level_steps.coverage.dependOn(&run_coverage.step);
        } else {
            top_level_steps.coverage.dependOn(&ctx.b.addFail("coverage not supported on this OS").step);
        }

        // Valgrind test
        if (!options.sanitize_thread) {
            const run = ctx.b.addSystemCommand(&.{
                "valgrind",
                "--leak-check=full",
                "--fair-sched=yes",
                "--num-callers=25",
                "--gen-suppressions=all",
                ctx.b.fmt("--suppressions={s}", .{std_extras.pathFromRoot(ctx.b, "valgrind.supp")}),
                "--error-exitcode=1",
                "--exit-on-first-error=no",
            });
            run.addFileArg2(test_binary, .{});
            add_tests_args(run, configured_clap);
            run.expectExitCode(0);

            top_level_steps.valgrind.dependOn(&run.step);
        } else {
            top_level_steps.valgrind.dependOn(
                &ctx.b.addFail("valgrind not allowed for this build configuration").step,
            );
        }
    }

    // Benchmarks (not needed in production builds).
    if (ctx.build_mode != .production) {
        const exe = buildBenchmarks(ctx, cfg, .{ .plugin = plugin });

        const benchmark_binary = exe.getEmittedBin();

        const install = configure_binaries.addInstallBinFile(ctx.b, cfg.install_subdir, benchmark_binary, exe.out_filename);
        top_level_steps.install_bin.dependOn(&install.step);

        // Run benchmarks
        {
            const run_benchmarks = std.Build.Step.Run.create(ctx.b, "run benchmarks");
            run_benchmarks.addFileArg2(benchmark_binary, .{});

            // Forward user args passed after "--" to zig build.
            run_benchmarks.addPassthruArgs();

            top_level_steps.benchmark.dependOn(&run_benchmarks.step);
        }
    }

    // Clap Validator test
    if (configured_clap) |p| {
        const run = std_extras.createCommandWithStdoutToStderr(ctx.b, cfg.target, "run clap-validator");
        if (ctx.b.findProgram(.{ .names = &.{"clap-validator"} })) |program| {
            run.addArg(program); // Use system-installed clap-validator.
        } else if (cfg.target.os.tag == .windows) {
            if (ctx.b.lazyDependency("clap_validator_windows", .{})) |dep| {
                run.addFileArg2(dep.path("clap-validator.exe"), .{});
            }
        } else if (cfg.target.os.tag == .macos) {
            if (ctx.b.lazyDependency("clap_validator_macos", .{})) |dep| {
                const bin_path = dep.path("clap-validator");
                run.addFileArg2(bin_path, .{});
                run.step.dependOn(&chmodExeStep(ctx.b, bin_path).step);
            }
        } else if (cfg.target.os.tag == .linux) {
            if (ctx.b.lazyDependency("clap_validator_linux", .{})) |dep| {
                const bin_path = dep.path("clap-validator");
                run.addFileArg2(bin_path, .{});
                run.step.dependOn(&chmodExeStep(ctx.b, bin_path).step);
            }
        } else {
            @panic("Unsupported OS for clap-validator");
        }

        run.addArgs(&.{
            "validate",
            // Clap Validator seems to have a bug that crashes the program.
            // https://github.com/free-audio/clap-validator/issues/21
            // We workaround this by skipping process and param tests. Additionally, we disable this test
            // because we have a good reason to behave in a different way. Each instance of our plugin as an
            // ID - we store that in the state so that loading a DAW project retains the instance IDs. But if a
            // new instance is created and only its parameters are set, then our state will differ in terms of
            // the instance ID - and that's okay. We don't want to fail because of this. state-reproducibility-
            // flush: Randomizes a plugin's parameters, saves its state, recreates the plugin instance, sets the
            // same parameters as before, saves the state again, and then asserts that the two states are
            // identical. The parameter values are set updated using the process function to create the first
            // state, and using the flush function to create the second state.
            "--test-filter",
            ".*(process|param|state-reproducibility-flush).*",
            "--invert-filter",
        });
        p.addToRunStepArgs(run);
        run.setEnvironmentVariable("FLOE_PANIC_ABORT", "1");
        run.expectExitCode(0);

        top_level_steps.clap_val.dependOn(&run.step);
    } else {
        top_level_steps.clap_val.dependOn(
            &ctx.b.addFail("clap-validator not allowed for this build configuration").step,
        );
    }

    // Pluginval test
    if (configured_vst3) |p| {
        // Pluginval puts all of it's output in stdout, not stderr.
        const run = std_extras.createCommandWithStdoutToStderr(ctx.b, cfg.target, "run pluginval");

        addPluginvalCommand(run, cfg.target, options.use_system_pluginval);

        // In headless environments such as CI, GUI tests always fail on Linux so we skip them.
        if (builtin.target.os.tag == .linux and std_extras.env(ctx.b, "DISPLAY") == null) {
            run.addArg("--skip-gui-tests");
        }

        run.addArg("--validate");
        p.addToRunStepArgs(run);
        run.setEnvironmentVariable("FLOE_PANIC_ABORT", "1");
        run.expectExitCode(0);

        top_level_steps.pluginval.dependOn(&run.step);
    } else {
        top_level_steps.pluginval.dependOn(
            &ctx.b.addFail("pluginval not allowed for this build configuration").step,
        );
    }

    // clang-tidy
    {
        const clang_tidy_step = check_steps.addClangTidyStep(ctx.b, cfg.cdb_dir);
        clang_tidy_step.dependOn(ctx.compile_all);
        top_level_steps.clang_tidy.dependOn(clang_tidy_step);
    }

    return .{
        .windows_installer = configured_windows_installer,
        .au = configured_au,
        .vst3 = configured_vst3,
        .clap = configured_clap,
        .packager = configured_packager,
        .library_inspector = configured_library_inspector,
    };
}

fn addRunScript(
    script_exe: *std.Build.Step.Compile,
    top_level_step: *std.Build.Step,
    command: []const u8,
) void {
    const b = top_level_step.owner;

    const run_step = b.addRunArtifact(script_exe);
    run_step.addArg(command);

    run_step.addPassthruArgs();

    // Our scripts assume they are run from the repository root.
    run_step.setCwd(b.path("."));

    // Provide the path to the Zig executable for any scripts that may need to invoke Zig.
    run_step.setEnvironmentVariable("ZIG_EXE", b.graph.zig_exe);

    top_level_step.dependOn(&run_step.step);
}

fn chmodExeStep(b: *std.Build, path: std.Build.LazyPath) *std.Build.Step.Run {
    const mod = b.addSystemCommand(&.{ "chmod", "+x" });
    mod.addFileArg2(path, .{});
    return mod;
}

fn onNixOS(io: std.Io) bool {
    if (builtin.target.os.tag != .linux) return false;
    std.Io.Dir.accessAbsolute(io, "/etc/NIXOS", .{}) catch return false;
    return true;
}

fn addPluginvalCommand(run: *std.Build.Step.Run, target: std.Target, use_system: bool) void {
    const b = run.step.owner;

    const system_program = if (use_system) b.findProgram(.{ .names = &.{"pluginval"} }) else null;

    if (system_program) |program| {
        run.addArg(program); // We found a system installation.
    } else if (target.os.tag == .windows) {
        if (b.lazyDependency("pluginval_windows", .{})) |dep| {
            run.addFileArg2(dep.path("pluginval.exe"), .{});
        }
    } else if (target.os.tag == .macos) {
        if (b.lazyDependency("pluginval_macos", .{})) |dep| {
            const bin_path = dep.path("Contents/MacOS/pluginval");
            run.addFileArg2(bin_path, .{});
            run.step.dependOn(&chmodExeStep(b, bin_path).step);
        }
    } else if (target.os.tag == .linux) {
        if (b.lazyDependency("pluginval_linux", .{})) |dep| {
            const bin_path = dep.path("pluginval");
            run.addFileArg2(bin_path, .{});
            run.step.dependOn(&chmodExeStep(b, bin_path).step);
        }
    } else {
        @panic("Unsupported OS for pluginval");
    }
}

// On Windows, command-line arguments are only UTF-8 if the manifest says so.
const windows_tool_manifest =
    \\<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
    \\<assembly xmlns="urn:schemas-microsoft-com:asm.v1" manifestVersion="1.0">
    \\    <application xmlns="urn:schemas-microsoft-com:asm.v3">
    \\        <windowsSettings>
    \\            <activeCodePage xmlns="http://schemas.microsoft.com/SMI/2019/WindowsSettings">UTF-8</activeCodePage>
    \\        </windowsSettings>
    \\    </application>
    \\</assembly>
;

fn windowsManifestContent(b: *std.Build, args: struct {
    name: []const u8,
    description: []const u8,
    require_admin: bool,
}) []const u8 {
    return b.fmt(
        \\ <?xml version="1.0" encoding="UTF-8" standalone="yes"?>
        \\ <assembly xmlns="urn:schemas-microsoft-com:asm.v1" manifestVersion="1.0">
        \\ <assemblyIdentity
        \\     version="1.0.0.0"
        \\     processorArchitecture="amd64"
        \\     name="{[id]s}.{[name]s}"
        \\     type="win32"
        \\ />
        \\ <description>{[description]s}</description>
        \\ <dependency>
        \\     <dependentAssembly>
        \\         <assemblyIdentity
        \\             type="win32"
        \\             name="Microsoft.Windows.Common-Controls"
        \\             version="6.0.0.0"
        \\             processorArchitecture="amd64"
        \\             publicKeyToken="6595b64144ccf1df"
        \\             language="*"
        \\         />
        \\     </dependentAssembly>
        \\ </dependency>
        \\ <compatibility xmlns="urn:schemas-microsoft-com:compatibility.v1">
        \\     <application>
        \\         <!-- Windows 10, 11 -->
        \\         <supportedOS Id="{{8e0f7a12-bfb3-4fe8-b9a5-48fd50a15a9a}}"/>
        \\         <!-- Windows 8.1 -->
        \\         <supportedOS Id="{{1f676c76-80e1-4239-95bb-83d0f6d0da78}}"/>
        \\         <!-- Windows 8 -->
        \\         <supportedOS Id="{{4a2f28e3-53b9-4441-ba9c-d69d4a4a6e38}}"/>
        \\     </application>
        \\ </compatibility>
        \\ <trustInfo xmlns="urn:schemas-microsoft-com:asm.v3">
        \\     <security>
        \\         <requestedPrivileges>
        \\         <requestedExecutionLevel level="{[execution_level]s}" uiAccess="false" />
        \\         </requestedPrivileges>
        \\     </security>
        \\ </trustInfo>
        \\ <asmv3:application>
        \\     <asmv3:windowsSettings xmlns="http://schemas.microsoft.com/SMI/2016/WindowsSettings">
        \\         <dpiAwareness>PerMonitorV2</dpiAwareness>
        \\         <longPathAware>true</longPathAware>
        \\     </asmv3:windowsSettings>
        \\     <asmv3:windowsSettings xmlns="http://schemas.microsoft.com/SMI/2019/WindowsSettings">
        \\         <activeCodePage>UTF-8</activeCodePage>
        \\     </asmv3:windowsSettings>
        \\ </asmv3:application>
        \\ </assembly>
    , .{
        .id = constants.floe_clap_id,
        .name = args.name,
        .description = args.description,
        .execution_level = if (args.require_admin) "requireAdministrator" else "asInvoker",
    });
}

fn addWindowsEmbedInfo(step: *std.Build.Step.Compile, info: struct {
    name: []const u8,
    description: []const u8,
    icon_path: ?std.Build.LazyPath,
}) !void {
    if (step.rootModuleTarget().os.tag != .windows) return;

    const b = step.step.owner;
    const arena = b.allocator;

    var wf = b.addWriteFiles();

    var data: std.ArrayList(u8) = .empty;

    try data.print(arena,
        \\ #include <windows.h>
        \\ 
        \\ VS_VERSION_INFO VERSIONINFO
        \\  FILEVERSION {[major]d},{[minor]d},{[patch]d},0
        \\  PRODUCTVERSION {[major]d},{[minor]d},{[patch]d},0
        \\ BEGIN
        \\     BLOCK "StringFileInfo"
        \\     BEGIN
        \\         BLOCK "040904b0"
        \\         BEGIN
        \\             VALUE "CompanyName", "{[vendor]s}\0"
        \\             VALUE "FileDescription", "{[description]s}\0"
        \\             VALUE "FileVersion", "{[major]d}.{[minor]d}.{[patch]d}\0"
        \\             VALUE "LegalCopyright", "{[copyright]s} © {[this_year]d}\0"
        \\             VALUE "ProductName", "{[name]s}\0"
        \\             VALUE "ProductVersion", "{[major]d}.{[minor]d}.{[patch]d}\0"
        \\         END
        \\     END
        \\     BLOCK "VarFileInfo"
        \\     BEGIN
        \\         VALUE "Translation", 0x409, 1200
        \\     END
        \\ END
    , .{
        .major = if (step.version != null) step.version.?.major else 0,
        .minor = if (step.version != null) step.version.?.minor else 0,
        .patch = if (step.version != null) step.version.?.patch else 0,
        .description = info.description,
        .name = info.name,
        .this_year = 1970 + @divTrunc(std.Io.Clock.real.now(b.graph.io).toSeconds(), 60 * 60 * 24 * 365),
        .copyright = constants.floe_copyright,
        .vendor = constants.floe_vendor,
    });

    var rc_include_paths_buffer: [1]std.Build.LazyPath = undefined;
    var rc_include_paths = std.ArrayList(std.Build.LazyPath).initBuffer(&rc_include_paths_buffer);

    if (info.icon_path) |p| {
        try data.print(arena, "\nicon_id ICON \"icon.ico\"\n", .{});
        _ = wf.addCopyFile(p, "icon.ico");
        try rc_include_paths.appendBounded(p);
    }

    const rc_path = wf.add(b.fmt("{s}.rc", .{step.name}), data.items);

    step.root_module.addWin32ResourceFile(.{
        .file = rc_path,
        .include_paths = rc_include_paths.items,
    });
}

// Note that we don't use ResolvedTarget.query.isNative() because it's too strict regarding CPU features. For
// example, even in 'native' mode on Linux we using a baseline x86_64 CPU so valgrind works well; isNative() would
// return false even though the target can run natively.
fn targetCanRunNatively(target: std.Target) bool {
    return target.cpu.arch == builtin.target.cpu.arch and target.os.tag == builtin.target.os.tag;
}

// Returns <presets_dir>/<stem>.floe-preset, or else the single .floe-preset anywhere inside <presets_dir>/<stem>/.
// Floe displays the preset's file name and parent folder, so the subfolder form lets a screenshot show a real
// preset name such as "Drones/Faded Silhouettes".
fn docScreenshotPresetPath(b: *std.Build, presets_dir: []const u8, stem: []const u8) []const u8 {
    const flat_path = b.fmt("{s}/{s}.floe-preset", .{ presets_dir, stem });
    if (b.root.root_dir.handle.access(b.graph.io, flat_path, .{})) |_| return flat_path else |_| {}

    const subfolder_path = b.fmt("{s}/{s}", .{ presets_dir, stem });
    var subfolder = b.root.root_dir.handle.openDir(b.graph.io, subfolder_path, .{ .iterate = true }) catch
        std.debug.panic("No screenshot preset: expected {s} or a {s}/ folder", .{ flat_path, subfolder_path });
    defer subfolder.close(b.graph.io);
    var walker = subfolder.walk(b.allocator) catch @panic("OOM");
    defer walker.deinit();
    var found: ?[]const u8 = null;
    while (walker.next(b.graph.io) catch |err| std.debug.panic("Failed to read {s}/: {s}", .{ subfolder_path, @errorName(err) })) |entry| {
        if (entry.kind != .file or !std.mem.endsWith(u8, entry.basename, ".floe-preset")) continue;
        if (found != null) std.debug.panic("More than one .floe-preset inside {s}/", .{subfolder_path});
        found = b.pathJoin(&.{ subfolder_path, entry.path });
    }
    return found orelse std.debug.panic("No .floe-preset inside {s}/", .{subfolder_path});
}

// The presets folder's floe.ini (empty if there's none), with its scan folder paths made absolute.
fn screenshotPrefs(b: *std.Build, presets_dir: []const u8) []const u8 {
    const ini_path = b.pathJoin(&.{ presets_dir, "floe.ini" });
    const ini = b.root.root_dir.handle.readFileAlloc(b.graph.io, ini_path, b.allocator, .limited(1024 * 1024)) catch |err| switch (err) {
        error.FileNotFound => return "",
        else => std.debug.panic("Failed to read {s}: {s}", .{ ini_path, @errorName(err) }),
    };
    const abs_presets_dir = b.root.root_dir.handle.realPathFileAlloc(b.graph.io, presets_dir, b.allocator) catch |err|
        std.debug.panic("Failed to resolve {s}: {s}", .{ presets_dir, @errorName(err) });

    var result: std.ArrayList(u8) = .empty;
    var lines = std.mem.splitScalar(u8, ini, '\n');
    while (lines.next()) |raw_line| {
        const line = std.mem.trimEnd(u8, raw_line, "\r");
        const equals = std.mem.indexOfScalar(u8, line, '=') orelse {
            result.print(b.allocator, "{s}\n", .{line}) catch @panic("OOM");
            continue;
        };
        const key = std.mem.trim(u8, line[0..equals], " \t");
        const value = std.mem.trim(u8, line[equals + 1 ..], " \t");
        if (std.mem.eql(u8, key, "extra-libraries-folder") or std.mem.eql(u8, key, "extra-presets-folder")) {
            const abs_value = std.fs.path.resolve(b.allocator, &.{ abs_presets_dir, value }) catch @panic("OOM");
            result.print(b.allocator, "{s} = {s}\n", .{ key, abs_value }) catch @panic("OOM");
        } else {
            result.print(b.allocator, "{s}\n", .{line}) catch @panic("OOM");
        }
    }
    return result.items;
}

// The real Floe folder, as listed in website/docs/installation/file-locations.mdx. FLOE_HOME uses the same layout.
fn realFloeHome(b: *std.Build) []const u8 {
    if (std_extras.env(b, "FLOE_HOME")) |home| return home;
    const root = switch (builtin.target.os.tag) {
        .linux => std_extras.env(b, "HOME") orelse @panic("HOME is not set"),
        .macos => "/Users/Shared",
        .windows => std_extras.env(b, "PUBLIC") orelse "C:\\Users\\Public",
        else => @panic("Unsupported OS for doc screenshots"),
    };
    return b.pathJoin(&.{ root, "Floe" });
}

// Website screenshots see the real extra scan folders plus the test libraries, but none of the real preferences,
// so personal settings can't change how they look. The real default folders are linked in by
// ScreenshotFloeHome: as extra folders, the preset browser groups their banks differently.
fn websiteScreenshotPrefs(b: *std.Build, home: []const u8) []const u8 {
    var result: std.ArrayList(u8) = .empty;
    result.print(b.allocator, "extra-libraries-folder = {s}\n", .{std_extras.pathFromRoot(b, "test_files/libraries")}) catch @panic("OOM");

    const ini_path = b.pathJoin(&.{ home, "Preferences", "floe.ini" });
    const ini = std.Io.Dir.cwd().readFileAlloc(b.graph.io, ini_path, b.allocator, .limited(1024 * 1024)) catch |err| switch (err) {
        error.FileNotFound => return result.items,
        else => std.debug.panic("Failed to read {s}: {s}", .{ ini_path, @errorName(err) }),
    };
    var lines = std.mem.splitScalar(u8, ini, '\n');
    while (lines.next()) |raw_line| {
        const line = std.mem.trimEnd(u8, raw_line, "\r");
        const equals = std.mem.indexOfScalar(u8, line, '=') orelse continue;
        const key = std.mem.trim(u8, line[0..equals], " \t");
        if (std.mem.eql(u8, key, "extra-libraries-folder") or std.mem.eql(u8, key, "extra-presets-folder"))
            result.print(b.allocator, "{s}\n", .{line}) catch @panic("OOM");
    }
    return result.items;
}
