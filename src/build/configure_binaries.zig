// Copyright 2025-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

const std = @import("std");
const builtin = @import("builtin");

const constants = @import("constants.zig");
const std_extras = @import("std_extras.zig");

pub const PluginType = enum { clap, vst3, au };

pub const CodesignInfo = struct {
    description: []const u8,
};

pub const DebugSymbols = struct {
    path: std.Build.LazyPath,
    name: []const u8,
    is_dir: bool,
};

pub const SplitBinary = struct {
    bin: std.Build.LazyPath,
    debug_symbols: ?DebugSymbols,
};

// When enabled, the returned binary has no debug info and the debug info is returned separately, ready for uploading
// to Sentry. Sentry matches them using the binary's build ID (ELF), UUID (Mach-O) or PDB signature (PE).
pub fn splitDebugSymbols(
    compile_step: *std.Build.Step.Compile,
    name: []const u8,
    enabled: bool,
) SplitBinary {
    const b = compile_step.step.owner;
    const bin = compile_step.getEmittedBin();
    if (!enabled) return .{ .bin = bin, .debug_symbols = null };

    switch (compile_step.rootModuleTarget().os.tag) {
        .linux => {
            const cmd = b.addSystemCommand(&.{ "llvm-objcopy", "--strip-debug" });
            cmd.addFileArg2(bin, .{});
            const stripped = cmd.addOutputFileArg2(compile_step.out_filename, .{});
            // The unstripped binary is a valid debug companion and has the same build ID.
            return .{
                .bin = stripped,
                .debug_symbols = .{ .path = bin, .name = name, .is_dir = false },
            };
        },
        .macos => {
            // Mach-O binaries never contain DWARF; instead they reference the object files. dsymutil collects that
            // into a dSYM bundle, which must happen while the object files still exist.
            const cmd = b.addSystemCommand(&.{"dsymutil"});
            cmd.addFileArg2(bin, .{});
            cmd.addArg("-o");
            const dsym_name = b.fmt("{s}.dSYM", .{name});
            const dsym = cmd.addOutputDirectoryArg2(dsym_name, .{});
            return .{
                .bin = bin,
                .debug_symbols = .{ .path = dsym, .name = dsym_name, .is_dir = true },
            };
        },
        .windows => {
            // Production Windows builds don't embed DWARF, the PDB has everything.
            return .{
                .bin = bin,
                .debug_symbols = .{
                    .path = compile_step.getEmittedPdb(),
                    // Matches the name the binary records for its PDB.
                    .name = b.fmt("{s}.pdb", .{compile_step.name}),
                    .is_dir = false,
                },
            };
        },
        else => return .{ .bin = bin, .debug_symbols = null },
    }
}

pub fn maybeAddWindowsCodesign(
    compile_step: *std.Build.Step.Compile,
    sign_info: CodesignInfo,
) std.Build.LazyPath {
    const binary_path = compile_step.getEmittedBin();

    if (compile_step.rootModuleTarget().os.tag != .windows) {
        return binary_path;
    }

    const b = compile_step.step.owner;

    // Windows codesigning requires signtool.exe with Azure Code Signing, which is only available on Windows.
    if (builtin.target.os.tag != .windows) {
        return binary_path;
    }

    const azure_endpoint = std_extras.validEnvVar(
        b,
        "AZURE_ENDPOINT",
        .{
            .decode_base64 = false,
            .warn_desc = "skipping codesigning",
            .step_to_put_warn = &compile_step.step,
        },
    ) orelse return binary_path;

    const azure_code_signing_name = std_extras.validEnvVar(
        b,
        "AZURE_CODE_SIGNING_NAME",
        .{
            .decode_base64 = false,
            .warn_desc = "skipping codesigning",
            .step_to_put_warn = &compile_step.step,
        },
    ) orelse return binary_path;

    const azure_cert_profile_name = std_extras.validEnvVar(
        b,
        "AZURE_CERT_PROFILE_NAME",
        .{
            .decode_base64 = false,
            .warn_desc = "skipping codesigning",
            .step_to_put_warn = &compile_step.step,
        },
    ) orelse return binary_path;

    const azure_dlib_path = std_extras.validEnvVar(
        b,
        "AZURE_DLIB_PATH",
        .{
            .decode_base64 = false,
            .warn_desc = "skipping codesigning",
            .step_to_put_warn = &compile_step.step,
        },
    ) orelse return binary_path;

    const metadata_json = b.fmt(
        \\{{
        \\    "Endpoint": "{s}",
        \\    "CodeSigningAccountName": "{s}",
        \\    "CertificateProfileName": "{s}"
        \\}}
    , .{ azure_endpoint, azure_code_signing_name, azure_cert_profile_name });

    const metadata_path = b.addWriteFiles().add("metadata.json", metadata_json);

    // Requires at least the .NET 6.0 runtime and signtool.exe version 10.0.2261.755 or later.
    // signtool.exe modifies the file in-place, so we use InPlaceCmd to get proper input/output behaviour.
    const cmd = std_extras.InPlaceCmd.create(b, .{
        .name = "signtool-codesign",
        .out_file_is_dir = false,
        .out_file_name = compile_step.out_filename,
    });

    cmd.run.addArgs(&.{ "signtool.exe", "sign", "/v", "/debug", "/fd", "SHA256" });
    // /td must be declared after /tr, otherwise the timestamp uses SHA1 instead of SHA256.
    cmd.run.addArgs(&.{ "/tr", "http://timestamp.acs.microsoft.com", "/td", "SHA256" });
    cmd.run.addArgs(&.{ "/d", sign_info.description, "/du", constants.floe_homepage_url });
    cmd.run.addArg("/dlib");
    cmd.run.addArg(azure_dlib_path);
    cmd.run.addArg("/dmdf");
    cmd.run.addFileArg2(metadata_path, .{});
    cmd.addInputArg(binary_path, false);

    cmd.run.expectExitCode(0);

    return cmd.output_file;
}

pub fn maybeProcessExecutable(
    compile_step: *std.Build.Step.Compile,
    codesign: ?CodesignInfo,
    split_debug_symbols: bool,
) SplitBinary {
    const split = splitDebugSymbols(compile_step, compile_step.out_filename, split_debug_symbols);
    return .{
        .bin = switch (compile_step.rootModuleTarget().os.tag) {
            .windows => if (codesign) |c| maybeAddWindowsCodesign(compile_step, c) else split.bin,
            else => split.bin,
        },
        .debug_symbols = split.debug_symbols,
    };
}

// A non-empty install_subdir nests a target's files inside the install prefix, so that several targets can be
// installed by one build without writing to the same paths.
pub fn installSubPath(b: *std.Build, install_subdir: []const u8, sub_path: []const u8) []const u8 {
    if (install_subdir.len == 0) return sub_path;
    return b.pathJoin(&.{ install_subdir, sub_path });
}

pub fn addInstallBinFile(
    b: *std.Build,
    install_subdir: []const u8,
    source: std.Build.LazyPath,
    name: []const u8,
) *std.Build.Step.InstallFile {
    if (install_subdir.len == 0) return b.addInstallBinFile(source, name);
    return b.addInstallFile(source, b.pathJoin(&.{ install_subdir, "bin", name }));
}

pub fn installProcessedExecutable(
    compile_step: *std.Build.Step.Compile,
    codesign: ?CodesignInfo,
    split_debug_symbols: bool,
    install_subdir: []const u8,
) struct {
    step: *std.Build.Step,
    path: std.Build.LazyPath,
    debug_symbols: ?DebugSymbols,
} {
    const b = compile_step.step.owner;
    const processed_split = maybeProcessExecutable(compile_step, codesign, split_debug_symbols);
    const processed = processed_split.bin;
    const install = addInstallBinFile(b, install_subdir, processed, compile_step.out_filename);
    if (compile_step.producesPdbFile()) {
        const pdb_install = addInstallBinFile(
            b,
            install_subdir,
            compile_step.getEmittedPdb(),
            b.fmt("{s}.pdb", .{compile_step.name}),
        );
        install.step.dependOn(&pdb_install.step);
    }
    return .{ .step = &install.step, .path = processed, .debug_symbols = processed_split.debug_symbols };
}

pub const ConfiguredPlugin = struct {
    plugin_path: std.Build.LazyPath, // Path to the plugin (DSO or bundle folder).
    file_name: []const u8,
    is_dir: bool, // Whether the plugin_path is a directory.
    install_step: *std.Build.Step, // Step that installs the plugin to the install prefix.
    debug_symbols: ?DebugSymbols,

    pub fn addToRunStepArgsWithPrefix(
        self: *const ConfiguredPlugin,
        run_step: *std.Build.Step.Run,
        prefix: []const u8,
    ) void {
        if (self.is_dir) {
            run_step.addDirectoryArg2(self.plugin_path, .{ .prefix = prefix });
        } else {
            run_step.addFileArg2(self.plugin_path, .{ .prefix = prefix });
        }
    }

    pub fn addToRunStepArgs(self: *const ConfiguredPlugin, run_step: *std.Build.Step.Run) void {
        self.addToRunStepArgsWithPrefix(run_step, "");
    }
};

// The generated binary may not have the right name, extension or folder structure to be a valid
// audio plugin. This function performs the necessary setup.
pub fn addConfiguredPlugin(
    b: *std.Build,
    plugin_type: PluginType,
    compile_step: *std.Build.Step.Compile,
    codesign: ?CodesignInfo,
    split_debug_symbols: bool,
    install_subdir: []const u8,
) ConfiguredPlugin {
    switch (compile_step.rootModuleTarget().os.tag) {
        .linux => {
            // Path to the actual plugin (whether a binary or a bundle folder).
            const plugin_path = switch (plugin_type) {
                .vst3 => "Floe.vst3",
                .clap => "Floe.clap",
                .au => @panic("AU not supported on Linux"),
            };

            const split = splitDebugSymbols(compile_step, plugin_path, split_debug_symbols);
            const path = split.bin;

            var is_dir: bool = false;

            // Path to the binary shared library.
            const binary_path = b.fmt("{s}{s}", .{
                plugin_path,
                switch (plugin_type) {
                    .vst3 => blk: {
                        // For VST3, we need to build a bundle folder structure for the plugin rather than just a
                        // simple binary.
                        is_dir = true;
                        std.debug.assert(compile_step.root_module.resolved_target.?.result.cpu.arch == .x86_64);
                        break :blk "/Contents/x86_64-linux/Floe.so";
                    },
                    .clap => "",
                    .au => @panic("AU not supported on Linux"),
                },
            });

            var result_path = b.addWriteFiles().addCopyFile(path, binary_path);

            // The 'result' LazyPath points to the file inside the generated directory. We need it to point to the
            // plugin (which is a folder in the case of VST3).
            result_path.generated.sub_path = plugin_path;

            const install_step = blk: {
                // Subdirectory inside the prefix where the plugin will be installed. These subdirs allow for HOME to
                // be used and the plugins will be correctly found by hosts.
                const plugin_subdir = switch (plugin_type) {
                    .vst3 => ".vst3",
                    .clap => ".clap",
                    .au => @panic("AU not supported on Linux"),
                };

                if (is_dir) {
                    const install = b.addInstallDirectory(.{
                        .source_dir = result_path,
                        .install_dir = .prefix,
                        .install_subdir = installSubPath(b, install_subdir, b.pathJoin(&.{ plugin_subdir, plugin_path })),
                    });
                    break :blk &install.step;
                } else {
                    // Not result_path: the binary is large, so an extra copy noticeably slows incremental builds.
                    const install = b.addInstallFile(
                        path,
                        installSubPath(b, install_subdir, b.pathJoin(&.{ plugin_subdir, plugin_path })),
                    );
                    break :blk &install.step;
                }
            };

            return .{
                .plugin_path = result_path,
                .file_name = plugin_path,
                .is_dir = is_dir,
                .install_step = install_step,
                .debug_symbols = split.debug_symbols,
            };
        },
        .windows => {
            std.debug.assert(codesign != null);
            const path = maybeAddWindowsCodesign(compile_step, codesign.?);

            // On Windows, plugins are just single files. So we don't need to worry about bundle structures.
            const plugin_path = switch (plugin_type) {
                .vst3 => "Floe.vst3",
                .clap => "Floe.clap",
                .au => @panic("AU not supported on Windows"),
            };

            const split = splitDebugSymbols(compile_step, plugin_path, split_debug_symbols);

            const result_path = b.addWriteFiles().addCopyFile(path, plugin_path);

            // Install.
            const install = blk: {
                // This subfolder allows for the plugin to be installed to either %COMMONPROGRAMFILES% or
                // %LOCALAPPDATA%\Programs\Common.
                const plugin_subdir = switch (plugin_type) {
                    .vst3 => "VST3",
                    .clap => "CLAP",
                    .au => @panic("AU not supported on Windows"),
                };

                // Not result_path: the binary is large, so an extra copy noticeably slows incremental builds.
                const install = b.addInstallFile(
                    path,
                    installSubPath(b, install_subdir, b.pathJoin(&.{ plugin_subdir, plugin_path })),
                );
                break :blk &install.step;
            };

            return .{
                .plugin_path = result_path,
                .file_name = plugin_path,
                .is_dir = false,
                .install_step = install,
                .debug_symbols = split.debug_symbols,
            };
        },
        .macos => {
            const install_path = switch (plugin_type) {
                .vst3 => "Floe.vst3",
                .clap => "Floe.clap",
                .au => "Floe.component",
            };
            const bundle_extension = switch (plugin_type) {
                .vst3 => "vst3",
                .clap => "clap",
                .au => "component",
            };

            const write = b.addWriteFiles();

            var result_path: std.Build.LazyPath = undefined;

            const split = splitDebugSymbols(compile_step, install_path, split_debug_symbols);

            // Binary
            {
                result_path = write.addCopyFile(
                    split.bin,
                    b.fmt("{s}/Contents/MacOS/Floe", .{install_path}),
                );

                // The result points to the binary, for plugins, we want it to point to the bundle since that's
                // what hosts/validators use.
                result_path.generated.sub_path = install_path;
            }

            // PkgInfo
            _ = write.add(b.fmt("{s}/Contents/PkgInfo", .{install_path}), "BNDL????");

            // Info.plist
            {
                const version = compile_step.version.?;

                const file_content = b.allocator.print(
                    \\<?xml version="1.0" encoding="UTF-8"?>
                    \\<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
                    \\<plist version="1.0">
                    \\    <dict>
                    \\        <key>CFBundleDevelopmentRegion</key>
                    \\        <string>English</string>
                    \\        <key>CFBundleExecutable</key>
                    \\        <string>{[executable_name]s}</string>
                    \\        <key>CFBundleIdentifier</key>
                    \\        <string>{[bundle_identifier]s}</string>
                    \\        <key>CFBundleInfoDictionaryVersion</key>
                    \\        <string>6.0</string>
                    \\        <key>CFBundleName</key>
                    \\        <string>{[bundle_name]s}</string>
                    \\        <key>CFBundleSignature</key>
                    \\        <string>????</string>
                    \\        <key>CFBundlePackageType</key>
                    \\        <string>BNDL</string>
                    \\        <key>CFBundleShortVersionString</key>
                    \\        <string>{[major]d}.{[minor]d}.{[patch]d}</string>
                    \\        <key>CFBundleVersion</key>
                    \\        <string>{[major]d}.{[minor]d}.{[patch]d}</string>
                    \\        <key>NSPrincipalClass</key>
                    \\        <string/>
                    \\        <key>CFBundleSupportedPlatforms</key>
                    \\        <array>
                    \\            <string>MacOSX</string>
                    \\        </array>
                    \\        <key>NSHighResolutionCapable</key>
                    \\        <true />
                    \\        <key>NSHumanReadableCopyright</key>
                    \\        <string>Copyright {[copyright]s}</string>
                    \\        <key>LSMinimumSystemVersion</key>
                    \\        <string>{[min_macos_version]s}</string>
                    \\{[audio_unit_dict]s}
                    \\    </dict>
                    \\</plist>
                , .{
                    .executable_name = "Floe",
                    .bundle_identifier = b.fmt("{s}.{s}", .{
                        constants.floe_clap_id,
                        bundle_extension,
                    }),
                    .bundle_name = b.fmt("Floe.{s}", .{bundle_extension}),
                    .major = version.major,
                    .minor = version.minor,
                    .patch = version.patch,
                    .copyright = constants.floe_copyright,
                    .min_macos_version = constants.min_macos_version,

                    // factoryFunction has 'Factory' appended to it because that's what the AUSDK_COMPONENT_ENTRY
                    // macro adds. name uses the format Author: Name because otherwise Logic shows the developer as
                    // the 4-character manufacturer code.
                    .audio_unit_dict = if (plugin_type == .au)
                        b.fmt(
                            \\        <key>AudioComponents</key>
                            \\        <array>
                            \\            <dict>
                            \\                <key>name</key>
                            \\                <string>{[vendor]s}: Floe</string>
                            \\                <key>description</key>
                            \\                <string>{[description]s}</string>
                            \\                <key>factoryFunction</key>
                            \\                <string>{[factory_function]s}Factory</string>
                            \\                <key>manufacturer</key>
                            \\                <string>{[manufacturer]s}</string>
                            \\                <key>subtype</key>
                            \\                <string>{[subtype]s}</string>
                            \\                <key>type</key>
                            \\                <string>{[type]s}</string>
                            \\                <key>version</key>
                            \\                <integer>{[version_packed]d}</integer>
                            \\                <key>resourceUsage</key>
                            \\                <dict>
                            \\                    <key>network.client</key>
                            \\                    <true/>
                            \\                    <key>temporary-exception.files.all.read-write</key>
                            \\                    <true/>
                            \\                </dict>
                            \\                <key>tags</key>
                            \\                <array>
                            \\                  <string>Instrument</string>
                            \\                  <string>Synthesizer</string>
                            \\                  <string>Stereo</string>
                            \\                </array>
                            \\            </dict>
                            \\        </array>
                        , .{
                            .vendor = constants.floe_vendor,
                            .description = constants.floe_description,
                            .factory_function = constants.floe_au_factory_function,
                            .version_packed = (version.major << 16) | (version.minor << 8) | version.patch,
                            .manufacturer = constants.floe_au_manufacturer_code,
                            .subtype = constants.floe_au_subtype,
                            .type = constants.floe_au_type,
                        })
                    else
                        "",
                }) catch @panic("OOM");

                _ = write.add(b.fmt("{s}/Contents/Info.plist", .{install_path}), file_content);
            }

            // Install.
            const install = blk: {
                // Subpath ready for a --prefix of /Library/Audio/Plug-Ins, or the HOME equivalent.
                const install = b.addInstallDirectory(.{
                    .source_dir = result_path,
                    .install_dir = .prefix,
                    .install_subdir = installSubPath(b, install_subdir, b.pathJoin(&.{ switch (plugin_type) {
                        .vst3 => "VST3",
                        .clap => "CLAP",
                        .au => "Components",
                    }, install_path })),
                });
                break :blk &install.step;
            };

            return .{
                .plugin_path = result_path,
                .file_name = install_path,
                .is_dir = true,
                .install_step = install,
                .debug_symbols = split.debug_symbols,
            };
        },
        else => @panic("unsupported OS"),
    }
}
