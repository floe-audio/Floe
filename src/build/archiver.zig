// Copyright 2025 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

// CLI tool to create ZIP/tar.gz archives. It means we don't have to depend on external tools.

const std = @import("std");
const builtin = @import("builtin");
const c = @cImport(@cInclude("miniz.h"));

const ArchiveType = enum { zip, tar_gz };

const FileEntry = struct {
    source_path: []const u8,
    archive_path: []const u8,
};

const Archive = union(enum) {
    zip: c.mz_zip_archive,
    tar_gz: std.tar.Writer,
};

fn createZipArchivePathZ(allocator: std.mem.Allocator, path: []const u8, trailing_slash: bool) ![:0]u8 {
    const result = try std.fmt.allocPrintSentinel(
        allocator,
        "{s}{s}",
        .{ path, if (trailing_slash and !std.mem.endsWith(u8, path, "/")) "/" else "" },
        0,
    );

    if (builtin.os.tag != .windows)
        return result;

    for (result[0..result.len]) |*char| {
        if (char.* == '/') {
            char.* = '\\';
        }
    }
    return result;
}

fn addFileToArchive(
    io: std.Io,
    archive: *Archive,
    allocator: std.mem.Allocator,
    source_file_path: []const u8,
    archive_path: []const u8,
) !void {
    const cwd = std.Io.Dir.cwd();

    switch (archive.*) {
        .zip => |*zip| {
            const file_content = cwd.readFileAlloc(
                io,
                source_file_path,
                std.heap.page_allocator,
                .unlimited,
            ) catch |err| switch (err) {
                error.StreamTooLong => {
                    std.log.err("File too big: {s}\n", .{source_file_path});
                    return;
                },
                else => return err,
            };
            defer std.heap.page_allocator.free(file_content);

            const archive_path_z = try createZipArchivePathZ(allocator, archive_path, false);

            const result = c.mz_zip_writer_add_mem(
                zip,
                archive_path_z.ptr,
                file_content.ptr,
                file_content.len,
                @bitCast(@as(i32, c.MZ_DEFAULT_COMPRESSION)),
            );

            if (result == c.MZ_FALSE) {
                std.log.err("Failed to add file to archive: {s}\n", .{source_file_path});
                return error.ZipAddFileFailed;
            }
        },
        .tar_gz => |*tar_writer| {
            const file_handle = try cwd.openFile(io, source_file_path, .{});
            defer file_handle.close(io);

            const stat = try file_handle.stat(io);
            var read_buffer: [64 * 1024]u8 = undefined;
            var file_reader = file_handle.reader(io, &read_buffer);
            try tar_writer.writeFileTimestamp(archive_path, &file_reader, stat.mtime);
        },
    }
}

fn addDirToArchive(
    archive: *Archive,
    dir_path: []const u8,
) !void {
    switch (archive.*) {
        .zip => |*zip| {
            const path_z = try createZipArchivePathZ(std.heap.page_allocator, dir_path, true);

            const dir_result = c.mz_zip_writer_add_mem(
                zip,
                path_z.ptr,
                null,
                0,
                @bitCast(@as(i32, c.MZ_DEFAULT_COMPRESSION)),
            );

            if (dir_result == c.MZ_FALSE) {
                std.log.err("Failed to add directory to archive: {s}\n", .{dir_path});
                return error.ZipAddDirFailed;
            }
        },
        .tar_gz => |*tar_writer| {
            try tar_writer.writeDir(dir_path, .{});
        },
    }
}

fn addFileOrDir(io: std.Io, archive: *Archive, allocator: std.mem.Allocator, entry: FileEntry) !void {
    const cwd = std.Io.Dir.cwd();

    // Entries are allowed to be either files or directories.
    const stat = cwd.statFile(io, entry.source_path, .{}) catch |err| switch (err) {
        error.FileNotFound => {
            std.log.err("File not found: {s}\n", .{entry.source_path});
            return;
        },
        else => return err,
    };

    switch (stat.kind) {
        .file => {
            try addFileToArchive(io, archive, allocator, entry.source_path, entry.archive_path);
        },
        .directory => {
            try addDirToArchive(archive, entry.archive_path);

            var dir = cwd.openDir(io, entry.source_path, .{ .iterate = true }) catch |err| {
                std.log.err("Failed to open directory: {s}\n", .{entry.source_path});
                return err;
            };
            defer dir.close(io);

            var walker = try dir.walk(allocator);
            defer walker.deinit();

            while (try walker.next(io)) |dir_entry| {
                const full_source_path = try std.fs.path.join(
                    allocator,
                    &.{ entry.source_path, dir_entry.path },
                );

                const full_archive_path = try std.mem.join(
                    allocator,
                    "/",
                    &.{
                        std.mem.trimEnd(u8, entry.archive_path, "/"),
                        std.mem.trimStart(u8, dir_entry.path, "/"),
                    },
                );

                switch (dir_entry.kind) {
                    .file => {
                        try addFileToArchive(io, archive, allocator, full_source_path, full_archive_path);
                    },
                    .directory => {
                        try addDirToArchive(archive, try createZipArchivePathZ(allocator, full_archive_path, true));
                    },
                    else => {
                        std.log.warn("Skipping unsupported file type: {s}\n", .{full_source_path});
                    },
                }
            }
        },
        else => {
            std.log.warn("Skipping unsupported file type: {s}\n", .{entry.source_path});
        },
    }
}

fn createArchive(
    io: std.Io,
    archive_type: ArchiveType,
    allocator: std.mem.Allocator,
    out_path: []const u8,
    files: []const FileEntry,
) !void {
    switch (archive_type) {
        .zip => {
            // Create archive.
            var archive: Archive = .{ .zip = .{} };
            if (c.mz_zip_writer_init_heap(&archive.zip, 0, 65536) == c.MZ_FALSE) {
                return error.ZipInitFailed;
            }
            defer _ = c.mz_zip_writer_end(&archive.zip);

            // Add files and directories to archive.
            for (files) |file| {
                try addFileOrDir(io, &archive, allocator, file);
            }

            // Get the finalized heap archive (this also finalizes the archive). We don't bother freeing this.
            var archive_data: ?*anyopaque = null;
            var archive_size: usize = 0;
            if (c.mz_zip_writer_finalize_heap_archive(&archive.zip, &archive_data, &archive_size) == c.MZ_FALSE) {
                return error.ZipFinalizeHeapFailed;
            }

            std.debug.assert(archive_data != null);

            // Write the archive data to file.
            std.Io.Dir.cwd().writeFile(io, .{
                .sub_path = out_path,
                .data = @as([*]const u8, @ptrCast(archive_data.?))[0..archive_size],
            }) catch |err| {
                std.log.err("Failed to write archive to file: {s}\n", .{out_path});
                return err;
            };
        },
        .tar_gz => {
            // Zig 0.15's std.compress.flate cannot compress, so we build the tar in memory and gzip it with miniz.
            var tar_bytes: std.Io.Writer.Allocating = .init(allocator);
            defer tar_bytes.deinit();

            var archive: Archive = .{ .tar_gz = .{ .underlying_writer = &tar_bytes.writer } };

            // Add files and directories to archive
            for (files) |file| {
                try addFileOrDir(io, &archive, allocator, file);
            }

            try archive.tar_gz.finishPedantically();

            try writeGzipFile(io, out_path, tar_bytes.written());
        },
    }
}

fn writeGzipFile(io: std.Io, out_path: []const u8, uncompressed: []const u8) !void {
    var deflated_size: usize = 0;
    const deflated_ptr = c.tdefl_compress_mem_to_heap(
        uncompressed.ptr,
        uncompressed.len,
        &deflated_size,
        // Negative window bits means raw deflate with no zlib header.
        @intCast(c.tdefl_create_comp_flags_from_zip_params(c.MZ_DEFAULT_LEVEL, -c.MZ_DEFAULT_WINDOW_BITS, c.MZ_DEFAULT_STRATEGY)),
    ) orelse return error.GzipCompressFailed;
    defer c.mz_free(deflated_ptr);
    const deflated = @as([*]const u8, @ptrCast(deflated_ptr))[0..deflated_size];

    const out_file = try std.Io.Dir.cwd().createFile(io, out_path, .{});
    defer out_file.close(io);

    var write_buffer: [64 * 1024]u8 = undefined;
    var file_writer = out_file.writer(io, &write_buffer);
    const writer = &file_writer.interface;

    // RFC 1952 header: magic, deflate method, no flags, zero mtime, no extra flags, unknown OS.
    try writer.writeAll(&.{ 0x1f, 0x8b, 8, 0, 0, 0, 0, 0, 0, 255 });
    try writer.writeAll(deflated);
    try writer.writeInt(u32, @truncate(c.mz_crc32(c.MZ_CRC32_INIT, uncompressed.ptr, uncompressed.len)), .little);
    try writer.writeInt(u32, @truncate(uncompressed.len), .little);
    try writer.flush();
}

pub fn main(init: std.process.Init) !void {
    const allocator = init.arena.allocator();
    const io = init.io;

    const args = try init.minimal.args.toSlice(allocator);

    // Expecting at least: program name, output zip path, and one file pair (source and archive path).
    std.debug.assert(args.len >= 4);

    // First argument is archive type.
    const archive_type = std.meta.stringToEnum(ArchiveType, args[1]) orelse {
        std.log.err("Invalid archive type: {s}\n", .{args[1]});
        return error.InvalidArchiveType;
    };

    // Second argument is output zip path.
    const out_path = args[2];

    // Remaining arguments are in pairs: source path and archive path.
    const file_inputs = args[3..];
    std.debug.assert(file_inputs.len % 2 == 0);

    var files: []FileEntry = try allocator.alloc(FileEntry, file_inputs.len / 2);
    {
        var file_index: usize = 0;
        var i: usize = 0;
        while (i < file_inputs.len) : (i += 2) {
            files[file_index] = FileEntry{
                .source_path = file_inputs[i],
                .archive_path = file_inputs[i + 1],
            };
            file_index += 1;
        }
    }

    try createArchive(io, archive_type, allocator, out_path, files);
}
