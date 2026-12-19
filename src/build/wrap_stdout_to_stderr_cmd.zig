// Copyright 2025 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

// Little util that wraps a command and redirects its stdout to stderr.

// Why this exists:
// In the Zig build system when using std.Build.Step.Run, Zig never prints stdout to the console, only stderr.
// If the program doesn't put debug information in stderr, you don't see anything other than the exit code.
// This wrapper redirects stdout to stderr so you see all output, allowing you to debug why a program fails.

const builtin = @import("builtin");
const std = @import("std");

pub fn main(init: std.process.Init) !u8 {
    const allocator = init.arena.allocator();
    const io = init.io;
    const args = try init.minimal.args.toSlice(allocator);

    std.debug.assert(args.len >= 2);

    const result = try std.process.run(allocator, io, .{
        .argv = args[1..],
        .stdout_limit = .limited(10 * 1024 * 1024),
        .stderr_limit = .limited(10 * 1024 * 1024),
    });

    // Redirect stdout to stderr
    const stderr = std.Io.File.stderr();
    if (result.stdout.len > 0) stderr.writeStreamingAll(io, result.stdout) catch {};
    if (result.stderr.len > 0) stderr.writeStreamingAll(io, result.stderr) catch {};

    switch (result.term) {
        .exited => |code| {
            return code;
        },
        .signal, .stopped, .unknown => {
            stderr.writeStreamingAll(io, "terminated unexpectedly\n") catch {};
            return 1;
        },
    }
}
