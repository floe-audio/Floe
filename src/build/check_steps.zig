// Copyright 2025-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

const std = @import("std");

const constants = @import("constants.zig");
const std_extras = @import("std_extras.zig");
const cdb = @import("combine_cdb_fragments.zig");

pub fn addGlobalCheckSteps(b: *std.Build) void {
    {
        const reuse = b.step("check:reuse", "Check compliance with Reuse licensing spec");
        const run = std_extras.createCommandWithStdoutToStderr(b, null, "run reuse");
        run.addArgs(&.{ "reuse", "lint" });
        reuse.dependOn(&run.step);
    }

    {
        const check_format = b.step("check:format", "Check code formatting with clang-format");
        check_format.dependOn(&std_extras.addStepCmd(b, "check-format").step);
    }

    {
        const check_links = b.step("check:links", "Check links with lychee");

        const run = b.addSystemCommand(&.{
            "lychee",

            // Docusaurus checks for internal file links in markdown files. We just use lychee for external links.
            "--scheme",
            "https",
            "--scheme",
            "http",

            "website",
            "readme.md",
        });
        check_links.dependOn(&run.step);
    }
}

pub fn addClangTidyStep(b: *std.Build, target: std.Target) *std.Build.Step {
    const run = std_extras.addStepCmd(b, "clang-tidy");
    run.addArgs(&.{ cdb.cdbDirPath(b, target), cdb.cdbFilePath(b, target) });
    run.has_side_effects = true;
    return &run.step;
}
