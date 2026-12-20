// Copyright 2025-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

// Little util that combines multiple files into a single output file.
// Usage: combine_files_cmd <output_file> <input_file1> <input_file2> ...

const std = @import("std");

pub fn main(init: std.process.Init) !u8 {
    const allocator = init.arena.allocator();
    const io = init.io;
    const args = try init.minimal.args.toSlice(allocator);

    if (args.len < 3) {
        std.debug.print("Usage: {s} <output_file> <input_file1> <input_file2> ...\n", .{args[0]});
        return 1;
    }

    const out_path = args[1];
    const input_files = args[2..];

    const out_file = try std.Io.Dir.cwd().createFile(io, out_path, .{});
    defer out_file.close(io);

    for (input_files) |in_path| {
        const contents = std.Io.Dir.cwd().readFileAlloc(io, in_path, allocator, .unlimited) catch |err| {
            std.debug.print("Failed to read input file '{s}': {}\n", .{ in_path, err });
            return 1;
        };

        out_file.writeStreamingAll(io, contents) catch |err| {
            std.debug.print("Failed to write to output file '{s}': {}\n", .{ out_path, err });
            return 1;
        };
    }

    return 0;
}
