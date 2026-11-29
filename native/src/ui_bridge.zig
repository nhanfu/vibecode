//! C entry points for the native UI (`native/ui`). The UI calls the Zig command layer in-process: no webview and
//! no JSON. Only the calls the native shell needs are exported here; the rest of the commands move as their
//! screens do.

const std = @import("std");
const cmd = @import("commands/root.zig");
const appcmds = @import("commands/appcmds.zig");
const plugins = @import("commands/plugins.zig");
const native_plugins = @import("commands/native_plugins.zig");

/// One process as C sees it. Strings are copied into fixed buffers, NUL-terminated and cut to fit.
pub const CProc = extern struct {
    pid: i32,
    ppid: i32,
    cpu: f64,
    mem_bytes: u64,
    name: [96]u8,
    group: [48]u8,
    exe: [512]u8,
};

/// Totals for the whole app, and how many rows were written to the buffer.
pub const CTotals = extern struct {
    cpu: f64,
    mem_bytes: u64,
    mem_total: u64,
    processes: u64,
    count: u64,
};

var ready = false;
var threaded: std.Io.Threaded = undefined;

/// Sets up the I/O and allocator the command layer uses. Safe to call more than once.
export fn vibe_ui_init() void {
    if (ready) return;
    ready = true;
    threaded = std.Io.Threaded.init(std.heap.c_allocator, .{});
    cmd.io = threaded.io();
    cmd.gpa = std.heap.c_allocator;
}

fn copyTo(dst: []u8, src: []const u8) void {
    const n = @min(src.len, dst.len - 1);
    @memcpy(dst[0..n], src[0..n]);
    dst[n] = 0;
}

/// Fills `procs` (up to `cap` rows, busiest first) and `totals`. Returns 0 on success, -1 when /proc cannot be read.
export fn vibe_app_snapshot(procs: [*]CProc, cap: usize, totals: *CTotals) c_int {
    vibe_ui_init();
    var arena = std.heap.ArenaAllocator.init(cmd.gpa);
    defer arena.deinit();
    const a = arena.allocator();
    const s = (appcmds.sample(a) catch return -1) orelse return -1;
    std.mem.sort(appcmds.Row, s.rows, {}, appcmds.busier);
    const n = @min(s.rows.len, cap);
    for (s.rows[0..n], 0..) |row, i| {
        const out = &procs[i];
        out.pid = row.pid;
        out.ppid = row.ppid;
        out.cpu = row.cpu;
        out.mem_bytes = row.memBytes;
        copyTo(&out.name, row.name);
        copyTo(&out.group, row.group);
        copyTo(&out.exe, row.exe);
    }
    totals.* = .{
        .cpu = s.cpu,
        .mem_bytes = s.memBytes,
        .mem_total = s.memTotal,
        .processes = s.processes,
        .count = n,
    };
    return 0;
}

/// The host functions the shell gives plugins (see native_plugins.zig). Call before opening any panel.
export fn vibe_ui_set_host(overlay: ?native_plugins.OverlayFn, eval: ?native_plugins.EvalFn) void {
    native_plugins.shell_overlay = overlay;
    native_plugins.shell_eval = eval;
}

/// How many discovered plugins bring a native library.
export fn vibe_plugin_native_count() c_int {
    vibe_ui_init();
    var arena = std.heap.ArenaAllocator.init(cmd.gpa);
    defer arena.deinit();
    const list = plugins.nativePlugins(arena.allocator()) catch return -1;
    return @intCast(list.len);
}

/// The id and panel title of the native plugin at `index` (copied into the buffers). Returns 0, or -1 when out of range.
export fn vibe_plugin_native_info(index: usize, id: [*]u8, id_cap: usize, title: [*]u8, title_cap: usize) c_int {
    vibe_ui_init();
    var arena = std.heap.ArenaAllocator.init(cmd.gpa);
    defer arena.deinit();
    const list = plugins.nativePlugins(arena.allocator()) catch return -1;
    if (index >= list.len) return -1;
    const p = list[index];
    const shown = if (p.manifest.panel) |panel| panel.title else p.manifest.name;
    copyTo(id[0..id_cap], p.manifest.id);
    copyTo(title[0..title_cap], shown);
    return 0;
}

/// Creates the panel of the native plugin `id` (hidden until framed). Returns 0 on success, -1 otherwise.
export fn vibe_plugin_native_open(id: [*:0]const u8) c_int {
    vibe_ui_init();
    var arena = std.heap.ArenaAllocator.init(cmd.gpa);
    defer arena.deinit();
    const a = arena.allocator();
    const name = std.mem.span(id);
    const list = plugins.nativePlugins(a) catch return -1;
    for (list) |p| {
        if (!std.mem.eql(u8, p.manifest.id, name)) continue;
        const spec = p.manifest.native orelse return -1;
        native_plugins.openNative(a, name, spec.command) catch return -1;
        return 0;
    }
    return -1;
}

/// Places the open panel of plugin `id` over the window at (x, y), in CSS pixels; hidden when `visible` is 0.
export fn vibe_plugin_native_frame(id: [*:0]const u8, x: f64, y: f64, width: f64, height: f64, visible: c_int) void {
    native_plugins.frameNative(std.mem.span(id), x, y, width, height, visible != 0);
}
