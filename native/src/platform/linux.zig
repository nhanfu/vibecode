//! Linux: the process table and memory come from /proc. Files there report a size of 0, so they are read with a
//! positional read, not readFileAlloc.
const std = @import("std");
const linux = std.os.linux;
const types = @import("types.zig");

const Proc = types.Proc;
const Detail = types.Detail;

/// USER_HZ: the ticks in /proc/<pid>/stat are 1/100 of a second.
pub const ticks_per_second: u64 = 100;

pub fn selfPid() i32 {
    return @intCast(linux.getpid());
}

pub fn pageSize() u64 {
    return std.heap.pageSize();
}

/// Reads a file under /proc into `buf`. Null when it cannot be read.
fn readProc(io: std.Io, path: []const u8, buf: []u8) ?[]const u8 {
    const file = std.Io.Dir.cwd().openFile(io, path, .{}) catch return null;
    defer file.close(io);
    const n = file.readPositionalAll(io, buf, 0) catch return null;
    return buf[0..n];
}

pub fn listProcesses(io: std.Io, a: std.mem.Allocator, out: *std.ArrayList(Proc)) types.Error!void {
    var dir = std.Io.Dir.cwd().openDir(io, "/proc", .{ .iterate = true }) catch return error.Unavailable;
    defer dir.close(io);
    var it = dir.iterate();
    while (it.next(io) catch null) |entry| {
        if (out.items.len == types.max_processes) break;
        const pid = std.fmt.parseInt(i32, entry.name, 10) catch continue;
        var stat_buf: [1024]u8 = undefined;
        const path = std.fmt.allocPrint(a, "/proc/{d}/stat", .{pid}) catch continue;
        const stat = readProc(io, path, &stat_buf) orelse continue;
        // the fields after the command name (which is in parentheses): state, ppid, pgrp, ..., utime (14), stime (15),
        // rss (24), counted from 1 with the state as field 3
        const close_paren = std.mem.lastIndexOfScalar(u8, stat, ')') orelse continue;
        var tok: [22][]const u8 = undefined;
        var n: usize = 0;
        var fields = std.mem.tokenizeScalar(u8, stat[close_paren + 1 ..], ' ');
        while (n < tok.len) : (n += 1) tok[n] = fields.next() orelse break;
        if (n < tok.len) continue;
        const ppid = std.fmt.parseInt(i32, tok[1], 10) catch continue;
        const pgid = std.fmt.parseInt(i32, tok[2], 10) catch continue;
        const utime = std.fmt.parseInt(u64, tok[11], 10) catch continue;
        const stime = std.fmt.parseInt(u64, tok[12], 10) catch continue;
        const rss = std.fmt.parseInt(u64, tok[21], 10) catch continue;
        try out.append(a, .{
            .pid = pid,
            .ppid = ppid,
            .pgid = pgid,
            .ticks = utime + stime,
            .rss_bytes = rss * pageSize(),
        });
    }
}

pub fn processDetail(io: std.Io, a: std.mem.Allocator, pid: i32, max_cmd: usize) Detail {
    var comm_buf: [64]u8 = undefined;
    const comm_path = std.fmt.allocPrint(a, "/proc/{d}/comm", .{pid}) catch "";
    const comm = readProc(io, comm_path, &comm_buf) orelse "";
    const name = a.dupe(u8, std.mem.trimEnd(u8, comm, "\n")) catch "";

    var exe_buf: [4096]u8 = undefined;
    const exe_path = std.fmt.allocPrint(a, "/proc/{d}/exe", .{pid}) catch "";
    const exe_len = std.Io.Dir.cwd().readLink(io, exe_path, &exe_buf) catch 0;
    const exe = a.dupe(u8, exe_buf[0..exe_len]) catch "";

    var cmd_buf: [4096]u8 = undefined;
    const cmd_path = std.fmt.allocPrint(a, "/proc/{d}/cmdline", .{pid}) catch "";
    const raw = readProc(io, cmd_path, &cmd_buf) orelse "";
    const cut = a.dupe(u8, raw[0..@min(raw.len, max_cmd)]) catch return .{ .name = name, .exe = exe };
    for (cut) |*c| {
        if (c.* == 0) c.* = ' ';
    }
    return .{ .name = name, .exe = exe, .cmdline = std.mem.trimEnd(u8, cut, " ") };
}

pub fn processAlive(io: std.Io, pid: i32) bool {
    var buffer: [32]u8 = undefined;
    const path = std.fmt.bufPrint(&buffer, "/proc/{d}", .{pid}) catch return false;
    var dir = std.Io.Dir.cwd().openDir(io, path, .{}) catch return false;
    dir.close(io);
    return true;
}

pub fn openUrl(io: std.Io, a: std.mem.Allocator, url: []const u8) types.Error!void {
    const timeout: std.Io.Timeout = .{ .duration = .{ .raw = std.Io.Duration.fromMilliseconds(2000), .clock = .awake } };
    const result = std.process.run(a, io, .{ .argv = &.{ "xdg-open", url }, .timeout = timeout }) catch return error.Unavailable;
    a.free(result.stdout);
    a.free(result.stderr);
}

pub fn memTotal(io: std.Io) u64 {
    var buf: [8192]u8 = undefined;
    const text = readProc(io, "/proc/meminfo", &buf) orelse return 0;
    var lines = std.mem.tokenizeScalar(u8, text, '\n');
    while (lines.next()) |line| {
        if (!std.mem.startsWith(u8, line, "MemTotal:")) continue;
        var fields = std.mem.tokenizeScalar(u8, line["MemTotal:".len..], ' ');
        const kb = std.fmt.parseInt(u64, fields.next() orelse return 0, 10) catch return 0;
        return kb * 1024;
    }
    return 0;
}
