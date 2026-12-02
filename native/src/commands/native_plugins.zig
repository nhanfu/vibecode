//! Native plugins: a plugin's library (plugin.json "native") is loaded into the app's process once, and the app
//! calls its functions as the ABI says (plugins/ghostty/src/vibe_plugin.h, and plugins/browser/src/vibe_plugin.h
//! for ABI 2). The app gives each plugin its own table of host values: the window's overlay, running script in
//! the page, and (ABI 2) the plugin's private data folder. A plugin that declares ABI 1 gets only the first
//! three fields; ABI 2 appends `data_dir` and nothing else changes for it.

const std = @import("std");
const cmd = @import("root.zig");
const platform = @import("../platform/platform.zig");
const plugins = @import("plugins.zig");
const registry = @import("registry.zig");
const settings = @import("settings.zig");

const Host = extern struct {
    abi: c_int,
    app_overlay: *const fn () callconv(.c) ?*anyopaque,
    app_eval: *const fn ([*c]const u8) callconv(.c) void,
    // ABI 2 (appended): the plugin's private data folder, NUL-terminated and created before the plugin starts.
    data_dir: [*c]const u8,
    // ABI 3 (appended): opens a link in the app's browser panel.
    app_open_url: *const fn ([*c]const u8) callconv(.c) void,
    // ABI 4 (appended): runs an app command by name (the Plugins panel's, e.g. plugin_list) with a JSON payload.
    app_command: *const fn ([*c]const u8, [*c]const u8, [*]u8, usize) callconv(.c) c_long,
};

const InitFn = *const fn (*const Host) callconv(.c) c_int;
const OpenFn = *const fn ([*c][*c]u8) callconv(.c) c_int;
const FrameFn = *const fn (f64, f64, f64, f64, c_int) callconv(.c) void;
/// Optional entry point `vibe_plugin_set_theme(dark)`: the app's theme, 1 for dark. A plugin that does not export it
/// just never hears about the theme. It may be called from any thread, so the plugin hands the work to its own UI thread.
const ThemeFn = *const fn (c_int) callconv(.c) void;

/// The host functions the native shell provides (native/ui): the window's overlay, and script calls (dropped:
/// the shell has no page).
pub const OverlayFn = *const fn () callconv(.c) ?*anyopaque;
pub const EvalFn = *const fn ([*c]const u8) callconv(.c) void;
pub var shell_overlay: ?OverlayFn = null;
pub var shell_eval: ?EvalFn = null;

fn overlayForPlugin() callconv(.c) ?*anyopaque {
    const f = shell_overlay orelse return null;
    return f();
}

fn evalForPlugin(script: [*c]const u8) callconv(.c) void {
    if (shell_eval) |f| f(script);
}

/// The shell's opener for a link (native/ui shows the browser panel with it). Set by the shell before any plugin loads.
pub var shell_open_url: ?*const fn ([*c]const u8) callconv(.c) void = null;

/// The app command `name` with `payload`: its JSON answer is written to `out` and its length returned, or -1 (the
/// reason is in `out` when the command has one). Commands that wait on the network block: a plugin calls them off
/// the GTK thread.
fn commandForPlugin(name: [*c]const u8, payload: [*c]const u8, out: [*]u8, cap: usize) callconv(.c) c_long {
    const command = registry.find(std.mem.span(name)) orelse return -1;
    const invocation = cmd.Invocation{ .request = .{ .payload = std.mem.span(payload) } };
    const answer = command.run(invocation, out[0..cap]) catch return -1;
    if (answer.ptr != out) std.mem.copyForwards(u8, out[0..answer.len], answer);
    return @intCast(answer.len);
}

fn openUrlForPlugin(url: [*c]const u8) callconv(.c) void {
    if (shell_open_url) |f| f(url);
}

/// Calls the loaded plugin `id`'s `vibe_plugin_open_url(url)`: a new tab in the browser panel. Returns the plugin's
/// answer (0 on success), or -1 when the plugin is not loaded or has no such entry point.
pub fn openUrlInPanel(id: []const u8, url: [*:0]const u8) c_int {
    const entry = loaded.getPtr(id) orelse return -1;
    const f = entry.lib.lookup(*const fn ([*c]const u8) callconv(.c) c_int, "vibe_plugin_open_url") orelse return -1;
    return f(url);
}

const Loaded = struct {
    lib: platform.dynlib.Library,
    open: OpenFn,
    frame: FrameFn,
};

/// The theme entry points of the loaded plugins. Only ever appended (by the thread that loads a plugin), and read by
/// whichever thread changes the theme, so the count is published with release/acquire and no lock is needed.
var theme_fns: [32]?ThemeFn = @splat(null);
var theme_count: usize = 0;

/// 1 when the app's theme is dark: every setting but "light" ("system" is shown dark until the shell follows the desktop).
pub fn appDark() c_int {
    return if (std.mem.eql(u8, settings.get().theme, "light")) 0 else 1;
}

/// Tells every loaded plugin that has a theme entry point the new theme.
pub fn setThemeAll(dark: bool) void {
    const n = @atomicLoad(usize, &theme_count, .acquire);
    for (theme_fns[0..n]) |maybe| {
        if (maybe) |f| f(@intFromBool(dark));
    }
}

/// Loaded plugin libraries by id. A library stays loaded until the app exits.
var loaded: std.StringHashMapUnmanaged(Loaded) = .empty;

/// Loads the plugin's library on first use and runs its init with the host table for the ABI it declares.
fn load(a: std.mem.Allocator, id: []const u8) !*Loaded {
    if (loaded.getPtr(id)) |entry| return entry;
    const path = (try plugins.nativeLibrary(a, id)) orelse return error.NotNative;
    const abi = (try plugins.nativeAbi(a, id)) orelse return error.NotNative;
    const path_z = try a.dupeSentinel(u8, path, 0);
    var lib = try platform.dynlib.Library.open(path_z);
    errdefer lib.close();
    const init = lib.lookup(InitFn, "vibe_plugin_init") orelse return error.MissingSymbol;
    const open_fn = lib.lookup(OpenFn, "vibe_panel_open") orelse return error.MissingSymbol;
    const frame_fn = lib.lookup(FrameFn, "vibe_panel_frame") orelse return error.MissingSymbol;

    // The plugin keeps the pointer, so the table lives on the heap for as long as the app runs.
    const data_dir = try cmd.gpa.dupeSentinel(u8, try plugins.pluginDataDir(a, id), 0);
    const host = try cmd.gpa.create(Host);
    host.* = .{
        .abi = @intCast(abi),
        .app_overlay = &overlayForPlugin,
        .app_eval = &evalForPlugin,
        .data_dir = data_dir.ptr,
        .app_open_url = &openUrlForPlugin,
        .app_command = &commandForPlugin,
    };
    if (init(host) != 0) return error.InitFailed;
    // The theme comes before the panel opens, so the panel starts in the app's colours.
    if (lib.lookup(ThemeFn, "vibe_plugin_set_theme")) |theme_fn| {
        const n = @atomicLoad(usize, &theme_count, .monotonic);
        if (n < theme_fns.len) {
            theme_fns[n] = theme_fn;
            @atomicStore(usize, &theme_count, n + 1, .release);
        }
        theme_fn(appDark());
    }

    const key = try cmd.gpa.dupe(u8, id);
    try loaded.put(cmd.gpa, key, .{ .lib = lib, .open = open_fn, .frame = frame_fn });
    return loaded.getPtr(key).?;
}

/// Opens a plugin's panel from a host that is not the page: the library is loaded on first use, and the panel is
/// created with `command` (empty: the user's shell). Errors are returned, not written to a page.
pub fn openNative(a: std.mem.Allocator, id: []const u8, command: []const []const u8) !void {
    const lib = try load(a, id);
    const argv = try a.alloc([*c]u8, command.len + 1);
    for (command, 0..) |part, i| argv[i] = (try a.dupeSentinel(u8, part, 0)).ptr;
    argv[command.len] = null;
    if (lib.open(argv.ptr) != 0) return error.PanelFailed;
}

/// Places an opened plugin's panel over the window at (x, y) with the size, in CSS pixels.
pub fn frameNative(id: []const u8, x: f64, y: f64, width: f64, height: f64, visible: bool) void {
    const lib = loaded.getPtr(id) orelse return;
    lib.frame(x, y, width, height, @intFromBool(visible));
}
