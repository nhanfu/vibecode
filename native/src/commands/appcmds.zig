//! Small app-level commands: settings, opening a link in the desktop's browser, relaunching the app.

const std = @import("std");
const cmd = @import("root.zig");
const settings = @import("settings.zig");

// ---------------- settings ----------------

pub fn appSettings(_: cmd.Invocation, output: []u8) ![]const u8 {
    return cmd.json(output, settings.get());
}

const allowed_settings = [_][]const u8{ "theme", "dropOpacity", "dropHeight", "hideOnBlur", "seeThrough" };

/// `{ patch }`: only the page-level settings may change through here.
pub fn appSetSettings(invocation: cmd.Invocation, output: []u8) ![]const u8 {
    var arena = std.heap.ArenaAllocator.init(cmd.gpa);
    defer arena.deinit();
    const a = arena.allocator();
    const args = try cmd.args(struct { patch: std.json.Value }, a, invocation);
    var clean = std.json.ObjectMap.empty;
    switch (args.patch) {
        .object => |object| for (object.keys(), object.values()) |key, value| {
            for (allowed_settings) |allowed| {
                if (std.mem.eql(u8, key, allowed)) try clean.put(a, key, value);
            }
        },
        else => return cmd.fail(output, "patch must be an object"),
    }
    const next = settings.update(clean) catch |err| return cmd.fail(output, @errorName(err));
    return cmd.json(output, next);
}

/// `{ url }`: opens an http(s) link in the desktop's browser.
pub fn appOpenExternal(invocation: cmd.Invocation, output: []u8) ![]const u8 {
    var arena = std.heap.ArenaAllocator.init(cmd.gpa);
    defer arena.deinit();
    const a = arena.allocator();
    const args = try cmd.args(struct { url: []const u8 }, a, invocation);
    if (std.mem.startsWith(u8, args.url, "http://") or std.mem.startsWith(u8, args.url, "https://")) {
        const result = std.process.run(cmd.gpa, cmd.io, .{ .argv = &.{ "xdg-open", args.url }, .timeout = cmd.helper_timeout }) catch |err| return cmd.fail(output, @errorName(err));
        cmd.gpa.free(result.stdout);
        cmd.gpa.free(result.stderr);
    }
    return cmd.json(output, null);
}

pub fn appRelaunch(_: cmd.Invocation, output: []u8) ![]const u8 {
    if (std.c.getenv("ZERO_NATIVE_FRONTEND_URL") != null) return cmd.json(output, false);
    var arena = std.heap.ArenaAllocator.init(cmd.gpa);
    defer arena.deinit();
    const a = arena.allocator();
    const exe = std.process.executablePathAlloc(cmd.io, a) catch |err| return cmd.fail(output, @errorName(err));
    _ = std.process.spawn(cmd.io, .{ .argv = &.{ "/bin/sh", "-c", "sleep 1; exec \"$0\"", exe } }) catch |err| return cmd.fail(output, @errorName(err));
    std.process.exit(0);
}

// ---------------- resource use ----------------

/// One process from /proc: its parent, its CPU ticks so far (user + system), and its resident pages.
const Proc = struct { pid: i32, ppid: i32, ticks: u64, rss_pages: u64 };
const max_procs = 4096;
/// How many of the app's processes the detail list shows (the busiest first).
const max_listed = 30;

/// A process of the app as the page shows it.
const Row = struct { pid: i32, name: []const u8, cpu: f64, memBytes: u64 };

// the previous reading: the machine total, and each process's ticks, so CPU is the share used since then
var last_ticks: u64 = 0;
var last_ms: u64 = 0;
var have_last = false;
var last_pids: [max_procs]i32 = undefined;
var last_pid_ticks: [max_procs]u64 = undefined;
var last_pid_count: usize = 0;

/// Reads a file under /proc into `buf`. Files there report a size of 0, so readFileAlloc would return nothing; a
/// positional read gets the contents. Null when the file cannot be read.
fn readProc(path: []const u8, buf: []u8) ?[]const u8 {
    const file = std.Io.Dir.cwd().openFile(cmd.io, path, .{}) catch return null;
    defer file.close(cmd.io);
    const n = file.readPositionalAll(cmd.io, buf, 0) catch return null;
    return buf[0..n];
}

/// The app and the processes it started (its web view, its plugins), read from /proc. `cpu` is the share of the whole
/// machine used since the last call (0–100); `memBytes` is the resident memory summed over those processes, out of
/// `memTotal`. `procs` lists the busiest of them, each with its own cpu and memory. The first call has no earlier
/// reading, so its cpu values are 0.
pub fn appStats(_: cmd.Invocation, output: []u8) ![]const u8 {
    var arena = std.heap.ArenaAllocator.init(cmd.gpa);
    defer arena.deinit();
    const a = arena.allocator();

    const self_pid: i32 = @intCast(std.os.linux.getpid());
    var procs: [max_procs]Proc = undefined;
    var count: usize = 0;
    var dir = std.Io.Dir.cwd().openDir(cmd.io, "/proc", .{ .iterate = true }) catch return cmd.fail(output, "no /proc");
    defer dir.close(cmd.io);
    var it = dir.iterate();
    while (it.next(cmd.io) catch null) |entry| {
        if (count == max_procs) break;
        const pid = std.fmt.parseInt(i32, entry.name, 10) catch continue;
        var stat_buf: [1024]u8 = undefined;
        const path = std.fmt.allocPrint(a, "/proc/{d}/stat", .{pid}) catch continue;
        const stat = readProc(path, &stat_buf) orelse continue;
        // the fields after the command name (which is in parentheses): state, ppid, ..., utime (11), stime (12), rss (21)
        const close_paren = std.mem.lastIndexOfScalar(u8, stat, ')') orelse continue;
        var tok: [22][]const u8 = undefined;
        var n: usize = 0;
        var fields = std.mem.tokenizeScalar(u8, stat[close_paren + 1 ..], ' ');
        while (n < tok.len) : (n += 1) tok[n] = fields.next() orelse break;
        if (n < tok.len) continue;
        const ppid = std.fmt.parseInt(i32, tok[1], 10) catch continue;
        const utime = std.fmt.parseInt(u64, tok[11], 10) catch continue;
        const stime = std.fmt.parseInt(u64, tok[12], 10) catch continue;
        const rss = std.fmt.parseInt(u64, tok[21], 10) catch continue;
        procs[count] = .{ .pid = pid, .ppid = ppid, .ticks = utime + stime, .rss_pages = rss };
        count += 1;
    }

    // the app's own process, and every process started from inside the set, until no more join
    var inside = [_]bool{false} ** max_procs;
    for (procs[0..count], 0..) |p, i| {
        if (p.pid == self_pid) inside[i] = true;
    }
    var changed = true;
    while (changed) {
        changed = false;
        for (procs[0..count], 0..) |p, i| {
            if (inside[i]) continue;
            for (procs[0..count], 0..) |parent, j| {
                if (inside[j] and parent.pid == p.ppid) {
                    inside[i] = true;
                    changed = true;
                    break;
                }
            }
        }
    }

    const now = cmd.nowMs();
    const cores: f64 = @floatFromInt(std.Thread.getCpuCount() catch 1);
    const seconds = @as(f64, @floatFromInt(if (have_last and now > last_ms) now - last_ms else 0)) / 1000.0;
    // USER_HZ is 100 on Linux: 100 ticks a second per core. A share of the whole machine is ticks / (seconds * cores).
    const share = struct {
        fn of(ticks_used: u64, secs: f64, n_cores: f64) f64 {
            if (secs <= 0) return 0;
            return std.math.clamp(@as(f64, @floatFromInt(ticks_used)) / 100.0 / (secs * n_cores) * 100.0, 0.0, 100.0);
        }
    }.of;

    var ticks: u64 = 0;
    var rss_pages: u64 = 0;
    var rows: std.ArrayList(Row) = .empty;
    var pid_ticks: [max_procs]u64 = undefined;
    var pid_list: [max_procs]i32 = undefined;
    var members: usize = 0;
    for (procs[0..count], 0..) |p, i| {
        if (!inside[i]) continue;
        ticks += p.ticks;
        rss_pages += p.rss_pages;
        // this process's CPU since the last reading: its ticks minus the ticks it had then (0 when it is new)
        var before: ?u64 = null;
        for (last_pids[0..last_pid_count], last_pid_ticks[0..last_pid_count]) |lp, lt| {
            if (lp == p.pid) before = lt;
        }
        const used: u64 = if (before) |b| (if (p.ticks >= b) p.ticks - b else 0) else 0;
        pid_list[members] = p.pid;
        pid_ticks[members] = p.ticks;
        members += 1;
        var comm_buf: [64]u8 = undefined;
        const comm = readProc(std.fmt.allocPrint(a, "/proc/{d}/comm", .{p.pid}) catch "", &comm_buf) orelse "";
        const name = std.mem.trimEnd(u8, comm, "\n");
        rows.append(a, .{
            .pid = p.pid,
            .name = if (name.len > 0) name else "?",
            .cpu = share(used, seconds, cores),
            .memBytes = p.rss_pages * std.heap.pageSize(),
        }) catch {};
    }

    var cpu: f64 = 0;
    if (have_last and now > last_ms and ticks >= last_ticks) cpu = share(ticks - last_ticks, seconds, cores);
    last_ticks = ticks;
    last_ms = now;
    have_last = true;
    last_pid_count = @min(members, max_procs);
    @memcpy(last_pids[0..last_pid_count], pid_list[0..last_pid_count]);
    @memcpy(last_pid_ticks[0..last_pid_count], pid_ticks[0..last_pid_count]);

    // the busiest first (by CPU, then memory), the first few only
    std.mem.sort(Row, rows.items, {}, struct {
        fn busier(_: void, x: Row, y: Row) bool {
            if (x.cpu != y.cpu) return x.cpu > y.cpu;
            return x.memBytes > y.memBytes;
        }
    }.busier);
    const listed = rows.items[0..@min(rows.items.len, max_listed)];

    const page: u64 = std.heap.pageSize();
    return cmd.json(output, .{
        .cpu = cpu,
        .memBytes = rss_pages * page,
        .memTotal = memTotalBytes(),
        .processes = members,
        .procs = listed,
    });
}

/// MemTotal from /proc/meminfo, in bytes (0 when it cannot be read).
fn memTotalBytes() u64 {
    var buf: [8192]u8 = undefined;
    const text = readProc("/proc/meminfo", &buf) orelse return 0;
    var lines = std.mem.tokenizeScalar(u8, text, '\n');
    while (lines.next()) |line| {
        if (!std.mem.startsWith(u8, line, "MemTotal:")) continue;
        var fields = std.mem.tokenizeScalar(u8, line["MemTotal:".len..], ' ');
        const kb = std.fmt.parseInt(u64, fields.next() orelse return 0, 10) catch return 0;
        return kb * 1024;
    }
    return 0;
}
