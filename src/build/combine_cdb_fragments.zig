// Copyright 2025-2026 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

const std = @import("std");

const constants = @import("constants.zig");
const std_extras = @import("std_extras.zig");

// Clang's compile_commands.json (also called compilation database or CDB) is used by tools like clangd and
// clang-tidy.
//
// Clang writes one JSON fragment per compile when given the -gen-cdb-fragment-path flag. We merge those
// fragments into a compile_commands.json per build configuration.
//
// What we can rely on from Clang:
// - Each fragment has a unique name, so parallel compiles never share a file.
// - A fragment is written through a buffer that's only fully flushed when Clang exits. While the compile is
//   running, or forever if Clang is killed, the fragment is truncated and isn't valid JSON.
// - A compile that's a cache hit doesn't run Clang, so it has no fragment. The database therefore accumulates:
//   new fragments are merged into the existing one.
// - Clang fails the compile if it can't create the fragment, so the fragments folder must never be deleted.
//
// Any number of processes can be compiling and combining the same configuration at once, so:
// - Only fragments that parse are consumed, and only those are deleted. Others are left for a later run, or
//   deleted once they're old enough that they must be from a killed compile.
// - Combining is serialised by a lock file, and the database is replaced atomically.

pub const CombineOptions = struct {
    fragments_dir: []const u8,
    cdb_dir: []const u8,
    // If set, the combined cdb is also copied here.
    active_cdb_file: ?[]const u8,
};

pub const cdb_filename = "compile_commands.json";

const incomplete_fragment_max_age_seconds = 60 * 60;
const max_file_size: std.Io.Limit = .limited(1024 * 1024 * 1024);

// Paths in options are relative to root, which must be the repository root.
pub fn combineCdbFragments(io: std.Io, root: std.Io.Dir, options: CombineOptions) !void {
    var arena_state = std.heap.ArenaAllocator.init(std.heap.page_allocator);
    defer arena_state.deinit();
    const arena = arena_state.allocator();

    try root.createDirPath(io, options.cdb_dir);
    var cdb_dir = try root.openDir(io, options.cdb_dir, .{});
    defer cdb_dir.close(io);

    var lock_file = try openLockFile(io, cdb_dir);
    defer lock_file.close(io);

    const fragments = try readFragments(io, arena, root, options.fragments_dir);

    if (fragments.len != 0) {
        const existing_json: ?[]u8 = cdb_dir.readFileAlloc(io, cdb_filename, arena, max_file_size) catch null;

        // An existing database that doesn't parse is of no use, so we start again rather than fail.
        const existing: []CompileCommand = if (existing_json) |json|
            std.json.parseFromSliceLeaky([]CompileCommand, arena, json, .{ .ignore_unknown_fields = true }) catch &.{}
        else
            &.{};

        const merged_json = try mergedCdbJson(io, arena, existing, fragments);

        if (existing_json == null or !std.mem.eql(u8, existing_json.?, merged_json)) {
            var atomic_file = try cdb_dir.createFileAtomic(io, cdb_filename, .{ .replace = true });
            defer atomic_file.deinit(io);
            try atomic_file.file.writeStreamingAll(io, merged_json);
            try atomic_file.replace(io);
        }

        var fragments_dir = try root.openDir(io, options.fragments_dir, .{});
        defer fragments_dir.close(io);
        for (fragments) |fragment| fragments_dir.deleteFile(io, fragment.filename) catch {};
    }

    if (options.active_cdb_file) |active| {
        _ = cdb_dir.updateFile(io, cdb_filename, root, active, .{}) catch |err| switch (err) {
            error.FileNotFound => {},
            else => return err,
        };
    }
}

// On macOS, creating a file fails with ENOENT if another thread or process is creating it at the same time.
// std.Build.Cache has a workaround for the same race.
fn openLockFile(io: std.Io, cdb_dir: std.Io.Dir) !std.Io.File {
    const max_attempts = 100;
    var attempt: usize = 1;
    while (true) : (attempt += 1) {
        return cdb_dir.createFile(io, "lock", .{ .lock = .exclusive, .truncate = false }) catch |err| switch (err) {
            error.FileNotFound => if (attempt < max_attempts) continue else return err,
            else => return err,
        };
    }
}

const Fragment = struct {
    filename: []const u8,
    mtime_nanoseconds: i96,
    command: CompileCommand,

    fn olderThan(_: void, a: Fragment, b: Fragment) bool {
        if (a.mtime_nanoseconds != b.mtime_nanoseconds) return a.mtime_nanoseconds < b.mtime_nanoseconds;
        return std.mem.lessThan(u8, a.filename, b.filename);
    }
};

// Returns the complete fragments, oldest first. Anything that can't be read or parsed is skipped rather than
// being an error because it's probably being written by a compile that's still running.
fn readFragments(io: std.Io, arena: std.mem.Allocator, root: std.Io.Dir, fragments_dir_path: []const u8) ![]Fragment {
    var fragments: std.ArrayList(Fragment) = .empty;

    var dir = root.openDir(io, fragments_dir_path, .{ .iterate = true }) catch |err| switch (err) {
        error.FileNotFound => return &.{},
        else => return err,
    };
    defer dir.close(io);

    const now_nanoseconds = std.Io.Timestamp.now(io, .real).nanoseconds;

    var dir_it = dir.iterate();
    while (try dir_it.next(io)) |entry| {
        if (entry.kind != .file) continue;
        const filename = try arena.dupe(u8, entry.name);

        // The mtime is read before the contents so that it's never newer than what we parsed.
        const stat = dir.statFile(io, filename, .{}) catch continue;
        const contents = dir.readFileAlloc(io, filename, arena, max_file_size) catch continue;

        // Each fragment is written as an element of a JSON array: an object followed by a comma.
        const json = std.mem.trimEnd(u8, std.mem.trimEnd(u8, contents, "\n\r \t"), ",");

        var command = std.json.parseFromSliceLeaky(CompileCommand, arena, json, .{
            .ignore_unknown_fields = true,
        }) catch {
            const age_seconds = @divTrunc(now_nanoseconds - stat.mtime.nanoseconds, std.time.ns_per_s);
            if (age_seconds > incomplete_fragment_max_age_seconds) dir.deleteFile(io, filename) catch {};
            continue;
        };
        command.arguments = try argumentsForTooling(arena, command.arguments);

        try fragments.append(arena, .{
            .filename = filename,
            .mtime_nanoseconds = stat.mtime.nanoseconds,
            .command = command,
        });
    }

    std.mem.sort(Fragment, fragments.items, {}, Fragment.olderThan);
    return fragments.items;
}

// One command per source file: the newest fragment wins, then whatever was already in the database. Commands
// for source files that no longer exist are dropped. The result is sorted so that it's deterministic.
fn mergedCdbJson(
    io: std.Io,
    arena: std.mem.Allocator,
    existing: []const CompileCommand,
    fragments: []const Fragment,
) ![]u8 {
    var command_by_source_path: std.StringArrayHashMapUnmanaged(CompileCommand) = .empty;

    for (existing) |command|
        try command_by_source_path.put(arena, try absoluteSourcePath(arena, command), command);
    for (fragments) |fragment|
        try command_by_source_path.put(arena, try absoluteSourcePath(arena, fragment.command), fragment.command);

    var source_paths: std.ArrayList([]const u8) = .empty;
    for (command_by_source_path.keys()) |source_path| {
        std.Io.Dir.cwd().access(io, source_path, .{}) catch continue;
        try source_paths.append(arena, source_path);
    }

    std.mem.sort([]const u8, source_paths.items, {}, struct {
        fn lessThan(_: void, a: []const u8, b: []const u8) bool {
            return std.mem.lessThan(u8, a, b);
        }
    }.lessThan);

    var out: std.Io.Writer.Allocating = .init(arena);
    var stringify: std.json.Stringify = .{
        .writer = &out.writer,
        .options = .{ .emit_null_optional_fields = false },
    };
    try stringify.beginArray();
    for (source_paths.items) |source_path| try stringify.write(command_by_source_path.get(source_path).?);
    try stringify.endArray();
    return out.written();
}

// The same source file can be spelt in different ways, such as with a leading './'.
fn absoluteSourcePath(arena: std.mem.Allocator, command: CompileCommand) ![]u8 {
    return std.fs.path.resolve(arena, &.{ command.directory, command.file });
}

fn argumentsForTooling(arena: std.mem.Allocator, arguments: []const []u8) ![][]u8 {
    var result: std.ArrayList([]u8) = try .initCapacity(arena, arguments.len);

    var index: usize = 0;
    while (index < arguments.len) {
        const arg = arguments[index];

        // Clang tooling strips anything that looks like an output option, including disabled target
        // features such as '-Xclang -target-feature -Xclang -olympus'. That leaves the surrounding
        // -Xclang pairs misaligned, so we remove these whole sequences.
        if (index + 3 < arguments.len and
            std.mem.eql(u8, arg, "-Xclang") and
            std.mem.eql(u8, arguments[index + 1], "-target-feature") and
            std.mem.eql(u8, arguments[index + 2], "-Xclang") and
            std.mem.startsWith(u8, arguments[index + 3], "-o"))
        {
            index += 4;
            continue;
        }

        // Clang tooling is often a different version of clang, which can't read our precompiled headers.
        if (index + 1 < arguments.len and
            (std.mem.eql(u8, arg, "-include-pch") or
                (std.mem.eql(u8, arg, "-Xclang") and std.mem.eql(u8, arguments[index + 1], "-fmodule-format=obj"))))
        {
            index += 2;
            continue;
        }

        index += 1;

        const unwanted_args = [_][]const u8{
            "--no-default-config", // clangd doesn't like this flag
            "-ftime-trace", // clang-tidy doesn't like this flag being there
            "-fsanitize=thread", // windows WSL clangd doesn't like this flag being there
            "-ObjC++", // clang-tidy doesn't like this
        };
        const is_unwanted = for (unwanted_args) |unwanted| {
            if (std.mem.eql(u8, arg, unwanted)) break true;
        } else false;
        if (!is_unwanted) result.appendAssumeCapacity(arg);
    }

    return result.items;
}

pub const CompileCommand = struct {
    directory: []u8,
    file: []u8,
    output: ?[]u8 = null,
    arguments: [][]u8,
};

// A Run step that combines the fragments of each target added with addTarget().
pub const CombineCdbStep = struct {
    run: *std.Build.Step.Run,

    pub fn addTarget(self: CombineCdbStep, target_info: CdbTargetInfo) void {
        self.run.addArgs(&.{
            target_info.fragments_dir,
            target_info.cdb_dir,
            if (target_info.set_as_active) "active" else "inactive",
        });
    }
};

pub const CdbTargetInfo = struct {
    fragments_dir: []const u8,
    cdb_dir: []const u8,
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

// The combine steps don't run when a build fails or is interrupted, which leaves fragments behind. We combine
// at configure time as well so that the database catches up at the start of the next build. This is also what
// makes a configuration the active one as soon as it's built, even if nothing needs compiling.
pub fn combineAtConfigureTime(b: *std.Build, target_info: CdbTargetInfo) void {
    combineCdbFragments(b.graph.io, b.root.root_dir.handle, .{
        .fragments_dir = target_info.fragments_dir,
        .cdb_dir = target_info.cdb_dir,
        .active_cdb_file = if (target_info.set_as_active) activeCdbFilePath(b) else null,
    }) catch |err| {
        std.debug.print("failed to combine compile command fragments: {any}\n", .{err});
    };
}

// Relative the build root. Each build configuration has its own database, identified by config_hash, because
// the same source file is compiled with different flags in different configurations.
pub fn cdbDirPath(b: *std.Build, target: std.Target, config_hash: u64) []u8 {
    return b.pathJoin(&.{
        constants.floe_cache_relative,
        "compile_commands",
        b.fmt("{s}-{x}", .{ std_extras.archAndOsPair(b, target), config_hash }),
    });
}

// Relative the build root. We have a compile_commands.json per build configuration in separate folders.
// However, for tools like clangd, it's easier to have a single 'currently active' cdb, which is a copy of one
// of them.
fn activeCdbFilePath(b: *std.Build) []u8 {
    return b.pathJoin(&.{ constants.floe_cache_relative, cdb_filename });
}

pub fn addGenerateCdbFragmentFlags(allocator: std.mem.Allocator, flags: *std.ArrayList([]const u8), dir: []const u8) !void {
    try flags.appendSlice(allocator, &.{ "-gen-cdb-fragment-path", dir });
}

const TestFixture = struct {
    tmp: std.testing.TmpDir,
    arena_state: std.heap.ArenaAllocator,
    root_path: []const u8,

    const io = std.testing.io;
    const options: CombineOptions = .{
        .fragments_dir = "fragments",
        .cdb_dir = "cdb",
        .active_cdb_file = "active" ++ std.fs.path.sep_str ++ cdb_filename,
    };

    fn init(fixture: *TestFixture) !void {
        fixture.tmp = std.testing.tmpDir(.{});
        fixture.arena_state = .init(std.testing.allocator);
        fixture.root_path = try fixture.tmp.dir.realPathFileAlloc(io, ".", fixture.arena_state.allocator());
        try fixture.tmp.dir.createDirPath(io, options.fragments_dir);
    }

    fn deinit(fixture: *TestFixture) void {
        fixture.arena_state.deinit();
        fixture.tmp.cleanup();
    }

    fn fragmentJson(fixture: *TestFixture, source_file: []const u8, flag: []const u8) ![]u8 {
        return std.fmt.allocPrint(
            fixture.arena_state.allocator(),
            "{{ \"directory\": {f}, \"file\": \"{s}\", \"output\": \"out.o\", \"arguments\": [\"zig\", \"{s}\"]}},\n",
            .{ std.json.fmt(fixture.root_path, .{}), source_file, flag },
        );
    }

    fn writeSourceFile(fixture: *TestFixture, source_file: []const u8) !void {
        try fixture.tmp.dir.writeFile(io, .{ .sub_path = source_file, .data = "" });
    }

    fn writeFragment(
        fixture: *TestFixture,
        filename: []const u8,
        json: []const u8,
        age_seconds: i96,
    ) !void {
        var dir = try fixture.tmp.dir.openDir(io, options.fragments_dir, .{});
        defer dir.close(io);
        var file = try dir.createFile(io, filename, .{});
        defer file.close(io);
        try file.writeStreamingAll(io, json);
        const mtime: std.Io.Timestamp = .{
            .nanoseconds = std.Io.Timestamp.now(io, .real).nanoseconds - age_seconds * std.time.ns_per_s,
        };
        try file.setTimestamps(io, .{ .access_timestamp = .init(mtime), .modify_timestamp = .init(mtime) });
    }

    fn combine(fixture: *TestFixture) !void {
        try combineCdbFragments(io, fixture.tmp.dir, options);
    }

    fn readCdb(fixture: *TestFixture, path: []const u8) ![]CompileCommand {
        const arena = fixture.arena_state.allocator();
        const json = try fixture.tmp.dir.readFileAlloc(io, path, arena, max_file_size);
        return std.json.parseFromSliceLeaky([]CompileCommand, arena, json, .{});
    }

    fn readCombinedCdb(fixture: *TestFixture) ![]CompileCommand {
        return fixture.readCdb(options.cdb_dir ++ std.fs.path.sep_str ++ cdb_filename);
    }

    fn fragmentExists(fixture: *TestFixture, filename: []const u8) bool {
        var dir = fixture.tmp.dir.openDir(io, options.fragments_dir, .{}) catch return false;
        defer dir.close(io);
        dir.access(io, filename, .{}) catch return false;
        return true;
    }
};

test "complete fragments are combined and consumed" {
    var fixture: TestFixture = undefined;
    try fixture.init();
    defer fixture.deinit();

    try fixture.writeSourceFile("a.cpp");
    try fixture.writeSourceFile("b.cpp");
    try fixture.writeFragment("a.cpp.0001.json", try fixture.fragmentJson("a.cpp", "-DA"), 0);
    try fixture.writeFragment("b.cpp.0001.json", try fixture.fragmentJson("b.cpp", "-ftime-trace"), 0);
    try fixture.combine();

    const commands = try fixture.readCombinedCdb();
    try std.testing.expectEqual(2, commands.len);
    try std.testing.expectEqualStrings("a.cpp", commands[0].file);
    try std.testing.expectEqualStrings("-DA", commands[0].arguments[1]);
    try std.testing.expectEqualStrings("b.cpp", commands[1].file);
    try std.testing.expectEqual(1, commands[1].arguments.len);
    try std.testing.expect(!fixture.fragmentExists("a.cpp.0001.json"));
    try std.testing.expect(!fixture.fragmentExists("b.cpp.0001.json"));

    const active = try fixture.readCdb(TestFixture.options.active_cdb_file.?);
    try std.testing.expectEqual(2, active.len);
}

test "precompiled headers are removed from commands" {
    var arena_state: std.heap.ArenaAllocator = .init(std.testing.allocator);
    defer arena_state.deinit();
    const arena = arena_state.allocator();

    var arguments: [6][]u8 = undefined;
    for (&arguments, [_][]const u8{
        "-DA", "-Xclang", "-fmodule-format=obj", "-include-pch", "engine.pch", "-DB",
    }) |*argument, text|
        argument.* = try arena.dupe(u8, text);

    const result = try argumentsForTooling(arena, &arguments);
    try std.testing.expectEqual(2, result.len);
    try std.testing.expectEqualStrings("-DA", result[0]);
    try std.testing.expectEqualStrings("-DB", result[1]);
}

test "a fragment that's still being written is left alone until it's too old to be" {
    var fixture: TestFixture = undefined;
    try fixture.init();
    defer fixture.deinit();

    try fixture.writeSourceFile("a.cpp");
    try fixture.writeSourceFile("b.cpp");
    const complete_json = try fixture.fragmentJson("b.cpp", "-DB");
    const truncated_json = complete_json[0 .. complete_json.len - 10];
    try fixture.writeFragment("a.cpp.0001.json", try fixture.fragmentJson("a.cpp", "-DA"), 0);
    try fixture.writeFragment("b.cpp.0001.json", truncated_json, 0);
    try fixture.writeFragment("b.cpp.0002.json", truncated_json, incomplete_fragment_max_age_seconds + 60);
    try fixture.writeFragment("b.cpp.0003.json", "", 0);
    try fixture.combine();

    const commands = try fixture.readCombinedCdb();
    try std.testing.expectEqual(1, commands.len);
    try std.testing.expectEqualStrings("a.cpp", commands[0].file);
    try std.testing.expect(fixture.fragmentExists("b.cpp.0001.json"));
    try std.testing.expect(!fixture.fragmentExists("b.cpp.0002.json"));
    try std.testing.expect(fixture.fragmentExists("b.cpp.0003.json"));

    // The compile finishes.
    try fixture.writeFragment("b.cpp.0001.json", complete_json, 0);
    try fixture.combine();
    try std.testing.expectEqual(2, (try fixture.readCombinedCdb()).len);
}

test "newest command for a source file wins, however the file is spelt" {
    var fixture: TestFixture = undefined;
    try fixture.init();
    defer fixture.deinit();

    try fixture.writeSourceFile("a.cpp");
    try fixture.writeFragment("a.cpp.0001.json", try fixture.fragmentJson("a.cpp", "-DOLDEST"), 30);
    try fixture.combine();

    try fixture.writeFragment("a.cpp.0002.json", try fixture.fragmentJson("a.cpp", "-DNEWEST"), 10);
    try fixture.writeFragment("a.cpp.0003.json", try fixture.fragmentJson("./a.cpp", "-DOLDER"), 20);
    try fixture.combine();

    const commands = try fixture.readCombinedCdb();
    try std.testing.expectEqual(1, commands.len);
    try std.testing.expectEqualStrings("-DNEWEST", commands[0].arguments[1]);
}

test "commands accumulate, except those for deleted source files" {
    var fixture: TestFixture = undefined;
    try fixture.init();
    defer fixture.deinit();

    try fixture.writeSourceFile("a.cpp");
    try fixture.writeSourceFile("b.cpp");
    try fixture.writeFragment("a.cpp.0001.json", try fixture.fragmentJson("a.cpp", "-DA"), 0);
    try fixture.writeFragment("b.cpp.0001.json", try fixture.fragmentJson("b.cpp", "-DB"), 0);
    try fixture.combine();

    try fixture.tmp.dir.deleteFile(TestFixture.io, "b.cpp");
    try fixture.writeSourceFile("c.cpp");
    try fixture.writeFragment("c.cpp.0001.json", try fixture.fragmentJson("c.cpp", "-DC"), 0);
    try fixture.combine();

    const commands = try fixture.readCombinedCdb();
    try std.testing.expectEqual(2, commands.len);
    try std.testing.expectEqualStrings("a.cpp", commands[0].file);
    try std.testing.expectEqualStrings("c.cpp", commands[1].file);
}

test "an unreadable existing database is replaced" {
    var fixture: TestFixture = undefined;
    try fixture.init();
    defer fixture.deinit();

    try fixture.tmp.dir.createDirPath(TestFixture.io, TestFixture.options.cdb_dir);
    try fixture.tmp.dir.writeFile(TestFixture.io, .{
        .sub_path = TestFixture.options.cdb_dir ++ std.fs.path.sep_str ++ cdb_filename,
        .data = "[{\"directory\": \"/x\", \"fi",
    });
    try fixture.writeSourceFile("a.cpp");
    try fixture.writeFragment("a.cpp.0001.json", try fixture.fragmentJson("a.cpp", "-DA"), 0);
    try fixture.combine();

    try std.testing.expectEqual(1, (try fixture.readCombinedCdb()).len);
}

test "disabled target features are removed along with their -Xclang pairs" {
    var arena_state = std.heap.ArenaAllocator.init(std.testing.allocator);
    defer arena_state.deinit();
    const arena = arena_state.allocator();

    var arguments: std.ArrayList([]u8) = .empty;
    for ([_][]const u8{
        "zig",     "-Xclang",         "-target-feature", "-Xclang",  "+avx",
        "-Xclang", "-target-feature", "-Xclang",         "-olympus", "--no-default-config",
        "-DKEEP",
    }) |arg| try arguments.append(arena, try arena.dupe(u8, arg));

    const result = try argumentsForTooling(arena, arguments.items);
    try std.testing.expectEqual(6, result.len);
    try std.testing.expectEqualStrings("+avx", result[4]);
    try std.testing.expectEqualStrings("-DKEEP", result[5]);
}

test "combining from several threads while fragments are being written loses nothing" {
    var fixture: TestFixture = undefined;
    try fixture.init();
    defer fixture.deinit();

    const num_source_files = 200;

    const Compiler = struct {
        // Mimics Clang: the fragment is incomplete for a while, then completed.
        fn run(f: *TestFixture, jsons: []const []const u8) !void {
            var dir = try f.tmp.dir.openDir(TestFixture.io, TestFixture.options.fragments_dir, .{});
            defer dir.close(TestFixture.io);
            for (jsons, 0..) |json, source_index| {
                var name_buffer: [64]u8 = undefined;
                const filename = try std.fmt.bufPrint(&name_buffer, "{d}.cpp.0001.json", .{source_index});
                var file = try dir.createFile(TestFixture.io, filename, .{});
                defer file.close(TestFixture.io);
                try file.writeStreamingAll(TestFixture.io, json[0 .. json.len / 2]);
                try std.Thread.yield();
                try file.writeStreamingAll(TestFixture.io, json[json.len / 2 ..]);
            }
        }
    };

    const Combiner = struct {
        fn run(f: *TestFixture, compiling: *std.atomic.Value(bool), failed: *std.atomic.Value(bool)) void {
            while (compiling.load(.acquire))
                combineCdbFragments(TestFixture.io, f.tmp.dir, TestFixture.options) catch |err| {
                    std.debug.print("combining failed: {any}\n", .{err});
                    failed.store(true, .release);
                };
        }
    };

    var jsons: [num_source_files][]const u8 = undefined;
    for (&jsons, 0..) |*json, source_index| {
        var name_buffer: [64]u8 = undefined;
        const source_file = try std.fmt.bufPrint(&name_buffer, "{d}.cpp", .{source_index});
        try fixture.writeSourceFile(source_file);
        json.* = try fixture.fragmentJson(source_file, "-DA");
    }

    var compiling: std.atomic.Value(bool) = .init(true);
    var failed: std.atomic.Value(bool) = .init(false);
    var combiners: [4]std.Thread = undefined;
    for (&combiners) |*combiner|
        combiner.* = try std.Thread.spawn(.{}, Combiner.run, .{ &fixture, &compiling, &failed });

    const compile_result = Compiler.run(&fixture, &jsons);
    compiling.store(false, .release);
    for (combiners) |combiner| combiner.join();
    try compile_result;
    try std.testing.expect(!failed.load(.acquire));

    try fixture.combine();
    try std.testing.expectEqual(num_source_files, (try fixture.readCombinedCdb()).len);
}
