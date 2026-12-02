//! C entry points for the native UI (`native/ui`). The UI calls the Zig command layer in-process: no webview and
//! no JSON. Only the calls the native shell needs are exported here; the rest of the commands move as their
//! screens do.

const std = @import("std");
const cmd = @import("commands/root.zig");
const appcmds = @import("commands/appcmds.zig");
const plugins = @import("commands/plugins.zig");
const settings = @import("commands/settings.zig");
const registry = @import("commands/registry.zig");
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

/// The app's environment, as the process started with it. The entry point calls this first.
pub fn setEnviron(environ: std.process.Environ) void {
    cmd.environ = environ;
}

/// `vibe-ui --install-plugins`: installs the registry's plugins without a window. Returns the exit code (0 when all
/// installed, 1 when one failed).
pub fn installPluginsCli() u8 {
    vibe_ui_init();
    const failed = plugins.installFromRegistry(cmd.gpa) catch {
        std.debug.print("install: could not install the plugins\n", .{});
        return 1;
    };
    return if (failed == 0) 0 else 1;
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
    const s = (appcmds.sample(a, cap) catch return -1) orelse return -1;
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

/// How many plugins the shell lists as panels (enabled, with a panel, available).
export fn vibe_plugin_panel_count() c_int {
    vibe_ui_init();
    var arena = std.heap.ArenaAllocator.init(cmd.gpa);
    defer arena.deinit();
    const list = plugins.panelPlugins(arena.allocator()) catch return -1;
    return @intCast(list.len);
}

/// The id, panel title and icon name (lucide names: code, database, globe, folder, bot, terminal, puzzle) of the
/// panel at `index`. `kind` is 1 for a native panel (drawn by its library), 2 for a
/// page (its sidecar's web page). Returns 0, or -1 when out of range.
export fn vibe_plugin_panel_info(index: usize, id: [*]u8, id_cap: usize, title: [*]u8, title_cap: usize, icon: [*]u8, icon_cap: usize, kind: *c_int) c_int {
    vibe_ui_init();
    var arena = std.heap.ArenaAllocator.init(cmd.gpa);
    defer arena.deinit();
    const list = plugins.panelPlugins(arena.allocator()) catch return -1;
    if (index >= list.len) return -1;
    const p = list[index];
    const shown = if (p.manifest.panel) |panel| panel.title else p.manifest.name;
    copyTo(id[0..id_cap], p.manifest.id);
    copyTo(title[0..title_cap], shown);
    copyTo(icon[0..icon_cap], if (p.manifest.panel) |panel| panel.icon else "");
    kind.* = if (p.manifest.native != null) 1 else if (p.manifest.sidecar != null) 2 else 0;
    return 0;
}

/// Starts the page of plugin `id` (its sidecar, if needed) and writes its address to `out`. Returns 0 with the
/// address, or -1 with the reason in `out`. Blocks while the sidecar starts: call it off the UI thread.
export fn vibe_plugin_page_url(id: [*:0]const u8, dark: c_int, out: [*]u8, cap: usize) c_int {
    vibe_ui_init();
    var arena = std.heap.ArenaAllocator.init(cmd.gpa);
    defer arena.deinit();
    const a = arena.allocator();
    const result = plugins.pageUrl(a, std.mem.span(id), dark != 0);
    if (result.url) |url| {
        copyTo(out[0..cap], url);
        return 0;
    }
    copyTo(out[0..cap], result.message);
    return -1;
}

/// Stops the sidecars the app started (the app is closing).
export fn vibe_plugin_stop_all() void {
    plugins.stopAll();
}

/// Stops sidecars a previous run left behind. Call once, before the panels are listed.
export fn vibe_plugin_warm_up() void {
    vibe_ui_init();
    plugins.warmUp();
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

/// Sets the shell's function that opens a link in the browser panel (a plugin's link, a terminal's click on a URL).
export fn vibe_ui_set_url_opener(f: ?*const fn ([*c]const u8) callconv(.c) void) void {
    native_plugins.shell_open_url = f;
}

/// Opens `url` in the panel of the native plugin `id` (its `vibe_plugin_open_url`). Returns 0 on success, -1 otherwise.
export fn vibe_plugin_open_url(id: [*:0]const u8, url: [*:0]const u8) c_int {
    return native_plugins.openUrlInPanel(std.mem.span(id), url);
}

/// 1 when the app's theme is dark (the setting "light" is the only light one; "system" is shown dark until the
/// shell follows the desktop's theme).
export fn vibe_app_prefers_dark() c_int {
    vibe_ui_init();
    return native_plugins.appDark();
}

/// Runs the command `name` (commands/registry.zig) with the JSON `payload` and writes its JSON answer to `out`.
/// Returns the answer's length, or -1 when there is no such command or it failed (the reason is written to `out`).
/// Commands that wait on a network or a sidecar block: the shell runs them on its worker thread.
export fn vibe_cmd(name: [*:0]const u8, payload: [*:0]const u8, out: [*]u8, cap: usize) c_long {
    vibe_ui_init();
    const command = registry.find(std.mem.span(name)) orelse {
        copyTo(out[0..cap], "{\"__error\":\"no such command\"}");
        return -1;
    };
    const invocation = cmd.Invocation{ .request = .{ .payload = std.mem.span(payload) } };
    const answer = command.run(invocation, out[0..cap]) catch |err| {
        var buf: [96]u8 = undefined;
        const text = std.fmt.bufPrint(&buf, "{{\"__error\":\"{s}\"}}", .{@errorName(err)}) catch "{}";
        copyTo(out[0..cap], text);
        return -1;
    };
    if (answer.ptr != out) std.mem.copyForwards(u8, out[0..answer.len], answer);
    return @intCast(answer.len);
}
