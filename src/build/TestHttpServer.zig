// Copyright 2025 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

// Simple HTTP server for testing, mimics go-httpbin functionality.
// We use this to test HTTP client implementations without needing external dependencies.

const std = @import("std");
const net = std.Io.net;
const http = std.http;
const json = std.json;

server: net.Server,
loop: std.Io.Future(void),

const TestHttpServer = @This();

pub fn start(io: std.Io, allocator: std.mem.Allocator) !*TestHttpServer {
    const address = try net.IpAddress.parseIp4("127.0.0.1", 8081);

    var result = try allocator.create(TestHttpServer);
    errdefer allocator.destroy(result);
    result.server = try address.listen(io, .{ .reuse_address = true });
    errdefer result.server.deinit(io);
    result.loop = try io.concurrent(serverLoop, .{ io, result });

    return result;
}

pub fn stop(self: *TestHttpServer, io: std.Io, allocator: std.mem.Allocator) void {
    self.loop.cancel(io);
    self.server.deinit(io);
    allocator.destroy(self);
}

fn serverLoop(io: std.Io, self: *TestHttpServer) void {
    var recv_buffer: [9000]u8 = undefined;
    var send_buffer: [4096]u8 = undefined;

    while (true) {
        const connection = self.server.accept(io) catch |err| switch (err) {
            error.Canceled => return,
            else => {
                std.log.err("Failed to accept connection: {}", .{err});
                return;
            },
        };
        defer connection.close(io);

        var connection_reader = connection.reader(io, &recv_buffer);
        var connection_writer = connection.writer(io, &send_buffer);
        var server = http.Server.init(&connection_reader.interface, &connection_writer.interface);

        while (server.reader.state == .ready) {
            var request = server.receiveHead() catch |err| switch (err) {
                error.HttpConnectionClosing => break,
                else => {
                    if (connection_reader.err) |e| if (e == error.Canceled) return;
                    std.log.err("Failed to receive HTTP head: {}", .{err});
                    break;
                },
            };

            handleRequest(&request) catch |err| {
                std.log.err("Failed to handle request: {}", .{err});
                break;
            };
        }
    }
}

fn handleRequest(request: *http.Server.Request) !void {
    const method = request.head.method;
    const target = request.head.target;

    if (std.mem.eql(u8, target, "/get") and method == .GET) {
        try handleGet(request);
    } else if (std.mem.eql(u8, target, "/post") and method == .POST) {
        try handlePost(request);
    } else {
        try send404(request);
    }
}

fn handleGet(request: *http.Server.Request) !void {
    var arena = std.heap.ArenaAllocator.init(std.heap.page_allocator);
    defer arena.deinit();
    const allocator = arena.allocator();

    // Build headers object
    var headers_obj: json.ObjectMap = .empty;
    var headers_iter = request.iterateHeaders();
    while (headers_iter.next()) |header| {
        var header_array = json.Array.init(allocator);
        try header_array.append(.{ .string = header.value });
        try headers_obj.put(allocator, header.name, .{ .array = header_array });
    }

    // Build response object
    var response_obj: json.ObjectMap = .empty;
    try response_obj.put(allocator, "args", .{ .object = .empty });
    try response_obj.put(allocator, "headers", .{ .object = headers_obj });
    try response_obj.put(allocator, "method", .{ .string = "GET" });
    try response_obj.put(allocator, "origin", .{ .string = "127.0.0.1" });
    try response_obj.put(allocator, "url", .{ .string = "http://127.0.0.1:8081/get" });

    const response_value = json.Value{ .object = response_obj };

    const response_json = try json.Stringify.valueAlloc(allocator, response_value, .{ .whitespace = .indent_2 });

    try request.respond(response_json, .{
        .status = .ok,
        .extra_headers = &.{
            .{ .name = "content-type", .value = "application/json" },
        },
    });
}

fn handlePost(request: *http.Server.Request) !void {
    var arena = std.heap.ArenaAllocator.init(std.heap.page_allocator);
    defer arena.deinit();
    const allocator = arena.allocator();

    // Build headers object. Headers must be read and copied before the body, which invalidates them.
    var headers_obj: json.ObjectMap = .empty;
    var headers_iter = request.iterateHeaders();
    while (headers_iter.next()) |header| {
        var header_array = json.Array.init(allocator);
        try header_array.append(.{ .string = try allocator.dupe(u8, header.value) });
        try headers_obj.put(allocator, try allocator.dupe(u8, header.name), .{ .array = header_array });
    }

    // Read request body
    var body_buffer: [4096]u8 = undefined;
    const reader = try request.readerExpectContinue(&body_buffer);
    const body = try reader.allocRemaining(allocator, .limited(8192));

    // Build response object
    var response_obj: json.ObjectMap = .empty;
    try response_obj.put(allocator, "args", .{ .object = .empty });
    try response_obj.put(allocator, "headers", .{ .object = headers_obj });
    try response_obj.put(allocator, "method", .{ .string = "POST" });
    try response_obj.put(allocator, "origin", .{ .string = "127.0.0.1" });
    try response_obj.put(allocator, "url", .{ .string = "http://127.0.0.1:8081/post" });
    try response_obj.put(allocator, "data", .{ .string = body });
    try response_obj.put(allocator, "files", .{ .object = .empty });
    try response_obj.put(allocator, "form", .{ .object = .empty });
    try response_obj.put(allocator, "json", .null);

    const response_value = json.Value{ .object = response_obj };

    const response_json = try json.Stringify.valueAlloc(allocator, response_value, .{ .whitespace = .indent_2 });

    try request.respond(response_json, .{
        .status = .ok,
        .extra_headers = &.{
            .{ .name = "content-type", .value = "application/json" },
        },
    });
}

fn send404(request: *http.Server.Request) !void {
    try request.respond("Not Found", .{
        .status = .not_found,
        .extra_headers = &.{
            .{ .name = "content-type", .value = "text/plain" },
        },
    });
}
