//! Native plugins: a plugin's library (plugin.json "native") is loaded into the app's process once, and the app
//! calls its functions as the ABI says (plugins/ghostty/src/vibe_plugin.h, and plugins/browser/src/vibe_plugin.h
//! for ABI 2). The app gives each plugin its own table of host values: the window's overlay, running script in
//! the page, and (ABI 2) the plugin's private data folder. A plugin that declares ABI 1 gets only the first
//! three fields; ABI 2 appends `data_dir` and nothing else changes for it.

const std = @import("std");
const cmd = @import("root.zig");
const plugins = @import("plugins.zig");

extern fn zero_native_gtk_app_overlay() ?*anyopaque;
extern fn zero_native_gtk_app_eval(script: [*c]const u8) void;

const Host = extern struct {
    abi: c_int,
    app_overlay: *const fn () callconv(.c) ?*anyopaque,
    app_eval: *const fn ([*c]const u8) callconv(.c) void,
    // ABI 2 (appended): the plugin's private data folder, NUL-terminated and created before the plugin starts.
    data_dir: [*c]const u8,
};

const InitFn = *const fn (*const Host) callconv(.c) c_int;
const OpenFn = *const fn ([*c][*c]u8) callconv(.c) c_int;
const FrameFn = *const fn (f64, f64, f64, f64, c_int) callconv(.c) void;

/// The host functions a native shell provides (native/ui). The page-based app leaves them null and uses the
/// zero-native window's overlay and page instead.
pub const OverlayFn = *const fn () callconv(.c) ?*anyopaque;
pub const EvalFn = *const fn ([*c]const u8) callconv(.c) void;
pub var shell_overlay: ?OverlayFn = null;
pub var shell_eval: ?EvalFn = null;

fn overlayForPlugin() callconv(.c) ?*anyopaque {
    if (shell_overlay) |f| return f();
    return zero_native_gtk_app_overlay();
}

fn evalForPlugin(script: [*c]const u8) callconv(.c) void {
    if (shell_eval) |f| return f(script);
    zero_native_gtk_app_eval(script);
}

const Loaded = struct {
    lib: std.DynLib,
    open: OpenFn,
    frame: FrameFn,
};

/// Loaded plugin libraries by id. A library stays loaded until the app exits.
var loaded: std.StringHashMapUnmanaged(Loaded) = .empty;

/// Loads the plugin's library on first use and runs its init with the host table for the ABI it declares.
fn load(a: std.mem.Allocator, id: []const u8) !*Loaded {
    if (loaded.getPtr(id)) |entry| return entry;
    const path = (try plugins.nativeLibrary(a, id)) orelse return error.NotNative;
    const abi = (try plugins.nativeAbi(a, id)) orelse return error.NotNative;
    const path_z = try a.dupeZ(u8, path);
    var lib = try std.DynLib.open(path_z);
    errdefer lib.close();
    const init = lib.lookup(InitFn, "vibe_plugin_init") orelse return error.MissingSymbol;
    const open_fn = lib.lookup(OpenFn, "vibe_panel_open") orelse return error.MissingSymbol;
    const frame_fn = lib.lookup(FrameFn, "vibe_panel_frame") orelse return error.MissingSymbol;

    // The plugin keeps the pointer, so the table lives on the heap for as long as the app runs.
    const data_dir = try cmd.gpa.dupeZ(u8, try plugins.pluginDataDir(a, id));
    const host = try cmd.gpa.create(Host);
    host.* = .{
        .abi = @intCast(abi),
        .app_overlay = &overlayForPlugin,
        .app_eval = &evalForPlugin,
        .data_dir = data_dir.ptr,
    };
    if (init(host) != 0) return error.InitFailed;

    const key = try cmd.gpa.dupe(u8, id);
    try loaded.put(cmd.gpa, key, .{ .lib = lib, .open = open_fn, .frame = frame_fn });
    return loaded.getPtr(key).?;
}

/// `{ id, command }`: creates the plugin's panel and starts `command` in it (empty: the user's shell).
pub fn open(invocation: cmd.Invocation, output: []u8) ![]const u8 {
    var arena = std.heap.ArenaAllocator.init(cmd.gpa);
    defer arena.deinit();
    const a = arena.allocator();
    const args = try cmd.args(struct { id: []const u8, command: []const []const u8 }, a, invocation);
    const lib = load(a, args.id) catch |err| return cmd.fail(output, @errorName(err));

    const argv = try a.alloc([*c]u8, args.command.len + 1);
    for (args.command, 0..) |part, i| argv[i] = (try a.dupeZ(u8, part)).ptr;
    argv[args.command.len] = null;
    if (lib.open(argv.ptr) != 0) return cmd.fail(output, "the panel could not be created");
    return cmd.json(output, true);
}

/// `{ id, x, y, width, height, visible }`: where the plugin's panel sits in the window (CSS pixels).
pub fn frame(invocation: cmd.Invocation, output: []u8) ![]const u8 {
    var arena = std.heap.ArenaAllocator.init(cmd.gpa);
    defer arena.deinit();
    const a = arena.allocator();
    const args = try cmd.args(struct { id: []const u8, x: f64, y: f64, width: f64, height: f64, visible: bool }, a, invocation);
    const lib = loaded.getPtr(args.id) orelse return cmd.fail(output, "the panel is not open");
    lib.frame(args.x, args.y, args.width, args.height, @intFromBool(args.visible));
    return cmd.json(output, null);
}

/// Opens a plugin's panel from a host that is not the page: the library is loaded on first use, and the panel is
/// created with `command` (empty: the user's shell). Errors are returned, not written to a page.
pub fn openNative(a: std.mem.Allocator, id: []const u8, command: []const []const u8) !void {
    const lib = try load(a, id);
    const argv = try a.alloc([*c]u8, command.len + 1);
    for (command, 0..) |part, i| argv[i] = (try a.dupeZ(u8, part)).ptr;
    argv[command.len] = null;
    if (lib.open(argv.ptr) != 0) return error.PanelFailed;
}

/// Places an opened plugin's panel over the window at (x, y) with the size, in CSS pixels.
pub fn frameNative(id: []const u8, x: f64, y: f64, width: f64, height: f64, visible: bool) void {
    const lib = loaded.getPtr(id) orelse return;
    lib.frame(x, y, width, height, @intFromBool(visible));
}
