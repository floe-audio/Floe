// Copyright 2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

// The work behind build steps that aren't one of the build system's own step types. The build system only
// serialises its own step types, so anything else runs as a subcommand of this program via a Run step.
// Usage: step_cmds <command> [args...]

const std = @import("std");
const std_extras = @import("std_extras.zig");
const cdb = @import("combine_cdb_fragments.zig");

const Context = struct {
    allocator: std.mem.Allocator,
    io: std.Io,
    args: []const [:0]const u8,
};

pub fn main(init: std.process.Init) !u8 {
    const allocator = init.arena.allocator();
    const args = try init.minimal.args.toSlice(allocator);

    if (args.len < 2) {
        std.debug.print("Usage: {s} <command> [args...]\n", .{args[0]});
        return 1;
    }

    const context: Context = .{
        .allocator = allocator,
        .io = init.io,
        .args = args[2..],
    };

    const Command = enum {
        warn,
        @"check-au-prefix",
        @"check-format",
        @"clang-tidy",
        @"combine-cdb",
        @"screenshot-home",
        @"website-api-version",
    };

    const command = std.meta.stringToEnum(Command, args[1]) orelse {
        std.debug.print("Unknown command: {s}\n", .{args[1]});
        return 1;
    };

    return switch (command) {
        .warn => runWarn(&context),
        .@"check-au-prefix" => runCheckAuPrefix(&context),
        .@"check-format" => runCheckFormat(&context),
        .@"clang-tidy" => runClangTidy(&context),
        .@"combine-cdb" => runCombineCdb(&context),
        .@"screenshot-home" => runScreenshotHome(&context),
        .@"website-api-version" => runWebsiteApiVersion(&context),
    };
}

fn expectArgs(context: *const Context, comptime usage: []const u8, min_count: usize) bool {
    if (context.args.len >= min_count) return true;
    std.debug.print("Usage: step_cmds " ++ usage ++ "\n", .{});
    return false;
}

fn termToExitCode(term: std.process.Child.Term) u8 {
    return switch (term) {
        .exited => |code| code,
        .signal, .stopped, .unknown => 1,
    };
}

// Usage: warn <message>
fn runWarn(context: *const Context) !u8 {
    if (!expectArgs(context, "warn <message>", 1)) return 1;
    std.debug.print("warning: {s}\n", .{context.args[0]});
    return 0;
}

// Usage: check-au-prefix <install-prefix>
fn runCheckAuPrefix(context: *const Context) !u8 {
    if (!expectArgs(context, "check-au-prefix <install-prefix>", 1)) return 1;
    const prefix = std.mem.trimEnd(u8, context.args[0], "/");
    if (std.mem.endsWith(u8, prefix, "Library/Audio/Plug-Ins")) return 0;
    std.debug.print("You must specify a global/user Library/Audio/Plug-Ins --prefix to zig build in order to run AU tests\n", .{});
    return 1;
}

// Usage: check-format
// Must be run from the repository root.
fn runCheckFormat(context: *const Context) !u8 {
    const allocator = context.allocator;
    const source_files = try std_extras.findSourceFiles(context.io, allocator, .{
        .dir_path = "src",
        .extensions = &.{ ".cpp", ".hpp", ".h", ".mm" },
        .exclude_folders = &.{"shaders"},
    });

    var argv: std.ArrayList([]const u8) = .empty;
    try argv.appendSlice(allocator, &.{ "clang-format", "--dry-run", "--Werror" });
    for (source_files) |file|
        try argv.append(allocator, try std.fs.path.join(allocator, &.{ "src", file }));

    var child = try std.process.spawn(context.io, .{ .argv = argv.items });
    return termToExitCode(try child.wait(context.io));
}

// Usage: clang-tidy <cdb-dir>
// Must be run from the repository root since compile_commands.json paths are relative to it.
fn runClangTidy(context: *const Context) !u8 {
    if (!expectArgs(context, "clang-tidy <cdb-dir>", 1)) return 1;
    const allocator = context.allocator;
    const io = context.io;
    const cdb_dir = context.args[0];
    const cdb_file = try std.fs.path.join(allocator, &.{ cdb_dir, cdb.cdb_filename });

    var argv: std.ArrayList([]const u8) = .empty;

    // We specify the config file because we don't want clang-tidy to go automatically looking for it and
    // sometimes find .clang-tidy files in third-party libraries that are incompatible with our version
    // of clang-tidy.
    try argv.appendSlice(allocator, &.{ "clang-tidy", "--config-file=.clang-tidy" });

    // We specify the build root so that we get the correct cdb for the target.
    try argv.appendSlice(allocator, &.{ "-p", cdb_dir });

    // We get all the source files that we compiled by reading the cdb ourselves and selecting our files.
    // This ensures we only check files that were actually compiled.
    const cdb_contents = try std.Io.Dir.cwd().readFileAlloc(io, cdb_file, allocator, .limited(1024 * 1024 * 1024));
    const parsed = try std.json.parseFromSlice([]cdb.CompileCommand, allocator, cdb_contents, .{});

    const root_dir = try std.Io.Dir.cwd().realPathFileAlloc(io, ".", allocator);
    const src_dir = try std.fs.path.join(allocator, &.{ root_dir, "src" });

    for (parsed.value) |compile_cmd| {
        const rel_path = std.fs.path.relative(allocator, root_dir, null, src_dir, compile_cmd.file) catch continue;
        // If relative path doesn't start with "..", the file is within src/
        if (std.mem.startsWith(u8, rel_path, "..")) continue;

        // The cdb only drops a deleted file's command when it's next combined.
        std.Io.Dir.cwd().access(io, compile_cmd.file, .{}) catch continue;

        try argv.append(allocator, compile_cmd.file);
    }

    var child = try std.process.spawn(io, .{ .argv = argv.items });
    return termToExitCode(try child.wait(io));
}

// Usage: combine-cdb <active-cdb-file> [<fragments-dir> <cdb-dir> <active|inactive>]...
// Must be run from the repository root.
fn runCombineCdb(context: *const Context) !u8 {
    const usage = "combine-cdb <active-cdb-file> [<fragments-dir> <cdb-dir> <active|inactive>]...";
    if (!expectArgs(context, usage, 1) or (context.args.len - 1) % 3 != 0) {
        std.debug.print("Usage: step_cmds " ++ usage ++ "\n", .{});
        return 1;
    }

    const active_cdb_file = context.args[0];
    var index: usize = 1;
    while (index < context.args.len) : (index += 3) {
        const fragments_dir = context.args[index];
        const cdb_dir = context.args[index + 1];
        const set_as_active = std.mem.eql(u8, context.args[index + 2], "active");

        cdb.combineCdbFragments(context.io, std.Io.Dir.cwd(), .{
            .fragments_dir = fragments_dir,
            .cdb_dir = cdb_dir,
            .active_cdb_file = if (set_as_active) active_cdb_file else null,
        }) catch |err| {
            // A failure here shouldn't fail the build; the compile_commands.json is only for tooling.
            std.debug.print("failed to combine compile command fragments: {any}\n", .{err});
            if (@errorReturnTrace()) |trace| std.debug.dumpErrorReturnTrace(trace);
        };
    }
    return 0;
}

// Usage: screenshot-home <home-dir> <floe-ini-contents> [<real-home-dir>]
// An empty FLOE_HOME for one screenshot, recreated on every run so earlier runs leave no state behind. If
// real-home-dir is given, its Libraries and Presets folders are symlinked in as the default folders.
fn runScreenshotHome(context: *const Context) !u8 {
    if (!expectArgs(context, "screenshot-home <home-dir> <floe-ini-contents> [<real-home-dir>]", 2)) return 1;
    const allocator = context.allocator;
    const io = context.io;
    const home_dir = context.args[0];
    const prefs = context.args[1];

    const cwd = std.Io.Dir.cwd();
    try cwd.deleteTree(io, home_dir);
    var prefs_dir = try cwd.createDirPathOpen(io, try std.fs.path.join(allocator, &.{ home_dir, "Preferences" }), .{});
    defer prefs_dir.close(io);
    if (prefs.len != 0) try prefs_dir.writeFile(io, .{ .sub_path = "floe.ini", .data = prefs });

    if (context.args.len >= 3) {
        const real_home = context.args[2];
        for ([_][]const u8{ "Libraries", "Presets" }) |folder| {
            try cwd.symLink(
                io,
                try std.fs.path.join(allocator, &.{ real_home, folder }),
                try std.fs.path.join(allocator, &.{ home_dir, folder }),
                .{ .is_directory = true },
            );
        }
    }
    return 0;
}

// Usage: website-api-version <out-file> <latest-stable-file> <latest-edge-file>
fn runWebsiteApiVersion(context: *const Context) !u8 {
    if (!expectArgs(context, "website-api-version <out-file> <latest-stable-file> <latest-edge-file>", 3)) return 1;
    const allocator = context.allocator;
    const io = context.io;
    const cwd = std.Io.Dir.cwd();

    const readTrimmed = struct {
        fn f(c: *const Context, path: []const u8) ![]const u8 {
            const data = try std.Io.Dir.cwd().readFileAlloc(c.io, path, c.allocator, .limited(100));
            return std.mem.trim(u8, data, "\n\r \t");
        }
    }.f;

    const out_file = context.args[0];
    if (std.fs.path.dirname(out_file)) |dir| try cwd.createDirPath(io, dir);
    try cwd.writeFile(io, .{
        .sub_path = out_file,
        .data = try allocator.print(
            \\latest={s}
            \\edge={s}
        , .{
            try readTrimmed(context, context.args[1]),
            try readTrimmed(context, context.args[2]),
        }),
    });
    return 0;
}
