//! The child's terminal on POSIX: a pseudo-terminal from forkpty (Linux, macOS). See pty.zig.

const std = @import("std");
const c = @cImport({
    @cInclude("pty.h");
    @cInclude("sys/ioctl.h");
    @cInclude("unistd.h");
    @cInclude("stdlib.h");
    @cInclude("string.h");
    @cInclude("errno.h");
});

var master: c_int = -1;

extern var environ: [*c][*c]u8;

pub fn isOpen() bool {
    return master >= 0;
}

/// The master side: the GTK main loop watches it for output.
pub fn watchFd() c_int {
    return master;
}

/// POSIX reads from the master itself, from the GTK main loop: nothing to notify.
pub fn setNotify(f: ?*const fn () callconv(.c) void) void {
    _ = f;
}

/// Drops every HERDR_* variable: inside a herdr pane they would make herdr refuse to start as a new instance.
fn unsetHerdrEnv() void {
    while (true) {
        var found: ?[]const u8 = null;
        var i: usize = 0;
        while (environ[i] != null) : (i += 1) {
            const entry = std.mem.span(environ[i]);
            if (std.mem.startsWith(u8, entry, "HERDR_")) {
                const eq = std.mem.indexOfScalar(u8, entry, '=') orelse entry.len;
                found = entry[0..eq];
                break;
            }
        }
        const name = found orelse return;
        var buf: [256]u8 = undefined;
        if (name.len >= buf.len) return;
        @memcpy(buf[0..name.len], name);
        buf[name.len] = 0;
        _ = c.unsetenv(&buf);
    }
}

/// Starts `argv` (NULL-terminated) on a new pseudo-terminal of the given size, in the home folder. `herdr_config`
/// is the herdr config the child reads (HERDR_CONFIG_PATH), or null for herdr's own default.
pub fn start(cols: u16, rows: u16, argv: [*c][*c]u8, herdr_config: ?[*:0]const u8) !void {
    var ws: c.struct_winsize = .{ .ws_row = rows, .ws_col = cols, .ws_xpixel = 0, .ws_ypixel = 0 };
    const pid = c.forkpty(&master, null, null, &ws);
    if (pid < 0) return error.PtyFailed;
    if (pid == 0) {
        _ = c.setenv("TERM", "xterm-256color", 1);
        unsetHerdrEnv();
        // after the unset: it drops every HERDR_* variable, this one is the panel's own
        if (herdr_config) |path| _ = c.setenv("HERDR_CONFIG_PATH", path, 1);
        // the program starts in the home folder, as the herdr panel did
        if (c.getenv("HOME")) |home| _ = c.chdir(home);
        _ = c.execvp(argv[0], argv);
        c._exit(127);
    }
}

/// Reads what the child wrote into `buf`. Returns the byte count, 0 when there is nothing yet, -1 when the child
/// has gone (its side of the terminal closed).
pub fn poll(buf: []u8) i64 {
    const n = c.read(master, @ptrCast(buf.ptr), buf.len);
    if (n > 0) return n;
    if (n == 0) return -1;
    const err = std.c._errno().*;
    if (err == c.EAGAIN or err == c.EINTR) return 0;
    return -1;
}

/// Sends bytes to the child. Returns early when the child has gone.
pub fn write(data: []const u8) void {
    if (master < 0) return;
    var off: usize = 0;
    while (off < data.len) {
        const n = c.write(master, @ptrCast(data.ptr + off), data.len - off);
        if (n <= 0) return;
        off += @intCast(n);
    }
}

pub fn resize(cols: u16, rows: u16, px_w: u32, px_h: u32) void {
    if (master < 0) return;
    var ws: c.struct_winsize = .{
        .ws_row = rows,
        .ws_col = cols,
        .ws_xpixel = @truncate(@as(u32, cols) * px_w),
        .ws_ypixel = @truncate(@as(u32, rows) * px_h),
    };
    _ = c.ioctl(master, c.TIOCSWINSZ, &ws);
}
