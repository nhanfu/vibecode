const std = @import("std");
const builtin = @import("builtin");

/// A command's request: the JSON payload the caller passes (`null` when there is none).
pub const Request = struct { payload: []const u8 = "null" };
pub const Invocation = struct { request: Request };

/// A command the shell may run by name: `run` writes its JSON result into the output buffer.
pub const Command = struct {
    name: []const u8,
    run: *const fn (Invocation, []u8) anyerror![]const u8,
};

pub var io: std.Io = undefined;
pub var gpa: std.mem.Allocator = undefined;
/// The app's environment, from the process start (set by the entry point before anything runs).
pub var environ: std.process.Environ = .empty;

/// Decodes the request payload into `T`, with strings allocated in `a` (the handler's arena).
pub fn args(comptime T: type, a: std.mem.Allocator, invocation: Invocation) !T {
    return std.json.parseFromSliceLeaky(T, a, invocation.request.payload, .{
        .ignore_unknown_fields = true,
    });
}

/// Writes `value` as the JSON result of a command.
pub fn json(output: []u8, value: anytype) ![]const u8 {
    var writer = std.Io.Writer.fixed(output);
    try std.json.Stringify.value(value, .{}, &writer);
    return writer.buffered();
}

/// `<config>/TINJS Studio`, the folder the Tauri build used: `$STUDIO_USER_DATA`, else `$XDG_CONFIG_HOME` or `~/.config`.
/// On Windows: `%LOCALAPPDATA%\TINJS Studio` (the program's own data, not roamed).
pub fn userData(buffer: []u8) ![]const u8 {
    if (std.c.getenv("STUDIO_USER_DATA")) |raw| return std.mem.span(raw);
    if (builtin.os.tag == .windows) {
        const local = std.mem.span(std.c.getenv("LOCALAPPDATA") orelse return error.NoHome);
        return std.fmt.bufPrint(buffer[0 .. buffer.len / 2], "{s}\\TINJS Studio", .{local});
    }
    const base = if (std.c.getenv("XDG_CONFIG_HOME")) |raw|
        std.mem.span(raw)
    else blk: {
        const home = std.mem.span(std.c.getenv("HOME") orelse return error.NoHome);
        break :blk try std.fmt.bufPrint(buffer[buffer.len / 2 ..], "{s}/.config", .{home});
    };
    return std.fmt.bufPrint(buffer[0 .. buffer.len / 2], "{s}/TINJS Studio", .{base});
}

/// A failure the page should show as-is (the Tauri `Err(message)`): the bridge result carries `__error`,
/// and the renderer's invoke rejects with this message.
pub fn fail(output: []u8, message: []const u8) ![]const u8 {
    return json(output, .{ .__error = message });
}

/// Invalid UTF-8 bytes become U+FFFD, as String::from_utf8_lossy does on the Tauri side.
pub fn lossy(allocator: std.mem.Allocator, bytes: []const u8) ![]u8 {
    var out: std.ArrayList(u8) = .empty;
    errdefer out.deinit(allocator);
    var i: usize = 0;
    while (i < bytes.len) {
        const len = std.unicode.utf8ByteSequenceLength(bytes[i]) catch 0;
        if (len != 0 and i + len <= bytes.len and std.unicode.utf8ValidateSlice(bytes[i .. i + len])) {
            try out.appendSlice(allocator, bytes[i .. i + len]);
            i += len;
        } else {
            try out.appendSlice(allocator, "\xef\xbf\xbd");
            i += 1;
        }
    }
    return out.toOwnedSlice(allocator);
}

pub fn nowMs() u64 {
    const ms = std.Io.Clock.real.now(io).toMilliseconds();
    return if (ms < 0) 0 else @intCast(ms);
}

/// The temp folder the Tauri build used: `$TMPDIR`, else `/tmp`.
pub fn tempDir() []const u8 {
    if (std.c.getenv("TMPDIR")) |raw| return std.mem.span(raw);
    return "/tmp";
}

/// Bounds a helper program (clipboard tools, a browser launcher) so a stuck one cannot freeze the UI.
pub const helper_timeout: std.Io.Timeout = .{ .duration = .{ .raw = std.Io.Duration.fromMilliseconds(2000), .clock = .awake } };
