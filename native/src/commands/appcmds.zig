//! Small app-level commands: settings, opening a link in the desktop's browser, relaunching the app.

const std = @import("std");
const cmd = @import("root.zig");
const settings = @import("settings.zig");
const native_plugins = @import("native_plugins.zig");

// ---------------- settings ----------------

pub fn appSettings(_: cmd.Invocation, output: []u8) ![]const u8 {
    return cmd.json(output, settings.get());
}

const allowed_settings = [_][]const u8{ "theme", "dropOpacity", "dropHeight", "hideOnBlur", "seeThrough", "barOpacity", "panelOrder" };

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
    // A native plugin that follows the theme (the browser) is told the new one at once.
    if (clean.contains("theme")) native_plugins.setThemeAll(!std.mem.eql(u8, next.theme, "light"));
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
    var arena = std.heap.ArenaAllocator.init(cmd.gpa);
    defer arena.deinit();
    const a = arena.allocator();
    const exe = std.process.executablePathAlloc(cmd.io, a) catch |err| return cmd.fail(output, @errorName(err));
    _ = std.process.spawn(cmd.io, .{ .argv = &.{ "/bin/sh", "-c", "sleep 1; exec \"$0\"", exe } }) catch |err| return cmd.fail(output, @errorName(err));
    std.process.exit(0);
}

// ---------------- resource use ----------------

const plugins = @import("plugins.zig");

/// One process from /proc: its parent, its CPU ticks so far (user + system), and its resident pages.
const Proc = struct { pid: i32, ppid: i32, ticks: u64, rss_pages: u64 };
const max_procs = 4096;
/// The process view lists at most this many processes (the busiest first); the meter's list is shorter.
const max_listed = 200;
const max_hover = 30;

/// A process of the app as the pages show it: where it sits in the tree, which tab (plugin) it belongs to,
/// its command line, and its own CPU share of the whole machine and resident memory.
pub const Row = struct { pid: i32, ppid: i32, name: []const u8, exe: []const u8, cmd: []const u8, group: []const u8, cpu: f64, memBytes: u64 };

/// One reading of the app's processes.
pub const Sample = struct { cpu: f64, memBytes: u64, memTotal: u64, processes: usize, rows: []Row };

// the previous reading: the machine total, and each process's ticks, so CPU is the share used since then. Both
// commands take readings through sample(), so the time between two readings is always the time since the last one.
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

/// The program a process runs (its /proc/<pid>/exe path), or "" when it cannot be read (another user's process).
fn exePath(a: std.mem.Allocator, pid: i32) []const u8 {
    var buf: [4096]u8 = undefined;
    const path = std.fmt.allocPrint(a, "/proc/{d}/exe", .{pid}) catch return "";
    const n = std.Io.Dir.cwd().readLink(cmd.io, path, &buf) catch return "";
    return a.dupe(u8, buf[0..n]) catch "";
}

/// The command line as one line: its NUL separators become spaces, and it is cut to `max` bytes.
fn commandLine(a: std.mem.Allocator, pid: i32, max: usize) []const u8 {
    var buf: [4096]u8 = undefined;
    const path = std.fmt.allocPrint(a, "/proc/{d}/cmdline", .{pid}) catch return "";
    const raw = readProc(path, &buf) orelse return "";
    const out = a.dupe(u8, raw[0..@min(raw.len, max)]) catch return "";
    for (out) |*c| {
        if (c.* == 0) c.* = ' ';
    }
    return std.mem.trimEnd(u8, out, " ");
}

/// The app's processes now: the app itself, and every process started from inside that set (its web view, its
/// plugins), each with its share of the machine's CPU since the previous reading. Null when /proc cannot be read.
/// Only the `detail` busiest processes get their name, program, command line and group read (each is a few file
/// reads); the others are left out of `rows`, but still count in `processes`.
pub fn sample(a: std.mem.Allocator, detail: usize) !?Sample {
    const self_pid: i32 = @intCast(std.os.linux.getpid());
    var procs: [max_procs]Proc = undefined;
    var count: usize = 0;
    var dir = std.Io.Dir.cwd().openDir(cmd.io, "/proc", .{ .iterate = true }) catch return null;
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

    // where each process is in this reading: a pid finds its index in one lookup, not a scan of the list
    var index = std.AutoHashMap(i32, usize).init(a);
    defer index.deinit();
    for (procs[0..count], 0..) |p, i| try index.put(p.pid, i);

    // the app's own process, and every process started from inside the set. state: 0 not yet known, 1 inside, 2 outside.
    // Each chain of parents is walked once: its processes take the answer of the first one already known.
    var state: [max_procs]u8 = @splat(0);
    var chain: [max_procs]usize = undefined;
    for (0..count) |start| {
        var n: usize = 0;
        var cur = start;
        const inside = while (true) {
            if (state[cur] != 0) break state[cur] == 1;
            if (procs[cur].pid == self_pid) {
                state[cur] = 1;
                break true;
            }
            if (n == max_procs) break false; // a chain that never reaches the app: a loop in the parents
            chain[n] = cur;
            n += 1;
            cur = index.get(procs[cur].ppid) orelse break false;
        };
        for (chain[0..n]) |c| state[c] = if (inside) 1 else 2;
    }

    // each process's ticks at the previous reading
    var previous = std.AutoHashMap(i32, u64).init(a);
    defer previous.deinit();
    for (last_pids[0..last_pid_count], last_pid_ticks[0..last_pid_count]) |pid, t| try previous.put(pid, t);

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

    // which tab each process belongs to: a sidecar's own processes, else the app
    const sidecars = plugins.sidecarPids(a) catch &.{};

    var ticks: u64 = 0;
    var rss_pages: u64 = 0;
    var rows: std.ArrayList(Row) = .empty;
    var pid_ticks: [max_procs]u64 = undefined;
    var pid_list: [max_procs]i32 = undefined;
    var members: usize = 0;
    for (procs[0..count]) |p| {
        if (state[index.get(p.pid).?] != 1) continue;
        ticks += p.ticks;
        rss_pages += p.rss_pages;
        // this process's CPU since the previous reading: its ticks minus the ticks it had then (0 when it is new)
        const used: u64 = if (previous.get(p.pid)) |b| (if (p.ticks >= b) p.ticks - b else 0) else 0;
        pid_list[members] = p.pid;
        pid_ticks[members] = p.ticks;
        members += 1;
        try rows.append(a, .{
            .pid = p.pid,
            .ppid = p.ppid,
            .name = "",
            .exe = "",
            .cmd = "",
            .group = "",
            .cpu = share(used, seconds, cores),
            .memBytes = p.rss_pages * std.heap.pageSize(),
        });
    }

    // the busiest come first; only they are kept, and only they are read in detail
    std.mem.sort(Row, rows.items, {}, busier);
    const kept = @min(rows.items.len, detail);
    rows.shrinkRetainingCapacity(kept);
    for (rows.items) |*row| {
        var comm_buf: [64]u8 = undefined;
        const comm_path = std.fmt.allocPrint(a, "/proc/{d}/comm", .{row.pid}) catch "";
        const comm = readProc(comm_path, &comm_buf) orelse "";
        // the name is copied out: `comm` points into a buffer of this iteration
        const name = a.dupe(u8, std.mem.trimEnd(u8, comm, "\n")) catch "?";
        row.name = if (name.len > 0) name else "?";
        row.exe = exePath(a, row.pid);
        row.cmd = commandLine(a, row.pid, 240);
        row.group = groupOf(row.pid, &index, procs[0..count], sidecars, self_pid);
    }

    var cpu: f64 = 0;
    if (have_last and now > last_ms and ticks >= last_ticks) cpu = share(ticks - last_ticks, seconds, cores);
    last_ticks = ticks;
    last_ms = now;
    have_last = true;
    last_pid_count = @min(members, max_procs);
    @memcpy(last_pids[0..last_pid_count], pid_list[0..last_pid_count]);
    @memcpy(last_pid_ticks[0..last_pid_count], pid_ticks[0..last_pid_count]);

    return .{
        .cpu = cpu,
        .memBytes = rss_pages * std.heap.pageSize(),
        .memTotal = memTotalBytes(),
        .processes = members,
        .rows = rows.items,
    };
}

/// The tab a process belongs to: the id of the sidecar it runs under, else "app". Climbs the parents until one of
/// them is a sidecar or the app itself (a bounded number of steps, so a broken chain ends quietly).
fn groupOf(pid: i32, index: *const std.AutoHashMap(i32, usize), procs: []const Proc, sidecars: []const plugins.SidecarPid, self_pid: i32) []const u8 {
    var cur = pid;
    var steps: usize = 0;
    while (steps < 64) : (steps += 1) {
        if (cur == self_pid) return "app";
        for (sidecars) |sc| {
            if (sc.pid == cur) return sc.id;
        }
        const at = index.get(cur) orelse return "app";
        cur = procs[at].ppid;
    }
    return "app";
}

/// The app's CPU and memory, and the busiest of its processes (for the hover on the title bar).
pub fn appStats(_: cmd.Invocation, output: []u8) ![]const u8 {
    var arena = std.heap.ArenaAllocator.init(cmd.gpa);
    defer arena.deinit();
    const a = arena.allocator();
    const s = (try sample(a, max_hover)) orelse return cmd.fail(output, "no /proc");
    std.mem.sort(Row, s.rows, {}, busier);
    const listed = s.rows[0..@min(s.rows.len, max_hover)];
    return cmd.json(output, .{
        .cpu = s.cpu,
        .memBytes = s.memBytes,
        .memTotal = s.memTotal,
        .processes = s.processes,
        .procs = listed,
    });
}

/// Every process of the app, with its parent, its tab, its command line and numbers (the process view builds the
/// tree from the parents).
pub fn appTree(_: cmd.Invocation, output: []u8) ![]const u8 {
    var arena = std.heap.ArenaAllocator.init(cmd.gpa);
    defer arena.deinit();
    const a = arena.allocator();
    const s = (try sample(a, max_listed)) orelse return cmd.fail(output, "no /proc");
    std.mem.sort(Row, s.rows, {}, busier);
    const listed = s.rows[0..@min(s.rows.len, max_listed)];
    return cmd.json(output, .{
        .cpu = s.cpu,
        .memBytes = s.memBytes,
        .memTotal = s.memTotal,
        .processes = s.processes,
        .procs = listed,
    });
}

pub fn busier(_: void, x: Row, y: Row) bool {
    if (x.cpu != y.cpu) return x.cpu > y.cpu;
    return x.memBytes > y.memBytes;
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
