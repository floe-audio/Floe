// Copyright 2025-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

// Rather than bash scripts, we use Zig for our scripting needs because:
// - It's robustly cross-platform
// - Much easier to avoid painful debugging issues and complexity when doing something non-trivial
// - Removes our dependencies on various shell tools like parallel, fd, jq, etc.

const std = @import("std");
const builtin = @import("builtin");
const std_extras = @import("std_extras.zig");
const TestHttpServer = @import("TestHttpServer.zig");

const Context = struct {
    allocator: std.mem.Allocator,
    io: std.Io,
    env_map: *const std.process.Environ.Map,
};

// TSan tests fail on GitHub's macOS runners due to environment issues, so we skip them there. Whether they
// work needs re-evaluating whenever we update Zig.
const skip_macos_tsan_on_github_actions = true;
comptime {
    const evaluated_with_zig = std.SemanticVersion.parse("0.17.1") catch unreachable;
    if (skip_macos_tsan_on_github_actions and builtin.zig_version.order(evaluated_with_zig) != .eq)
        @compileError("Zig version changed: re-evaluate whether TSan tests work on GitHub's macOS runners, then update skip_macos_tsan_on_github_actions.");
}

pub fn main(init: std.process.Init) !u8 {
    var context = Context{
        .allocator = init.arena.allocator(),
        .io = init.io,
        .env_map = init.environ_map,
    };

    const args = try init.minimal.args.toSlice(context.allocator);

    if (args.len < 2) {
        std.debug.print("Usage: {s} <command>\n", .{args[0]});
        return 1;
    }

    const command = args[1];

    if (std.mem.eql(u8, command, "format")) {
        return runFormat(&context);
    } else if (std.mem.eql(u8, command, "create-gh-release")) {
        return runCreateGithubRelease(&context);
    } else if (std.mem.eql(u8, command, "close-released-issues")) {
        return runCloseReleasedIssues(&context);
    } else if (std.mem.eql(u8, command, "upload-errors")) {
        return runUploadErrors(&context);
    } else if (std.mem.eql(u8, command, "ci")) {
        return runCi(&context, .full);
    } else if (std.mem.eql(u8, command, "ci-basic")) {
        return runCi(&context, .basic);
    } else if (std.mem.eql(u8, command, "website-promote-beta-to-stable")) {
        return runWebsitePromoteBetaToStable(&context);
    } else if (std.mem.eql(u8, command, "update-copyright-years")) {
        return runUpdateCopyrightYears(&context);
    } else if (std.mem.eql(u8, command, "benchmark-ci")) {
        return runBenchmarkCi(&context);
    } else {
        std.log.err("Unknown command: {s}\n", .{command});
        return 1;
    }
}

// `docusaurus docs:version` does not allow overwriting an existing version.
// We workaround this by deleting the existing stable version. But if we
// were to now run `docs:version stable`, it errors because as part of its
// process it partly builds the site (to get the sidebars, etc.) and finds
// references to the versions that we just deleted. So we temporarily
// remove all references.
fn runWebsitePromoteBetaToStable(context: *Context) !u8 {
    const io = context.io;
    const website_path = "website";

    var dir = try std.Io.Dir.cwd().openDir(io, website_path, .{});
    defer dir.close(io);

    dir.deleteFile(io, "versions.json") catch |err| switch (err) {
        error.FileNotFound => {},
        else => return err,
    };

    // These already handle the case where the directories don't exist.
    try dir.deleteTree(io, "versioned_sidebars");
    try dir.deleteTree(io, "versioned_docs");

    // Workaround errors due to missing version references.
    const config_name = "versions-config.js";
    const backup_config_name = "versions-config.js.backup";
    try dir.copyFile(config_name, dir, backup_config_name, io, .{});
    defer {
        // Restore. We can't really do anything about errors here.
        dir.rename(backup_config_name, dir, config_name, io) catch {
            std.log.warn("Failed to restore versions-config.js from backup\n", .{});
        };
    }

    try dir.writeFile(io, .{ .sub_path = config_name, .data = "export default {};\n" });

    var child = try std.process.spawn(io, .{
        .argv = &.{ "npm", "run", "docusaurus", "docs:version", "stable" },
        .cwd = .{ .dir = dir },
        .stdin = .ignore,
    });
    const result = try child.wait(io);

    switch (result) {
        .exited => |code| {
            if (code != 0) {
                std.log.err("npm command failed with exit code {d}\n", .{code});
                return code;
            }
        },
        else => {
            std.debug.print("npm command terminated unexpectedly: {any}\n", .{result});
            return 1;
        },
    }

    // Stable docs keep pointing at the images and videos they were promoted with.
    try dir.createDirPath(io, "versioned_asset_manifests");
    try dir.copyFile("asset-manifest.json", dir, "versioned_asset_manifests/version-stable.json", io, .{});

    return 0;
}

fn runFormat(context: *Context) !u8 {
    const source_files = try std_extras.findSourceFiles(context.io, context.allocator, .{
        .dir_path = "src",
        .extensions = &.{ ".cpp", ".hpp", ".h", ".mm" },
        .exclude_folders = &.{"shaders"},
    });

    var args: std.ArrayList([]const u8) = .empty;
    defer args.deinit(context.allocator);

    try args.append(context.allocator, "clang-format");
    try args.append(context.allocator, "-i");

    for (source_files) |file| {
        const full_path = try std.fs.path.join(context.allocator, &.{ "src", file });
        try args.append(context.allocator, try context.allocator.dupe(u8, full_path));
    }

    var child = try std.process.spawn(context.io, .{ .argv = args.items });
    const result = try child.wait(context.io);

    return switch (result) {
        .exited => |code| code,
        else => 1,
    };
}

fn runUpdateCopyrightYears(context: *Context) !u8 {
    const allocator = context.allocator;
    const io = context.io;
    var stdout_buffer: [4096]u8 = undefined;
    var stdout_writer = std.Io.File.stdout().writerStreaming(io, &stdout_buffer);
    const stdout = &stdout_writer.interface;
    defer stdout.flush() catch {};

    const source_files = try std_extras.findSourceFiles(io, allocator, .{
        .dir_path = "src",
        .extensions = &.{ ".cpp", ".hpp", ".h", ".mm", ".zig" },
        .exclude_folders = &.{},
    });

    var updated_count: usize = 0;

    for (source_files) |file| {
        const full_path = try std.fs.path.join(allocator, &.{ "src", file });

        // Get git years for this file, excluding commits that only updated copyright years.
        const git_result = std.process.run(allocator, io, .{
            .argv = &.{
                "git",                                      "log",
                "--format=%ad",                             "--date=format:%Y",
                "--follow",                                 "--invert-grep",
                "--grep=run script:update-copyright-years", "--fixed-strings",
                "--",                                       full_path,
            },
        }) catch continue;

        if (git_result.term != .exited or git_result.term.exited != 0) continue;
        if (git_result.stdout.len == 0) continue;

        var git_min_year: u16 = std.math.maxInt(u16);
        var git_max_year: u16 = 0;
        var year_lines = std.mem.splitScalar(u8, std.mem.trim(u8, git_result.stdout, " \n\r\t"), '\n');
        while (year_lines.next()) |line| {
            const year = std.fmt.parseInt(u16, std.mem.trim(u8, line, " \r\t"), 10) catch continue;
            git_min_year = @min(git_min_year, year);
            git_max_year = @max(git_max_year, year);
        }
        if (git_max_year == 0) continue;

        // Read file and find copyright line.
        const contents = std.Io.Dir.cwd().readFileAlloc(io, full_path, allocator, .limited(1024 * 1024 * 4)) catch continue;

        const marker = "// Copyright ";
        const suffix = " Sam Windell";
        const marker_pos = std.mem.find(u8, contents, marker) orelse continue;
        const after_marker = contents[marker_pos + marker.len ..];
        const suffix_pos = std.mem.find(u8, after_marker, suffix) orelse continue;
        const year_part = after_marker[0..suffix_pos];

        // Parse existing years.
        var existing_first: u16 = 0;
        var existing_last: u16 = 0;
        if (std.mem.findScalar(u8, year_part, '-')) |dash| {
            existing_first = std.fmt.parseInt(u16, year_part[0..dash], 10) catch continue;
            existing_last = std.fmt.parseInt(u16, year_part[dash + 1 ..], 10) catch continue;
        } else {
            existing_first = std.fmt.parseInt(u16, year_part, 10) catch continue;
            existing_last = existing_first;
        }

        // Only ever increase dates.
        const new_first = @min(existing_first, git_min_year);
        const new_last = @max(existing_last, git_max_year);

        if (new_first == existing_first and new_last == existing_last) continue;

        // Build new year string and splice into file contents.
        const new_year_part = if (new_first == new_last)
            try allocator.print("{d}", .{new_first})
        else
            try allocator.print("{d}-{d}", .{ new_first, new_last });

        const new_contents = try std.mem.concat(allocator, u8, &.{
            contents[0 .. marker_pos + marker.len],
            new_year_part,
            contents[marker_pos + marker.len + suffix_pos ..],
        });

        try std.Io.Dir.cwd().writeFile(io, .{ .sub_path = full_path, .data = new_contents });
        try stdout.print("{s}: {s} -> {s}\n", .{ full_path, year_part, new_year_part });
        updated_count += 1;
    }

    try stdout.print("\n{d} files updated.\n", .{updated_count});
    return 0;
}

fn runCreateGithubRelease(context: *Context) !u8 {
    const version = std.mem.trim(
        u8,
        try std.Io.Dir.cwd().readFileAlloc(context.io, "version.txt", context.allocator, .limited(1024)),
        " \n\r\t",
    );
    const version_sem = std.SemanticVersion.parse(version) catch |err| {
        std.log.err("version.txt is not valid '{s}': {}\n", .{ version, err });
        return 1;
    };

    var changelog_lines: std.ArrayList([]const u8) = .empty;

    // Read changelog and find version section
    {
        const version_header = try context.allocator.print("## {s}", .{version});
        const changelog_content = try std.Io.Dir.cwd().readFileAlloc(
            context.io,
            "website/docs/changelog.mdx",
            context.allocator,
            .limited(1024 * 1024 * 4),
        );

        var lines = std.mem.splitScalar(u8, changelog_content, '\n');
        var found_version = false;

        while (lines.next()) |line| {
            if (found_version) {
                // Check if we hit the next section (## followed by non-#)
                if (std.mem.startsWith(u8, line, "## ") and !std.mem.startsWith(u8, line, "## #")) {
                    break;
                }
                try changelog_lines.append(context.allocator, line);
            } else if (std.mem.eql(u8, line, version_header)) {
                found_version = true;
            }
        }

        if (!found_version) {
            std.log.err("Version {s} not found in changelog\n", .{version});
            return 1;
        }
    }

    const changes_filepath = try tempFilePath(context.io, context.allocator, context.env_map);
    defer std.Io.Dir.deleteFileAbsolute(context.io, changes_filepath) catch {};
    {
        var file = try std.Io.Dir.createFileAbsolute(context.io, changes_filepath, .{});
        defer file.close(context.io);
        var buffer: [4096]u8 = undefined;
        var file_writer = file.writer(context.io, &buffer);
        const writer = &file_writer.interface;

        for (changelog_lines.items, 0..) |line, i| {
            if (i == changelog_lines.items.len - 1 and changelog_lines.items.len > 0) {
                // Don't print newline for last line, and handle empty case
                if (line.len > 0) {
                    try writer.print("{s}", .{line});
                }
            } else {
                try writer.print("{s}\n", .{line});
            }
        }

        try writer.flush();
    }

    // Create draft release
    {
        var gh_args: std.ArrayList([]const u8) = .empty;

        try gh_args.append(context.allocator, "gh");
        try gh_args.append(context.allocator, "release");
        try gh_args.append(context.allocator, "create");
        try gh_args.append(context.allocator, try context.allocator.print("v{s}", .{version}));

        try gh_args.append(context.allocator, "--draft");

        try gh_args.append(context.allocator, "--title");
        try gh_args.append(context.allocator, try context.allocator.print("Release v{s}", .{version}));

        try gh_args.append(context.allocator, "--notes-file");
        try gh_args.append(context.allocator, changes_filepath);

        if (version_sem.pre != null)
            try gh_args.append(context.allocator, "--prerelease");

        const result = try std.process.run(context.allocator, context.io, .{
            .argv = gh_args.items,
        });

        if (result.stdout.len > 0)
            try std.Io.File.stderr().writeStreamingAll(context.io, result.stdout);
        if (result.stderr.len > 0)
            try std.Io.File.stdout().writeStreamingAll(context.io, result.stderr);

        if (result.term != .exited or result.term.exited != 0) {
            std.log.err("gh release command failed: {any}\n", .{result.term});
            return 1;
        }
    }

    return 0;
}

// Issues that are solved but not yet released are labelled "awaiting-release". After a release, this comments
// on each of them, removes the label and closes them. Failures are only warnings: they shouldn't fail a release.
fn runCloseReleasedIssues(context: *Context) !u8 {
    const io = context.io;
    const label = "awaiting-release";

    const version = std.mem.trim(
        u8,
        try std.Io.Dir.cwd().readFileAlloc(io, "version.txt", context.allocator, .limited(1024)),
        " \n\r\t",
    );

    const list_result = try std.process.run(context.allocator, io, .{
        .argv = &.{ "gh", "issue", "list", "--label", label, "--state", "open", "--limit", "1000", "--json", "number", "--jq", ".[].number" },
    });
    if (list_result.term != .exited or list_result.term.exited != 0) {
        std.log.warn("failed to fetch issue list: {s}", .{list_result.stderr});
        return 0;
    }

    const comment = try context.allocator.print(
        "This issue has been resolved and is now available in release {s}: https://floe.audio/download",
        .{version},
    );

    var num_closed: u32 = 0;
    var num_failed: u32 = 0;
    var issue_numbers = std.mem.tokenizeAny(u8, list_result.stdout, " \n\r\t");
    while (issue_numbers.next()) |issue_number| {
        std.debug.print("Processing issue #{s}\n", .{issue_number});

        const steps = [_][]const []const u8{
            &.{ "gh", "issue", "comment", issue_number, "--body", comment },
            &.{ "gh", "issue", "edit", issue_number, "--remove-label", label },
            &.{ "gh", "issue", "close", issue_number, "--reason", "completed" },
        };
        const succeeded = for (steps) |argv| {
            const term = try runInherited(io, argv);
            if (term != .exited or term.exited != 0) {
                std.log.warn("'gh issue {s}' failed for #{s}", .{ argv[2], issue_number });
                // A failed comment isn't worth leaving the issue open for.
                if (!std.mem.eql(u8, argv[2], "comment")) break false;
            }
        } else true;

        if (succeeded) num_closed += 1 else num_failed += 1;
    }

    std.debug.print("Released {s}: {d} issue(s) closed, {d} failed\n", .{ version, num_closed, num_failed });
    return 0;
}

fn runUploadErrors(context: *Context) !u8 {
    // Determine the logs directory based on the OS
    const logs_dir = switch (builtin.target.os.tag) {
        .linux => blk: {
            const home = context.env_map.get("HOME") orelse {
                std.log.err("HOME environment variable not set\n", .{});
                return 1;
            };
            break :blk try std.fs.path.join(context.allocator, &.{ home, ".local", "state", "Floe", "Logs" });
        },
        .macos => blk: {
            const home = context.env_map.get("HOME") orelse {
                std.log.err("HOME environment variable not set\n", .{});
                return 1;
            };
            break :blk try std.fs.path.join(context.allocator, &.{ home, "Library", "Logs", "Floe" });
        },
        .windows => blk: {
            const localappdata = context.env_map.get("LOCALAPPDATA") orelse {
                std.log.err("LOCALAPPDATA environment variable not set\n", .{});
                return 1;
            };
            break :blk try std.fs.path.join(context.allocator, &.{ localappdata, "Floe", "Logs" });
        },
        else => {
            std.log.err("Unsupported OS\n", .{});
            return 1;
        },
    };

    // Check if directory exists
    const io = context.io;
    var dir = std.Io.Dir.cwd().openDir(io, logs_dir, .{ .iterate = true }) catch |err| switch (err) {
        error.FileNotFound => {
            // Directory doesn't exist, nothing to do
            return 0;
        },
        else => {
            std.log.err("Error opening logs directory: {}\n", .{err});
            return 1;
        },
    };
    defer dir.close(io);

    // Iterate through files in the directory
    var iterator = dir.iterate();
    while (try iterator.next(io)) |entry| {
        if (entry.kind != .file) continue;

        // Check if file has .floe-report extension
        if (!std.mem.endsWith(u8, entry.name, ".floe-report")) continue;

        // Upload the report using sentry-cli
        const full_path = try std.fs.path.join(context.allocator, &.{ logs_dir, entry.name });

        const result = std.process.run(context.allocator, io, .{
            .argv = &.{ "sentry-cli", "send-envelope", "--raw", full_path },
        }) catch |err| {
            std.log.err("Failed to run sentry-cli for {s}: {}\n", .{ entry.name, err });
            continue;
        };
        defer context.allocator.free(result.stdout);
        defer context.allocator.free(result.stderr);

        var print_streams = false;

        switch (result.term) {
            .exited => |code| {
                if (code == 0) {
                    // Successfully uploaded, remove the file
                    dir.deleteFile(io, entry.name) catch |err| {
                        std.log.warn("Failed to delete {s}: {}\n", .{ entry.name, err });
                    };
                } else {
                    std.log.err("sentry-cli failed for {s} with exit code {d}\n", .{ entry.name, code });
                    print_streams = true;
                }
            },
            else => {
                std.log.err("sentry-cli terminated unexpectedly for {s}: {any}\n", .{ entry.name, result.term });
                print_streams = true;
            },
        }

        if (print_streams) {
            if (result.stdout.len > 0) {
                std.Io.File.stderr().writeStreamingAll(io, result.stdout) catch {};
            }
            if (result.stderr.len > 0) {
                std.Io.File.stderr().writeStreamingAll(io, result.stderr) catch {};
            }
        }
    }

    return 0;
}

const CiTask = struct {
    args: []const []const u8,
    term: std.process.Child.Term,
    stdout: []u8,
    stderr: []u8,
    time_taken_seconds: f64,
    timed_out: bool,

    pub fn writeArgs(self: *const CiTask, writer: *std.Io.Writer) !void {
        try writer.writeAll("zig build");
        for (self.args) |arg| {
            try writer.print(" {s}", .{arg});
        }
    }
};

const CiReport = struct {
    context: *Context,
    mutex: std.Io.Mutex,
    job_slots: std.Io.Semaphore,
    arena: std.heap.ArenaAllocator,
    tasks: std.ArrayList(CiTask),
    any_timed_out: std.atomic.Value(bool) = std.atomic.Value(bool).init(false),

    pub fn returnCode(self: *const CiReport) u8 {
        for (self.tasks.items) |task| {
            if (task.term != .exited or task.term.exited != 0) {
                return 1;
            }
        }
        return 0;
    }

    fn sortTasksAlphabetic(ctx: void, a: CiTask, b: CiTask) bool {
        _ = ctx;
        var a_buf: [4096]u8 = undefined;
        var b_buf: [4096]u8 = undefined;
        var a_writer = std.Io.Writer.fixed(&a_buf);
        var b_writer = std.Io.Writer.fixed(&b_buf);

        a.writeArgs(&a_writer) catch @panic("args too long");
        b.writeArgs(&b_writer) catch @panic("args too long");

        return std.ascii.lessThanIgnoreCase(a_writer.buffered(), b_writer.buffered());
    }

    pub fn print(report: *CiReport, summary_writer: *std.Io.Writer) !void {
        std.sort.pdq(CiTask, report.tasks.items, {}, sortTasksAlphabetic);

        // Print diagnostics for failed tasks.
        {
            const io = report.context.io;
            const stream = std.Io.File.stdout();
            var buffer: [4096]u8 = undefined;
            var stream_writer = stream.writerStreaming(io, &buffer);
            const writer = &stream_writer.interface;

            // GitHub Actions logs seem to always show ANSI escape codes correctly, even if the terminal config isn't
            // detected properly.
            const is_github_actions = report.context.env_map.get("GITHUB_ACTIONS") != null;
            const console: std.Io.Terminal = .{
                .writer = writer,
                .mode = if (is_github_actions) .escape_codes else try .detect(
                    io,
                    stream,
                    report.context.env_map.get("NO_COLOR") != null,
                    report.context.env_map.get("CLICOLOR_FORCE") != null,
                ),
            };

            for (report.tasks.items) |task| {
                if (task.term == .exited and task.term.exited == 0) {
                    continue;
                }

                // Heading.
                {
                    try console.setColor(.magenta);
                    try writer.writeAll("[");

                    try writer.writeAll("\"");
                    try task.writeArgs(writer);
                    try writer.writeAll("\"");

                    switch (task.term) {
                        .exited => |code| {
                            try writer.print(" failed with exit code {d}", .{code});
                        },
                        .signal, .stopped, .unknown => {
                            try writer.print(" terminated unexpectedly by {any}", .{task.term});
                        },
                    }

                    try writer.writeAll("]");
                    try console.setColor(.reset);
                    try writer.writeAll("\n");
                }

                // Stdout and stderr.
                const Output = struct {
                    name: []const u8,
                    data: []u8,
                };
                for ([_]Output{
                    .{ .name = "stdout", .data = task.stdout },
                    .{ .name = "stderr", .data = task.stderr },
                }) |output| {
                    try console.setColor(.blue);
                    try writer.print("[{s}]", .{output.name});
                    try console.setColor(.reset);
                    try writer.writeAll("\n");

                    if (output.data.len == 0) {
                        try writer.writeAll("(no output)\n");
                        continue;
                    }

                    if (is_github_actions)
                        try writer.print("::group::{s}\n", .{output.name});

                    try writer.writeAll(output.data);
                    try writer.writeAll("\n");

                    if (is_github_actions)
                        try writer.writeAll("::endgroup::\n");
                }
            }
            try writer.flush();
        }

        // Summary markdown table.
        {
            try summary_writer.writeAll("| Command | Exit Code | Time Taken |\n");
            try summary_writer.writeAll("|---|---|---|\n");

            for (report.tasks.items) |task| {
                try summary_writer.writeAll("| ");

                // Command column
                try task.writeArgs(summary_writer);

                try summary_writer.writeAll(" | ");

                // Exit code/termination info column
                switch (task.term) {
                    .exited => |code| {
                        try summary_writer.print("{s} {d}", .{ if (code == 0) "✅" else "❌", code });
                    },
                    .signal, .stopped, .unknown => {
                        try summary_writer.print("{s} Terminated: {any}", .{ "❌", task.term });
                    },
                }
                if (task.timed_out)
                    try summary_writer.writeAll(" (timeout)");

                try summary_writer.writeAll(" | ");

                // Time taken column
                try summary_writer.print("{d:.2}s", .{task.time_taken_seconds});

                try summary_writer.writeAll(" |\n");
            }
        }
    }
};

fn tryRunZigBuild(ci_report: *CiReport, args: []const []const u8) !void {
    const io = ci_report.context.io;

    if (ci_report.any_timed_out.load(.acquire)) {
        ciLog("Skipped", args, "a previous task timed out", .{});
        return;
    }

    var arena = std.heap.ArenaAllocator.init(std.heap.page_allocator);
    defer _ = arena.deinit();
    const allocator = arena.allocator();

    const zig_exe = ci_report.context.env_map.get("ZIG_EXE") orelse {
        return error.EnvVarNotSet;
    };

    const gha_out_file: ?[]const u8 = if (args.len != 0 and std.mem.eql(u8, args[0], "test") and ci_report.context.env_map.get("GITHUB_ACTIONS") != null)
        try tempFilePath(io, allocator, ci_report.context.env_map)
    else
        null;
    defer if (gha_out_file) |path| std.Io.Dir.deleteFileAbsolute(io, path) catch {};

    const full_args = blk: {
        var num_args = args.len + 3;
        if (gha_out_file != null) num_args += 2;
        const full_args = try allocator.alloc([]const u8, num_args);
        var pos: usize = 0;
        full_args[pos] = zig_exe;
        pos += 1;
        full_args[pos] = "build";
        pos += 1;
        for (args) |arg| {
            full_args[pos] = arg;
            pos += 1;
        }
        full_args[pos] = "-Dbgfx-renderer=false";
        pos += 1;
        if (gha_out_file) |path| {
            full_args[pos] = "--";
            pos += 1;
            full_args[pos] = try allocator.print("--gha-annotations-output-path={s}", .{
                path,
            });
            pos += 1;
        }
        break :blk full_args;
    };

    const start_time = std.Io.Clock.Timestamp.now(io, .awake);

    var child = try std.process.spawn(io, .{
        .argv = full_args,
        .stdin = .ignore,
        .stdout = .pipe,
        .stderr = .pipe,
    });
    ciLog("Spawned", args, "", .{});
    // No-op if the child has already been waited for.
    defer child.kill(io);

    const timeout_seconds = 60 * 60;
    const deadline: std.Io.Timeout = .{
        .deadline = start_time.addDuration(.{ .raw = .fromSeconds(timeout_seconds), .clock = .awake }),
    };

    var stdout: []const u8 = &.{};
    var stderr: []const u8 = &.{};
    var timed_out = false;

    // Collect outputs
    {
        var multi_reader_buffer: std.Io.File.MultiReader.Buffer(2) = undefined;
        var multi_reader: std.Io.File.MultiReader = undefined;
        multi_reader.init(allocator, io, multi_reader_buffer.toStreams(), &.{ child.stdout.?, child.stderr.? });
        defer multi_reader.deinit();

        const max_bytes = 20 * 1024 * 1024;
        while (multi_reader.fill(64, deadline)) |_| {
            if (multi_reader.reader(0).bufferedLen() > max_bytes or multi_reader.reader(1).bufferedLen() > max_bytes) {
                return error.OutputTooLarge;
            }
        } else |err| switch (err) {
            error.EndOfStream => {},
            error.Timeout => timed_out = true,
            else => |e| return e,
        }

        stdout = try multi_reader.toOwnedSlice(0);
        stderr = try multi_reader.toOwnedSlice(1);
    }

    const term: std.process.Child.Term = if (timed_out) blk: {
        ciLog("Timeout", args, "timed out after {d} seconds, killing", .{timeout_seconds});
        ci_report.any_timed_out.store(true, .release);
        child.kill(io);
        break :blk if (builtin.target.os.tag == .windows) .{ .exited = 1 } else .{ .signal = .TERM };
    } else try child.wait(io);

    {
        var stdout_parts_buffer: [2][]const u8 = undefined;
        var stdout_parts = std.ArrayList([]const u8).initBuffer(&stdout_parts_buffer);
        try stdout_parts.appendBounded(stdout);
        if (gha_out_file) |path| {
            const annotations = std.Io.Dir.cwd().readFileAlloc(io, path, allocator, .limited(1024 * 1024 * 4)) catch |err|
                if (err == error.FileNotFound) "" else return err;

            if (annotations.len != 0)
                try stdout_parts.appendBounded(annotations);
        }

        ci_report.mutex.lockUncancelable(io);
        defer ci_report.mutex.unlock(io);
        const ci_allocator = ci_report.arena.allocator();
        const task = CiTask{
            .args = args,
            .term = term,
            .stdout = try std.mem.join(ci_allocator, "\n", stdout_parts.items),
            .stderr = try ci_allocator.dupe(u8, stderr),
            .time_taken_seconds = @as(f64, @floatFromInt(start_time.untilNow(io).raw.toNanoseconds())) / std.time.ns_per_s,
            .timed_out = timed_out,
        };
        try ci_report.tasks.append(ci_allocator, task);
    }
}

fn ciLog(prefix: []const u8, args: []const []const u8, comptime fmt: []const u8, fmt_args: anytype) void {
    var buffer: [1024]u8 = undefined;
    const locked_stderr = std.debug.lockStderr(&buffer);
    defer std.debug.unlockStderr();
    const stderr = &locked_stderr.file_writer.interface;
    stderr.print("[ci] {s}: zig build", .{prefix}) catch return;
    for (args) |arg| {
        stderr.print(" {s}", .{arg}) catch return;
    }
    if (fmt.len > 0) {
        stderr.writeAll(" — ") catch return;
        stderr.print(fmt, fmt_args) catch return;
    }
    stderr.writeAll("\n") catch return;
}

fn runZigBuild(ci_report: *CiReport, args: []const []const u8) void {
    const io = ci_report.context.io;
    ci_report.job_slots.waitUncancelable(io);
    defer ci_report.job_slots.post(io);

    ciLog("Starting", args, "", .{});

    _ = tryRunZigBuild(ci_report, args) catch |err| {
        ciLog("Error", args, "{any}", .{err});
        if (@errorReturnTrace()) |st|
            std.debug.dumpErrorReturnTrace(st);
        return;
    };

    ciLog("Finished", args, "", .{});
}

fn spawnZigBuild(group: *std.Io.Group, ci_report: *CiReport, args: []const []const u8) void {
    const args_copy = ci_report.arena.allocator().dupe([]const u8, args) catch @panic("OOM");
    group.concurrent(ci_report.context.io, runZigBuild, .{ ci_report, args_copy }) catch @panic("concurrency unavailable");
}

// On Linux, CI runs inside a Nix devshell, where an unpinned "native" target resolves to Nix's own glibc rather
// than the runner's, so binaries built that way fail to run.
const native_glibc_target_arg: ?[]const u8 = if (builtin.target.os.tag == .linux) "-Dtargets=linux" else null;

// Like spawnZigBuild, but for invocations that build and run native binaries.
fn spawnZigBuildNative(group: *std.Io.Group, ci_report: *CiReport, args: []const []const u8) void {
    const extra: []const []const u8 = if (native_glibc_target_arg) |a| &.{a} else &.{};
    const args_copy = std.mem.concat(ci_report.arena.allocator(), []const u8, &.{ args, extra }) catch @panic("OOM");
    group.concurrent(ci_report.context.io, runZigBuild, .{ ci_report, args_copy }) catch @panic("concurrency unavailable");
}

// Outputs markdown table to stdout.
fn runCi(context: *Context, test_level: enum { basic, full }) !u8 {
    const io = context.io;

    var ci_report: CiReport = .{
        .context = context,
        .mutex = .init,
        // 50% of CPU cores to account that the child processes probably multi-thread too.
        .job_slots = .{ .permits = @max(1, (std.Thread.getCpuCount() catch 1) / 2) },
        .arena = std.heap.ArenaAllocator.init(context.allocator),
        .tasks = std.ArrayList(CiTask).empty,
    };

    std.debug.print("[ci] CI started (level: {s})\n", .{@tagName(test_level)});

    // Start a simple HTTP server so that tests can use it.
    var http_server = TestHttpServer.start(io, context.allocator) catch |err| {
        std.log.err("Failed to start HTTP server: {}\n", .{err});
        return 1;
    };
    defer http_server.stop(io, context.allocator);

    var group: std.Io.Group = .init;
    defer group.cancel(io);

    // Just a standard zig build.
    const empty_args: []const []const u8 = &.{};
    spawnZigBuild(&group, &ci_report, empty_args);

    const core_tests = [_][]const u8{
        "test",
        "test:clap-val",
        "test:pluginval",
        "test:vst3-val",
    };

    // Tests in debug mode.
    for (core_tests) |test_cmd| {
        spawnZigBuildNative(&group, &ci_report, &.{
            test_cmd,
            "--prefix",
            "zig-out/debug",
        });
    }

    // Tests in optimised mode.
    if (test_level == .full) {
        for (core_tests) |test_cmd| {
            spawnZigBuildNative(&group, &ci_report, &.{
                test_cmd,
                "-Dbuild-mode=performance_profiling",
                "--prefix",
                "zig-out/optimised",
            });
        }
    }

    switch (builtin.target.os.tag) {
        .linux => {
            if (test_level == .full) {
                spawnZigBuildNative(&group, &ci_report, &.{
                    "test-coverage",
                });

                // Valgrind.
                // IMPROVE: run validators (in single-process mode) through valgrind
                spawnZigBuildNative(&group, &ci_report, &.{
                    "test:valgrind",
                });
                spawnZigBuildNative(&group, &ci_report, &.{
                    "test:valgrind",
                    "-Dbuild-mode=performance_profiling",
                });

                // Unit tests with thread sanitizer.
                spawnZigBuild(&group, &ci_report, &.{
                    "test",
                    "-Dsanitize-thread",
                    "-Dtargets=linux",
                    "--prefix",
                    "zig-out/debug-sanitized",
                });
                spawnZigBuild(&group, &ci_report, &.{
                    "test",
                    "-Dsanitize-thread",
                    "-Dtargets=linux",
                    "-Dbuild-mode=performance_profiling",
                    "--prefix",
                    "zig-out/optimised-sanitized",
                });

                // We choose Linux to do OS-agnostic checks.
                spawnZigBuild(&group, &ci_report, &.{
                    "check:clang-tidy",
                    "-Dtargets=x86_64-linux,x86_64-windows,aarch64-macos",
                });
                spawnZigBuildNative(&group, &ci_report, &.{"script:website-build"});
            }

            spawnZigBuild(&group, &ci_report, &.{"check:reuse"});
            spawnZigBuild(&group, &ci_report, &.{"check:format"});
        },
        .windows => {
            spawnZigBuild(&group, &ci_report, &.{"test:windows-install"});
        },
        .macos => {
            const run_tsan = !(skip_macos_tsan_on_github_actions and context.env_map.get("GITHUB_ACTIONS") != null);
            if (test_level == .full and run_tsan) {
                spawnZigBuild(&group, &ci_report, &.{
                    "test",
                    "-Dsanitize-thread",
                    "--prefix",
                    "zig-out/debug-sanitized",
                });
                spawnZigBuild(&group, &ci_report, &.{
                    "test",
                    "-Dsanitize-thread",
                    "-Dbuild-mode=performance_profiling",
                    "--prefix",
                    "zig-out/optimised-sanitized",
                });
            }

            const au_install_location = try auInstallLocation(context);
            spawnZigBuild(&group, &ci_report, &.{ "test:pluginval-au", "--prefix", au_install_location });
            spawnZigBuild(&group, &ci_report, &.{ "test:auval", "--prefix", au_install_location });
        },
        else => {},
    }

    std.debug.print("[ci] Waiting for first batch of tasks...\n", .{});
    try group.await(io);
    std.debug.print("[ci] First batch complete.\n", .{});

    if (test_level == .full) {
        switch (builtin.target.os.tag) {
            .macos => {
                // AU tests require the plugin to be installed to the AU system location. We therefore cannot run
                // multiple parallel AU testing with different binaries (such as debug binary and optimised binary).
                // So we run another set of AU tests here.

                const au_install_location = try auInstallLocation(context);

                spawnZigBuild(&group, &ci_report, &.{
                    "test:pluginval-au",
                    "-Dbuild-mode=performance_profiling",
                    "--prefix",
                    au_install_location,
                });
                spawnZigBuild(&group, &ci_report, &.{
                    "test:auval",
                    "-Dbuild-mode=performance_profiling",
                    "--prefix",
                    au_install_location,
                });

                std.debug.print("[ci] Waiting for second batch (macOS AU tests)...\n", .{});
                try group.await(io);
                std.debug.print("[ci] Second batch complete.\n", .{});
            },
            else => {},
        }
    }

    {
        var file: ?std.Io.File = null;
        defer if (file) |f| f.close(io);

        var stdout_buffer: [4096]u8 = undefined;
        var stdout_writer = std.Io.File.stdout().writerStreaming(io, &stdout_buffer);
        var file_buffer: [4096]u8 = undefined;
        var file_writer: std.Io.File.Writer = undefined;

        var writer = &stdout_writer.interface;

        if (context.env_map.get("GITHUB_STEP_SUMMARY")) |summary_path| {
            file = try std.Io.Dir.cwd().createFile(io, summary_path, .{
                .read = true,
                .truncate = false,
            });
            file_writer = file.?.writer(io, &file_buffer);
            try file_writer.seekTo(try file.?.length(io));

            writer = &file_writer.interface;
        }

        ci_report.print(writer) catch |err| {
            std.log.err("Failed to print CI report: {any}\n", .{err});
            return 1;
        };

        try writer.flush();
    }

    std.debug.print("[ci] Uploading error logs...\n", .{});
    // Upload logs
    _ = try runUploadErrors(context);

    const ret = ci_report.returnCode();
    std.debug.print("[ci] CI finished (return code: {d})\n", .{ret});
    return ret;
}

fn auInstallLocation(context: *Context) ![]const u8 {
    // Get HOME
    const home = context.env_map.get("HOME") orelse {
        return error.EnvVarNotSet;
    };
    const result = try std.fs.path.join(context.allocator, &.{ home, "Library", "Audio", "Plug-Ins" });
    return result;
}

// This code is from https://github.com/liyu1981/tmpfile.zig
// Licensed under the MIT License. Copyright liyu1981.
const WindowsTempDir = struct {
    const DWORD = std.os.windows.DWORD;
    const LPWSTR = std.os.windows.LPWSTR;
    const MAX_PATH = std.os.windows.MAX_PATH;
    const WCHAR = std.os.windows.WCHAR;

    pub extern "C" fn GetTempPath2W(BufferLength: DWORD, Buffer: LPWSTR) DWORD;

    pub fn get(allocator: std.mem.Allocator) ![]const u8 {
        // use GetTempPathW2, https://learn.microsoft.com/en-us/windows/win32/api/fileapi/nf-fileapi-gettemppathw
        var wchar_buf: [MAX_PATH + 2]WCHAR = undefined;
        wchar_buf[MAX_PATH + 1] = 0;
        const ret = GetTempPath2W(MAX_PATH + 1, wchar_buf[0 .. MAX_PATH + 1 :0].ptr);
        if (ret != 0) {
            const path = wchar_buf[0..ret];
            return std.unicode.utf16LeToUtf8Alloc(allocator, path);
        } else {
            return error.GetTempPath2WFailed;
        }
    }
};

fn tempFilePath(io: std.Io, allocator: std.mem.Allocator, env_map: *const std.process.Environ.Map) ![]const u8 {
    var dir = switch (builtin.target.os.tag) {
        .linux, .macos => env_map.get("TMPDIR") orelse "/tmp",
        .windows => try WindowsTempDir.get(allocator),
        else => return error.UnsupportedOS,
    };

    std.Io.Dir.cwd().createDirPath(io, dir) catch |err| {
        std.log.err("Failed to create temp directory {s}: {any}\n", .{ dir, err });
        return err;
    };

    dir = try std.Io.Dir.cwd().realPathFileAlloc(io, dir, allocator);

    var bytes: [8]u8 = undefined;
    io.random(&bytes);

    const codec = std.base64.url_safe_no_pad;

    const size = codec.Encoder.calcSize(bytes.len);
    const b64_buf = try allocator.alloc(u8, size);
    defer allocator.free(b64_buf);
    const filename = codec.Encoder.encode(b64_buf, &bytes);

    return try std.fs.path.join(allocator, &.{ dir, filename });
}

/// Run benchmarks with hyperfine and track results with Bencher.
///
/// Requires the following environment variables:
///   BENCHER_API_TOKEN - Bencher API token for authentication.
///
/// Optional environment variables:
///   BENCHER_PROJECT  - Bencher project slug (default: "floe-benchmarks").
///   BENCHER_BRANCH   - Branch name to track (default: "develop").
///   BENCHER_TESTBED  - Testbed name (default: "ubuntu-latest").
///   GITHUB_TOKEN     - GitHub token for posting check annotations.
fn runBenchmarkCi(context: *Context) !u8 {
    const allocator = context.allocator;
    const io = context.io;
    var stderr_file_writer = std.Io.File.stderr().writerStreaming(io, &.{});
    const stderr_writer = &stderr_file_writer.interface;

    const project = context.env_map.get("BENCHER_PROJECT") orelse "floe-benchmarks";
    const branch = context.env_map.get("BENCHER_BRANCH") orelse "develop";
    const testbed = context.env_map.get("BENCHER_TESTBED") orelse "ubuntu-latest";
    const bencher_token = context.env_map.get("BENCHER_API_TOKEN") orelse {
        try stderr_writer.writeAll("BENCHER_API_TOKEN environment variable is not set\n");
        return 1;
    };
    const github_token = context.env_map.get("GITHUB_TOKEN");

    // Step 1: Build benchmarks.
    {
        try stderr_writer.writeAll("[benchmark-ci] Building benchmarks...\n");

        const zig_exe = context.env_map.get("ZIG_EXE") orelse {
            try stderr_writer.writeAll("ZIG_EXE environment variable is not set\n");
            return 1;
        };

        const targets_arg = native_glibc_target_arg orelse "-Dtargets=native";

        const result = try std.process.run(allocator, io, .{
            .argv = &.{ zig_exe, "build", "install:all", targets_arg, "-Dbuild-mode=performance_profiling", "-Dbgfx-renderer=false" },
        });

        if (result.term != .exited or result.term.exited != 0) {
            try stderr_writer.writeAll("[benchmark-ci] Build failed:\n");
            if (result.stdout.len > 0) try stderr_writer.writeAll(result.stdout);
            if (result.stderr.len > 0) try stderr_writer.writeAll(result.stderr);
            return 1;
        }

        try stderr_writer.writeAll("[benchmark-ci] Build succeeded.\n");
    }

    const benchmarks_exe = "zig-out/bin/floe-benchmarks";

    // Step 2: List available benchmarks.
    var benchmark_names: std.ArrayList([]const u8) = .empty;
    {
        const result = try std.process.run(allocator, io, .{
            .argv = &.{ benchmarks_exe, "--list" },
        });

        if (result.term != .exited or result.term.exited != 0) {
            try stderr_writer.writeAll("[benchmark-ci] Failed to list benchmarks:\n");
            if (result.stdout.len > 0) try stderr_writer.writeAll(result.stdout);
            if (result.stderr.len > 0) try stderr_writer.writeAll(result.stderr);
            return 1;
        }

        var lines = std.mem.splitScalar(u8, std.mem.trim(u8, result.stdout, " \n\r\t"), '\n');
        while (lines.next()) |line| {
            // Benchmarks needing a command-line argument are marked with a tab-separated suffix; they can't
            // run unattended.
            if (std.mem.indexOfScalar(u8, line, '\t') != null) continue;
            const trimmed = std.mem.trim(u8, line, " \r");
            if (trimmed.len > 0) {
                try benchmark_names.append(allocator, trimmed);
            }
        }
    }

    if (benchmark_names.items.len == 0) {
        try stderr_writer.writeAll("[benchmark-ci] No benchmarks found.\n");
        return 1;
    }

    try stderr_writer.print("[benchmark-ci] Found {d} benchmarks:\n", .{benchmark_names.items.len});
    for (benchmark_names.items) |name| {
        try stderr_writer.print("  {s}\n", .{name});
    }

    // Step 3: Build the hyperfine command.
    // hyperfine --export-json results.json --warmup 1 --command-name 'Name1' './benchmarks --filter=Name1' ...
    const results_file = "benchmark_results.json";

    var hyperfine_args: std.ArrayList([]const u8) = .empty;
    try hyperfine_args.append(allocator, "hyperfine");
    try hyperfine_args.append(allocator, "--export-json");
    try hyperfine_args.append(allocator, results_file);
    try hyperfine_args.append(allocator, "--warmup");
    try hyperfine_args.append(allocator, "1");

    for (benchmark_names.items) |name| {
        try hyperfine_args.append(allocator, "--command-name");
        try hyperfine_args.append(allocator, name);
        try hyperfine_args.append(allocator, try allocator.print("{s} --filter={s}", .{ benchmarks_exe, name }));
    }

    // Step 4: Build the bencher run command.
    // bencher run --project X --token X --branch X --testbed X --threshold-measure latency
    //   --threshold-test t_test --threshold-max-sample-size 64 --threshold-upper-boundary 0.99
    //   --thresholds-reset --err --adapter json --file results.json "hyperfine ..."
    var bencher_args: std.ArrayList([]const u8) = .empty;
    try bencher_args.append(allocator, "bencher");
    try bencher_args.append(allocator, "run");
    try bencher_args.append(allocator, "--project");
    try bencher_args.append(allocator, project);
    try bencher_args.append(allocator, "--token");
    try bencher_args.append(allocator, bencher_token);
    try bencher_args.append(allocator, "--branch");
    try bencher_args.append(allocator, branch);
    try bencher_args.append(allocator, "--testbed");
    try bencher_args.append(allocator, testbed);
    try bencher_args.append(allocator, "--threshold-measure");
    try bencher_args.append(allocator, "latency");
    try bencher_args.append(allocator, "--threshold-test");
    try bencher_args.append(allocator, "t_test");
    try bencher_args.append(allocator, "--threshold-max-sample-size");
    try bencher_args.append(allocator, "64");
    try bencher_args.append(allocator, "--threshold-upper-boundary");
    try bencher_args.append(allocator, "0.99");
    try bencher_args.append(allocator, "--thresholds-reset");
    try bencher_args.append(allocator, "--err");
    try bencher_args.append(allocator, "--adapter");
    try bencher_args.append(allocator, "shell_hyperfine");
    try bencher_args.append(allocator, "--file");
    try bencher_args.append(allocator, results_file);

    if (github_token) |token| {
        try bencher_args.append(allocator, "--github-actions");
        try bencher_args.append(allocator, token);
    }

    // The final positional argument is the command for bencher to execute.
    // We need to join the hyperfine args into a single shell command string.
    {
        var cmd_buf: std.ArrayList(u8) = .empty;
        for (hyperfine_args.items, 0..) |arg, i| {
            if (i > 0) try cmd_buf.append(allocator, ' ');
            // Shell-quote arguments that contain special characters.
            if (std.mem.indexOfAny(u8, arg, " /'\"\t") != null) {
                try cmd_buf.append(allocator, '\'');
                try cmd_buf.appendSlice(allocator, arg);
                try cmd_buf.append(allocator, '\'');
            } else {
                try cmd_buf.appendSlice(allocator, arg);
            }
        }
        try bencher_args.append(allocator, cmd_buf.items);
    }

    try stderr_writer.writeAll("[benchmark-ci] Running benchmarks with Bencher...\n");

    const result = runInherited(io, bencher_args.items) catch |err| {
        try stderr_writer.print("[benchmark-ci] Failed to run bencher: {}\n", .{err});
        if (err == error.FileNotFound)
            try stderr_writer.writeAll("[benchmark-ci] Is the 'bencher' CLI installed and on PATH?\n");
        return 1;
    };

    switch (result) {
        .exited => |code| {
            if (code != 0) {
                try stderr_writer.print("[benchmark-ci] bencher run failed with exit code {d}\n", .{code});
                return code;
            }
        },
        else => {
            try stderr_writer.print("[benchmark-ci] bencher run terminated unexpectedly: {any}\n", .{result});
            return 1;
        },
    }

    try stderr_writer.writeAll("[benchmark-ci] Benchmarks completed successfully.\n");
    return 0;
}

fn runInherited(io: std.Io, argv: []const []const u8) !std.process.Child.Term {
    var child = try std.process.spawn(io, .{ .argv = argv, .stdin = .ignore });
    return child.wait(io);
}
