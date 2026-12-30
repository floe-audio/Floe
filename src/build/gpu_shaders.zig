// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

// Compiles draw_list.slang into everything our own GPU renderer needs. The outputs are checked in, so this only
// runs when the shaders change. It needs 'slangc' and 'vkd3d-compiler' on the PATH, neither of which is tied to an
// OS:
//   nix shell nixpkgs#shader-slang nixpkgs#vkd3d -c zig build script:gpu-shaders
//
// - Vulkan: Slang writes SPIR-V.
// - Direct3D 11: Slang writes HLSL, and vkd3d-compiler turns that into DXBC (Slang's own DXBC needs Microsoft's fxc).
// - Metal: Slang writes MSL, which macOS compiles when the plugin runs (a metallib needs Apple's compiler).

const std = @import("std");

const generated_dir = "src/plugin/gui/shaders/generated";

const EntryPoint = struct {
    name: []const u8,
    stage: []const u8,
    dxbc_profile: []const u8,
};

const entry_points = [_]EntryPoint{
    .{ .name = "VertexMain", .stage = "vertex", .dxbc_profile = "vs_4_0" },
    .{ .name = "ImageFragmentMain", .stage = "fragment", .dxbc_profile = "ps_4_0" },
    .{ .name = "AtlasFragmentMain", .stage = "fragment", .dxbc_profile = "ps_4_0" },
};

pub fn addCompileStep(b: *std.Build, step: *std.Build.Step) void {
    const source = b.path("src/plugin/gui/shaders/draw_list.slang");
    const update = b.addUpdateSourceFiles();
    step.dependOn(&update.step);

    for (entry_points) |entry_point| {
        {
            const slang = addSlang(b, source, entry_point, "spirv");
            // Slang defaults to a SPIR-V version that Vulkan 1.0 drivers reject.
            slang.addArgs(&.{ "-profile", "spirv_1_0", "-DVULKAN", "-fvk-invert-y", "-O2", "-o" });
            const file_name = b.fmt("{s}.spv", .{entry_point.name});
            update.addCopyFileToSource(slang.addOutputFileArg2(file_name, .{}), b.pathJoin(&.{ generated_dir, file_name }));
        }
        {
            const slang = addSlang(b, source, entry_point, "hlsl");
            slang.addArgs(&.{ "-line-directive-mode", "none", "-o" });
            const hlsl = slang.addOutputFileArg2(b.fmt("{s}.hlsl", .{entry_point.name}), .{});

            const vkd3d = b.addSystemCommand(&.{ "vkd3d-compiler", "-x", "hlsl", "-b", "dxbc-tpf" });
            vkd3d.setEnvironmentVariable("VKD3D_SHADER_DEBUG", "none");
            vkd3d.addArgs(&.{ "-p", entry_point.dxbc_profile, "-e", entry_point.name });
            vkd3d.addFileArg2(hlsl, .{});
            vkd3d.addArg("-o");
            const file_name = b.fmt("{s}.dxbc", .{entry_point.name});
            update.addCopyFileToSource(vkd3d.addOutputFileArg2(file_name, .{}), b.pathJoin(&.{ generated_dir, file_name }));
        }
        {
            const slang = addSlang(b, source, entry_point, "metal");
            slang.addArgs(&.{ "-line-directive-mode", "none", "-o" });
            const file_name = b.fmt("{s}.metal", .{entry_point.name});
            update.addCopyFileToSource(slang.addOutputFileArg2(file_name, .{}), b.pathJoin(&.{ generated_dir, file_name }));
        }
    }
}

fn addSlang(b: *std.Build, source: std.Build.LazyPath, entry_point: EntryPoint, target: []const u8) *std.Build.Step.Run {
    const run = b.addSystemCommand(&.{"slangc"});
    run.addFileArg2(source, .{});
    run.addArgs(&.{ "-entry", entry_point.name, "-stage", entry_point.stage, "-target", target });
    return run;
}
