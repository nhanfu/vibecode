//! Small app-level commands: settings, opening a link in the desktop's browser, relaunching the app.

const std = @import("std");
const builtin = @import("builtin");
const cmd = @import("root.zig");
const settings = @import("settings.zig");
const native_plugins = @import("native_plugins.zig");
const platform = @import("../platform/platform.zig");

// ---------------- settings ----------------

pub fn appSettings(_: cmd.Invocation, output: []u8) ![]const u8 {
    return cmd.json(output, settings.get());
}

const allowed_settings = [_][]const u8{ "theme", "dropOpacity", "dropHeight", "hideOnBlur", "seeThrough", "barOpacity", "panelOrder", "pinnedPanels" };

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
        platform.openUrl(cmd.io, cmd.gpa, args.url) catch |err| return cmd.fail(output, @errorName(err));
    }
    return cmd.json(output, null);
}

pub fn appRelaunch(_: cmd.Invocation, output: []u8) ![]const u8 {
    var arena = std.heap.ArenaAllocator.init(cmd.gpa);
    defer arena.deinit();
    const a = arena.allocator();
    const exe = std.process.executablePathAlloc(cmd.io, a) catch |err| return cmd.fail(output, @errorName(err));
    // POSIX: a shell waits a second, so the old window is gone before the new one starts; Windows starts it directly
    const argv: []const []const u8 = if (builtin.os.tag == .windows) &.{exe} else &.{ "/bin/sh", "-c", "sleep 1; exec \"$0\"", exe };
    _ = std.process.spawn(cmd.io, .{ .argv = argv }) catch |err| return cmd.fail(output, @errorName(err));
    std.process.exit(0);
}

// ---------------- resource use ----------------

const plugins = @import("plugins.zig");

/// One process: its parent, its CPU ticks so far, and its resident memory.
const Proc = platform.Proc;
/// The process view lists at most this many processes (the busiest first); the meter's list is shorter.
const max_listed = 200;
const max_hover = 30;
/// The command line kept per process, in bytes.
const max_cmd = 240;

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
var last_pids: [platform.max_processes]i32 = undefined;
var last_pid_ticks: [platform.max_processes]u64 = undefined;
var last_pid_count: usize = 0;

/// The app's processes now: the app itself, and every process started from inside that set (its web view, its
/// plugins), each with its share of the machine's CPU since the previous reading. Null when the process table
/// cannot be read on this system. Only the `detail` busiest processes get their name, program, command line and group
/// read; the others are left out of `rows`, but still count in `processes`.
pub fn sample(a: std.mem.Allocator, detail: usize) !?Sample {
    const self_pid = platform.selfPid();
    var list: std.ArrayList(Proc) = .empty;
    platform.listProcesses(cmd.io, a, &list) catch return null;
    const procs = list.items;
    const count = procs.len;

    // where each process is in this reading: a pid finds its index in one lookup, not a scan of the list
    var index = std.AutoHashMap(i32, usize).init(a);
    defer index.deinit();
    for (procs, 0..) |p, i| try index.put(p.pid, i);

    // the app's own process, and every process started from inside the set. state: 0 not yet known, 1 inside, 2 outside.
    // Each chain of parents is walked once: its processes take the answer of the first one already known.
    var state: [platform.max_processes]u8 = @splat(0);
    var chain: [platform.max_processes]usize = undefined;
    for (0..count) |start| {
        var n: usize = 0;
        var cur = start;
        const inside = while (true) {
            if (state[cur] != 0) break state[cur] == 1;
            if (procs[cur].pid == self_pid) {
                state[cur] = 1;
                break true;
            }
            if (n == platform.max_processes) break false; // a chain that never reaches the app: a loop in the parents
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
    const hz: f64 = @floatFromInt(platform.ticksPerSecond());
    // a share of the whole machine is ticks / (seconds * cores), ticks being 1/hz of a second per core
    const share = struct {
        fn of(ticks_used: u64, secs: f64, n_cores: f64, ticks_hz: f64) f64 {
            if (secs <= 0) return 0;
            return std.math.clamp(@as(f64, @floatFromInt(ticks_used)) / ticks_hz / (secs * n_cores) * 100.0, 0.0, 100.0);
        }
    }.of;

    // which tab each process belongs to: a sidecar's own processes, else the app
    const sidecars = plugins.sidecarPids(a) catch &.{};

    var ticks: u64 = 0;
    var rss_bytes: u64 = 0;
    var rows: std.ArrayList(Row) = .empty;
    var pid_ticks: [platform.max_processes]u64 = undefined;
    var pid_list: [platform.max_processes]i32 = undefined;
    var members: usize = 0;
    for (procs) |p| {
        if (state[index.get(p.pid).?] != 1) continue;
        ticks += p.ticks;
        rss_bytes += p.rss_bytes;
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
            .cpu = share(used, seconds, cores, hz),
            .memBytes = p.rss_bytes,
        });
    }

    // the busiest come first; only they are kept, and only they are read in detail
    std.mem.sort(Row, rows.items, {}, busier);
    const kept = @min(rows.items.len, detail);
    rows.shrinkRetainingCapacity(kept);
    for (rows.items) |*row| {
        const info = platform.processDetail(cmd.io, a, row.pid, max_cmd);
        row.name = if (info.name.len > 0) info.name else "?";
        row.exe = info.exe;
        row.cmd = info.cmdline;
        row.group = groupOf(row.pid, &index, procs, sidecars, self_pid);
    }

    var cpu: f64 = 0;
    if (have_last and now > last_ms and ticks >= last_ticks) cpu = share(ticks - last_ticks, seconds, cores, hz);
    last_ticks = ticks;
    last_ms = now;
    have_last = true;
    last_pid_count = members;
    @memcpy(last_pids[0..last_pid_count], pid_list[0..last_pid_count]);
    @memcpy(last_pid_ticks[0..last_pid_count], pid_ticks[0..last_pid_count]);

    return .{
        .cpu = cpu,
        .memBytes = rss_bytes,
        .memTotal = platform.memTotal(cmd.io),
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
    const s = (try sample(a, max_hover)) orelse return cmd.fail(output, "the process list is not available on this system");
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
    const s = (try sample(a, max_listed)) orelse return cmd.fail(output, "the process list is not available on this system");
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
