// Copyright 2025-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

const std = @import("std");

const constants = @import("constants.zig");
const std_extras = @import("std_extras.zig");

// Clang's compile_commands.json (also called compilation database or CDB) is used by tools like clangd and
// clang-tidy.
//
// Clang can generate all the fragments of this JSON when given the -gen-cdb-fragment-path flag.
// All we need to do is combine the fragments into a single JSON array.

pub const CombineOptions = struct {
    fragments_dir: []const u8,
    cdb_file: []const u8,
    // If set, the combined cdb is also copied here.
    active_cdb_file: ?[]const u8,
};

// Runs at make time, from the repository root.
pub fn combineCdbFragments(io: std.Io, options: CombineOptions) !void {
    var arena = std.heap.ArenaAllocator.init(std.heap.page_allocator);
    defer arena.deinit();

    const cwd = std.Io.Dir.cwd();
    var compile_commands: std.ArrayList(CompileFragment) = .empty;

    {
        const maybe_dir = std.Io.Dir.cwd().openDir(io, options.fragments_dir, .{ .iterate = true });
        if (maybe_dir != std.Io.Dir.OpenError.FileNotFound) {
            var dir = try maybe_dir;
            defer dir.close(io);
            var dir_it = dir.iterate();
            while (try dir_it.next(io)) |entry| {
                const file_contents = try dir.readFileAlloc(io, entry.name, arena.allocator(), .limited(1024 * 1024 * 1024));
                defer arena.allocator().free(file_contents);

                var trimmed_json = std.mem.trimEnd(u8, file_contents, "\n\r \t");
                if (std.mem.endsWith(u8, trimmed_json, ",")) {
                    trimmed_json = trimmed_json[0 .. trimmed_json.len - 1];
                }

                var parsed_data = std.json.parseFromSlice(
                    CompileFragment,
                    arena.allocator(),
                    trimmed_json,
                    .{},
                ) catch |err| {
                    // Print debug info and return error
                    std.debug.print("Failed to parse compile command fragment '{s}': {any}\n", .{ entry.name, err });
                    return err;
                };

                var already_present = false;
                for (compile_commands.items) |command| {
                    if (std.mem.eql(u8, command.file, parsed_data.value.file)) {
                        already_present = true;
                        break;
                    }
                }
                if (!already_present) {
                    var args = std.ArrayList([]u8).fromOwnedSlice(parsed_data.value.arguments);

                    var to_remove: std.ArrayList(u32) = .empty;
                    var index: u32 = 0;
                    for (args.items) |arg| {
                        // clangd doesn't like this flag
                        if (std.mem.eql(u8, arg, "--no-default-config"))
                            try to_remove.append(arena.allocator(), index);

                        // clang-tidy doesn't like this flag being there
                        if (std.mem.eql(u8, arg, "-ftime-trace"))
                            try to_remove.append(arena.allocator(), index);

                        // windows WSL clangd doesn't like this flag being there
                        if (std.mem.eql(u8, arg, "-fsanitize=thread"))
                            try to_remove.append(arena.allocator(), index);

                        // clang-tidy doesn't like this
                        if (std.mem.eql(u8, arg, "-ObjC++"))
                            try to_remove.append(arena.allocator(), index);

                        index = index + 1;
                    }

                    // Clang tooling strips anything that looks like an output option, including disabled target
                    // features such as '-Xclang -target-feature -Xclang -olympus'. That leaves the surrounding
                    // -Xclang pairs misaligned, so we remove these whole sequences.
                    index = 0;
                    for (args.items) |arg| {
                        if (std.mem.eql(u8, arg, "-Xclang")) {
                            if (index + 3 < args.items.len) {
                                if (std.mem.eql(u8, args.items[index + 1], "-target-feature") and
                                    std.mem.eql(u8, args.items[index + 2], "-Xclang") and
                                    std.mem.startsWith(u8, args.items[index + 3], "-o"))
                                {
                                    try to_remove.append(arena.allocator(), index);
                                    try to_remove.append(arena.allocator(), index + 1);
                                    try to_remove.append(arena.allocator(), index + 2);
                                    try to_remove.append(arena.allocator(), index + 3);
                                }
                            }
                        }
                        index = index + 1;
                    }

                    // Removal shifts later elements down, so indices must be processed in ascending order.
                    std.mem.sort(u32, to_remove.items, {}, std.sort.asc(u32));
                    var num_removed: u32 = 0;
                    for (to_remove.items) |i| {
                        _ = args.orderedRemove(i - num_removed);
                        num_removed = num_removed + 1;
                    }

                    parsed_data.value.arguments = try args.toOwnedSlice(arena.allocator());

                    try compile_commands.append(arena.allocator(), parsed_data.value);
                }
            }
        }
    }

    if (compile_commands.items.len != 0) {
        const out_path = options.cdb_file;
        if (std.fs.path.dirname(out_path)) |dir| cwd.createDirPath(io, dir) catch {};

        const maybe_file_contents = cwd.readFileAlloc(io, out_path, arena.allocator(), .limited(1024 * 1024 * 1024));
        if (maybe_file_contents != error.FileNotFound) {
            const file_contents = try maybe_file_contents;
            defer arena.allocator().free(file_contents);

            const existing_compile_commands = std.json.parseFromSlice(
                []CompileFragment,
                arena.allocator(),
                file_contents,
                .{},
            ) catch |err| {
                // Print debug info and return error
                std.debug.print("Failed to parse existing compile commands from '{s}': {any}\n", .{ out_path, err });
                return err;
            };

            for (existing_compile_commands.value) |existing_c| {
                var is_replaced_by_newer = false;
                for (compile_commands.items) |new_c| {
                    if (std.mem.eql(u8, new_c.file, existing_c.file)) {
                        is_replaced_by_newer = true;
                        break;
                    }
                }

                if (!is_replaced_by_newer) {
                    try compile_commands.append(arena.allocator(), existing_c);
                }
            }
        }

        {
            var out_f = try cwd.createFile(io, out_path, .{});
            defer out_f.close(io);
            var buffer: [4096]u8 = undefined;
            var file_writer = out_f.writer(io, &buffer);

            try std.json.Stringify.value(compile_commands.items, .{}, &file_writer.interface);
            try file_writer.interface.flush();
        }

        try cwd.deleteTree(io, options.fragments_dir);

        if (options.active_cdb_file) |active| {
            _ = try cwd.updateFile(io, out_path, cwd, active, .{});
        }
    }
}

pub const CompileFragment = struct {
    directory: []u8,
    file: []u8,
    output: []u8,
    arguments: [][]u8,
};

// A Run step that combines the fragments of each target added with addTarget().
pub const CombineCdbStep = struct {
    run: *std.Build.Step.Run,

    pub fn addTarget(self: CombineCdbStep, target_info: CdbTargetInfo) void {
        const b = self.run.step.owner;
        self.run.addArgs(&.{
            target_info.fragments_dir,
            cdbFilePath(b, target_info.target),
            if (target_info.set_as_active) "active" else "inactive",
        });
    }
};

pub const CdbTargetInfo = struct {
    target: std.Target,
    fragments_dir: []const u8,
    set_as_active: bool,
};

// We do something a little sneaky. We actually replace the given step with a hidden combine-CDB step. The
// rest of the code can carry on as if it's still the original step, but it means that the combining of CDB
// fragments happens as the last step without the rest of the code having to worry about it.
pub fn insertHiddenCombineCdbStep(
    b: *std.Build,
    step: **std.Build.Step,
    cdb_steps: *std.ArrayList(CombineCdbStep),
) void {
    const run = std_extras.addStepCmd(b, "combine-cdb");
    run.setName("combine compile commands fragments");
    run.addArg(activeCdbFilePath(b));
    run.has_side_effects = true;
    cdb_steps.append(b.allocator, .{ .run = run }) catch @panic("OOM");

    // Make the true step depend on the combine-CDB step.
    step.*.dependOn(&run.step);

    // We now hide the true step so the rest of the code can continue as if they are using
    // the top level step.
    step.* = &run.step;
}

// Relative the build root.
pub fn cdbDirPath(b: *std.Build, target: std.Target) []u8 {
    return b.pathJoin(&.{
        constants.floe_cache_relative,
        "compile_commands",
        std_extras.archAndOsPair(b, target),
    });
}

// Relative the build root.
pub fn cdbFilePath(b: *std.Build, target: std.Target) []u8 {
    return b.pathJoin(&.{ cdbDirPath(b, target), "compile_commands.json" });
}

// We have different compile_commands.json per architecture/OS pair in separate folders. However,
// for tools like clangd, it's easier to have a single 'currently active' cdb. This function attempts to
// copy the cdb for the given target to the default location.
pub fn trySetCdb(b: *std.Build, target: std.Target) void {
    const root = b.root.root_dir.handle;
    // Ignore errors.
    _ = root.updateFile(b.graph.io, cdbFilePath(b, target), root, activeCdbFilePath(b), .{}) catch {};
}

// Relative the build root.
fn activeCdbFilePath(b: *std.Build) []u8 {
    return b.pathJoin(&.{ constants.floe_cache_relative, "compile_commands.json" });
}

pub fn addGenerateCdbFragmentFlags(allocator: std.mem.Allocator, flags: *std.ArrayList([]const u8), dir: []const u8) !void {
    try flags.appendSlice(allocator, &.{ "-gen-cdb-fragment-path", dir });
}
