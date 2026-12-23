// Copyright 2025-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

const std = @import("std");
const builtin = @import("builtin");

pub fn findSourceFiles(io: std.Io, allocator: std.mem.Allocator, options: struct {
    dir_path: []const u8,
    extensions: []const []const u8,
    exclude_folders: []const []const u8,
    exclude_hidden_folders: bool = true,
    respect_gitignore: bool = true,
}) ![][]const u8 {
    var files: std.ArrayList([]const u8) = .empty;
    var dir = try std.Io.Dir.cwd().openDir(io, options.dir_path, .{ .iterate = true });
    defer dir.close(io);

    var walker = try dir.walk(allocator);
    defer walker.deinit();

    while (try walker.next(io)) |entry| {
        var should_exclude = false;

        if (options.exclude_hidden_folders) {
            // Check if any part of the path contains a hidden folder (starts with '.')
            var path_iter = std.mem.splitScalar(u8, entry.path, std.fs.path.sep);
            while (path_iter.next()) |path_component| {
                if (path_component.len > 0 and path_component[0] == '.') {
                    should_exclude = true;
                    break;
                }
            }
        }

        for (options.exclude_folders) |exclude_folder| {
            if (exclude_folder.len > entry.path.len) continue;

            var matches = true;
            for (exclude_folder, 0..) |c, i| {
                const entry_c = entry.path[i];
                const chars_equal = if (builtin.target.os.tag == .windows)
                    (c == entry_c) or ((c == '/' or c == '\\') and (entry_c == '/' or entry_c == '\\'))
                else
                    c == entry_c;

                if (!chars_equal) {
                    matches = false;
                    break;
                }
            }

            if (matches) {
                if (entry.path.len == exclude_folder.len or
                    std.fs.path.isSep(entry.path[exclude_folder.len]))
                {
                    should_exclude = true;
                    break;
                }
            }
        }
        if (should_exclude) continue;

        if (entry.kind == .file) {
            const ext = std.fs.path.extension(entry.path);
            for (options.extensions) |target_ext| {
                if (std.mem.eql(u8, ext, target_ext)) {
                    try files.append(allocator, try allocator.dupe(u8, entry.path));
                    break;
                }
            }
        }
    }

    const all_files = try files.toOwnedSlice(allocator);

    if (options.respect_gitignore) {
        return filterGitIgnored(io, allocator, all_files) catch |err| switch (err) {
            // If git operations fail, just return all files
            error.FileNotFound, error.GitCheckIgnoreFailed => all_files,
            else => return err,
        };
    }

    return all_files;
}

// Rather than parse .gitignore files ourselves, we outsource the work to 'git check-ignore'.
fn filterGitIgnored(io: std.Io, allocator: std.mem.Allocator, files: [][]const u8) ![][]const u8 {
    if (files.len == 0) return files;

    var input: std.ArrayList(u8) = .empty;
    defer input.deinit(allocator);

    for (files) |file| {
        try input.appendSlice(allocator, file);
        try input.append(allocator, '\n');
    }

    var child = try std.process.spawn(io, .{
        .argv = &.{ "git", "check-ignore", "--stdin", "--no-index" },
        .stdin = .pipe,
        .stdout = .pipe,
        .stderr = .ignore,
    });
    defer child.kill(io);

    try child.stdin.?.writeStreamingAll(io, input.items);
    child.stdin.?.close(io);
    child.stdin = null;

    var stdout_reader = child.stdout.?.readerStreaming(io, &.{});
    const stdout = try stdout_reader.interface.allocRemaining(allocator, .limited(1024 * 1024));
    defer allocator.free(stdout);

    const term = try child.wait(io);

    // Exit code 1 means no files are ignored (normal case)
    // Exit code 0 means some files are ignored
    switch (term) {
        .exited => |code| {
            if (code != 0 and code != 1) {
                return error.GitCheckIgnoreFailed;
            }
        },
        else => {
            return error.GitCheckIgnoreFailed;
        },
    }

    var ignored_set = std.StringHashMap(void).init(allocator);
    defer ignored_set.deinit();

    var lines = std.mem.splitScalar(u8, stdout, '\n');
    while (lines.next()) |line| {
        const trimmed = std.mem.trim(u8, line, " \t\r\n");
        if (trimmed.len > 0) {
            try ignored_set.put(trimmed, {});
        }
    }

    // Return files that are NOT ignored
    var filtered: std.ArrayList([]const u8) = .empty;
    try filtered.ensureTotalCapacity(allocator, files.len);
    for (files) |file| {
        if (!ignored_set.contains(file)) {
            filtered.appendAssumeCapacity(file);
        }
    }

    return filtered.toOwnedSlice(allocator);
}

/// Recursively copies a directory and all its contents from source to destination. If files in the
/// source and dest are identical, they are not copied again.
pub fn copyDirRecursive(io: std.Io, src_path: []const u8, dest_path: []const u8, allocator: std.mem.Allocator) !void {
    var src_dir = std.Io.Dir.cwd().openDir(io, src_path, .{ .iterate = true }) catch |err| switch (err) {
        error.FileNotFound => return,
        else => return err,
    };
    defer src_dir.close(io);

    try std.Io.Dir.cwd().createDirPath(io, dest_path);

    var dest_dir = try std.Io.Dir.cwd().openDir(io, dest_path, .{});
    defer dest_dir.close(io);

    var walker = try src_dir.walk(allocator);
    defer walker.deinit();

    while (try walker.next(io)) |entry| {
        switch (entry.kind) {
            .file => {
                _ = try entry.dir.updateFile(io, entry.basename, dest_dir, entry.path, .{});
            },
            .directory => {
                try dest_dir.createDirPath(io, entry.path);
            },
            else => continue, // Skip other types like symlinks
        }
    }
}

pub fn archAndOsPair(b: *std.Build, target: std.Target) []const u8 {
    return b.fmt("{s}-{s}", .{ @tagName(target.cpu.arch), @tagName(target.os.tag) });
}

// When using Step.Run, Zig never never prints stdout to the console, only stderr. If the program doesn't put
// debug information in stderr, you don't see anything other than the exit code. This function wraps a command
// such that its stdout is redirected to stderr, so you see all output allowing you to debug why a program fails.
pub fn createCommandWithStdoutToStderr(
    b: *std.Build,
    target: ?std.Target,
    name: []const u8,
) *std.Build.Step.Run {
    const run = b.addRunArtifact(b.addExecutable(.{
        .name = name,
        .root_module = b.createModule(.{
            .root_source_file = b.path("src/build/wrap_stdout_to_stderr_cmd.zig"),
            .target = b.graph.host,
        }),
    }));

    if (builtin.target.os.tag == .linux and target != null and target.?.os.tag == .windows) {
        run.addThirdPartyEnabledArgWine(.{ .enabled = "wine64" });
        run.setEnvironmentVariable("WINEDEBUG", "-all");
    }

    return run;
}

// A wrapper for turning commands that modify files in-place into commands with input and output files.
// See wrap_inplace_cmd.zig for more information.
// To use it, create the InPlaceCmd, add args as normal to the .run field, but at some point you must call
// addInputArg() to set the input file argument and let the wrapper know which argument index it is.
pub const InPlaceCmd = struct {
    run: *std.Build.Step.Run,
    output_file: std.Build.LazyPath,

    pub fn create(b: *std.Build, args: struct {
        name: []const u8,
        out_file_is_dir: bool,
        out_file_name: []const u8,
    }) InPlaceCmd {
        const run = b.addRunArtifact(b.addExecutable(.{
            .name = args.name,
            .root_module = b.createModule(.{
                .root_source_file = b.path("src/build/wrap_inplace_cmd.zig"),
                .target = b.graph.host,
            }),
        }));
        run.addArg("PLACEHOLDER-IN-INDEX");

        const output_file =
            if (args.out_file_is_dir)
                run.addOutputDirectoryArg2(args.out_file_name, .{})
            else
                run.addOutputFileArg2(args.out_file_name, .{});

        return .{
            .run = run,
            .output_file = output_file,
        };
    }

    pub fn addInputArg(self: *const InPlaceCmd, path: std.Build.LazyPath, is_dir: bool) void {
        if (is_dir) {
            self.run.addDirectoryArg2(path, .{});
        } else {
            self.run.addFileArg2(path, .{});
        }

        std.debug.assert(std.mem.eql(u8, self.run.argv.items[1].bytes, "PLACEHOLDER-IN-INDEX"));
        self.run.argv.items[1] = .{ .bytes = self.run.step.owner.fmt("{d}", .{self.run.argv.items.len - 1}) };
    }
};

// Combines multiple files into a single output file.
// See combine_files_cmd.zig for more information.
pub fn combineFiles(b: *std.Build, out_file_name: []const u8, input_files: []const std.Build.LazyPath) std.Build.LazyPath {
    const run = b.addRunArtifact(b.addExecutable(.{
        .name = b.fmt("combine-files-{s}", .{out_file_name}),
        .root_module = b.createModule(.{
            .root_source_file = b.path("src/build/combine_files_cmd.zig"),
            .target = b.graph.host,
        }),
    }));

    const output_file = run.addOutputFileArg2(out_file_name, .{});

    for (input_files) |input_file| {
        run.addFileArg2(input_file, .{});
    }

    return output_file;
}

// Values from the .env file are kept out of the build graph's environment. Run steps would otherwise pass them
// on to their child processes, and Zig prints a child's differing environment when a step fails.
var dot_env_map: ?std.process.Environ.Map = null;

pub fn loadDotEnv(b: *std.Build) void {
    dot_env_map = .init(b.graph.arena);
    loadEnvFile(b.graph.io, b.root.root_dir.handle, &dot_env_map.?) catch {};
}

// For configure-time lookups: .env takes priority over the process environment.
pub fn env(b: *std.Build, key: []const u8) ?[]const u8 {
    if (dot_env_map) |*map| {
        if (map.get(key)) |val| return val;
    }
    return b.graph.environ_map.get(key);
}

// Based on https://github.com/zigster64/dotenv.zig
// SPDX-License-Identifier: MIT
// Copyright (c) 2024 Scribe of the Ziggurat
fn loadEnvFile(io: std.Io, dir: std.Io.Dir, env_map: *std.process.Environ.Map) !void {
    var file = dir.openFile(io, ".env", .{}) catch {
        return;
    };
    defer file.close(io);

    var buf: [1024 * 16]u8 = undefined;
    var file_reader = file.reader(io, &buf);
    const in_stream = &file_reader.interface;

    while (try in_stream.takeDelimiter('\n')) |line| {
        // ignore commented out lines
        if (line.len > 0 and line[0] == '#') {
            continue;
        }
        // split into KEY and Value
        if (std.mem.findScalar(u8, line, '=')) |index| {
            const key = line[0..index];
            var value = line[index + 1 ..];

            // If the value starts and ends with quotes, remove them
            if (value.len >= 2 and ((value[0] == '"' and value[value.len - 1] == '"') or
                (value[0] == '\'' and value[value.len - 1] == '\'')))
            {
                value = value[1 .. value.len - 1];
            }

            try env_map.put(key, value);
        }
    }
}

pub fn envAsBool(b: *std.Build, key: []const u8) ?bool {
    const val = env(b, key) orelse return null;
    if (std.mem.eql(u8, val, "true") or std.mem.eql(u8, val, "1")) return true;
    if (std.mem.eql(u8, val, "false") or std.mem.eql(u8, val, "0")) return false;
    return null;
}

pub fn decodeBase64(allocator: std.mem.Allocator, name: []const u8, base64: []const u8) []const u8 {
    const size = std.base64.standard.Decoder.calcSizeForSlice(base64) catch {
        std.debug.panic("Invalid base64 in {s}", .{name});
    };

    const decoded = allocator.alloc(u8, size) catch @panic("OOM");

    std.base64.standard.Decoder.decode(decoded, base64) catch {
        std.debug.panic("Invalid base64 in {s}", .{name});
    };

    return decoded;
}

pub fn validEnvVar(b: *std.Build, name: []const u8, options: struct {
    decode_base64: bool,
    warn_desc: []const u8,
    step_to_put_warn: *std.Build.Step,
}) ?[]const u8 {
    const val = env(b, name) orelse {
        const warn = addWarn(b, b.fmt("{s} not set, {s}", .{ name, options.warn_desc }));
        options.step_to_put_warn.dependOn(&warn.step);
        return null;
    };

    if (val.len == 0) {
        const warn = addWarn(b, b.fmt("{s} is empty, {s}", .{ name, options.warn_desc }));
        options.step_to_put_warn.dependOn(&warn.step);
        return null;
    }

    return if (options.decode_base64)
        return decodeBase64(b.allocator, name, val)
    else
        val;
}

// Runs a subcommand of step_cmds.zig from the repository root. See step_cmds.zig for more information.
pub fn addStepCmd(b: *std.Build, command: []const u8) *std.Build.Step.Run {
    const exe = step_cmds_exe orelse blk: {
        const exe = b.addExecutable(.{
            .name = "step_cmds",
            .root_module = b.createModule(.{
                .root_source_file = b.path("src/build/step_cmds.zig"),
                .target = b.graph.host,
            }),
        });
        step_cmds_exe = exe;
        break :blk exe;
    };
    const run = b.addRunArtifact(exe);
    run.setName(b.fmt("step_cmds {s}", .{command}));
    run.addArg(command);
    run.setCwd(b.path("."));
    return run;
}

var step_cmds_exe: ?*std.Build.Step.Compile = null;

// A step that prints a warning but doesn't fail.
pub fn addWarn(b: *std.Build, warn_msg: []const u8) *std.Build.Step.Run {
    const run = addStepCmd(b, "warn");
    run.addArg(warn_msg);
    return run;
}

// A step that does nothing itself; it just groups its dependencies. Unlike std.Build.step(), it's not listed as
// a top-level step.
pub fn addGroupStep(b: *std.Build, name: []const u8) *std.Build.Step {
    const group = b.graph.create(std.Build.Step.TopLevel);
    group.* = .{
        .step = .init(.{ .tag = .top_level, .name = name, .owner = b }),
        .description = "",
    };
    return &group.step;
}

// The absolute path of a path relative to the build root.
pub fn pathFromRoot(b: *std.Build, sub_path: []const u8) []u8 {
    const root = b.root.root_dir.handle.realPathFileAlloc(b.graph.io, ".", b.allocator) catch |err|
        std.debug.panic("Failed to resolve the build root: {s}", .{@errorName(err)});
    return b.pathJoin(&.{ root, sub_path });
}
