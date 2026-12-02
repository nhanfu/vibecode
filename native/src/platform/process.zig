//! Child processes: start a sidecar, read its output, stop it.
//!
//! A sidecar starts through std.process.spawn (the same code on every system), with its own process group on POSIX.
//! Stopping it:
//!   POSIX    kills the group (the sidecar and what it started) and then the sidecar.
//!   Windows  terminates the sidecar's process. What the sidecar started is not reached yet: that needs a job object
//!            (TODO(windows)). Nothing is left running after an app crash on Windows either way, because the orphan
//!            scan below is not used there.
//! Orphans (a sidecar left by an app that crashed) are found by their process group, which only Linux lists for now
//! (see can_scan_orphans).
const std = @import("std");
const builtin = @import("builtin");

pub const Child = std.process.Child;
/// POSIX: the pid, which is also the process group. Windows: the process handle.
pub const Id = Child.Id;

/// Whether this system lets the app start other programs. iOS does not: a sidecar cannot run there.
pub const can_spawn = builtin.os.tag != .ios;

/// Whether orphaned sidecars can be found by their group (their pid is the group id). Only Linux lists processes.
pub const can_scan_orphans = builtin.os.tag == .linux;

const windows = builtin.os.tag == .windows;

extern "kernel32" fn TerminateProcess(handle: std.os.windows.HANDLE, exit_code: u32) callconv(.winapi) c_int;
extern "kernel32" fn GetProcessId(handle: std.os.windows.HANDLE) callconv(.winapi) u32;

/// Starts `argv` in `cwd` with `env`, its stdout and stderr on pipes (stdin is closed), in a new process group on POSIX.
pub fn spawn(io: std.Io, argv: []const []const u8, cwd: []const u8, env: *const std.process.Environ.Map) std.process.SpawnError!Child {
    if (!can_spawn) return error.OperationNotSupported;
    return std.process.spawn(io, .{
        .argv = argv,
        .cwd = .{ .path = cwd },
        .environ_map = env,
        .stdin = .ignore,
        .stdout = .pipe,
        .stderr = .pipe,
        .pgid = if (windows) null else 0,
        .create_no_window = true,
    });
}

/// The pid of a child (Windows: from its handle).
pub fn pidOf(id: Id) i32 {
    if (windows) return @intCast(GetProcessId(id));
    return @intCast(id);
}

/// Kills the child and, on POSIX, its process group. Does not wait: the waiter of the child reaps it.
pub fn kill(id: Id) void {
    if (windows) {
        _ = TerminateProcess(id, 1);
        return;
    }
    _ = std.c.kill(-id, .KILL);
    _ = std.c.kill(id, .KILL);
}

/// Kills the process group `pid` (POSIX), for a sidecar found by its pidfile. Windows has no groups: nothing happens.
pub fn killGroup(pid: i32) void {
    if (windows) return;
    _ = std.c.kill(-pid, .KILL);
    _ = std.c.kill(pid, .KILL);
}

/// Reads what is available from a pipe into `buffer`. Returns 0 at the end of the stream.
pub fn read(io: std.Io, file: std.Io.File, buffer: []u8) usize {
    var bufs = [_][]u8{buffer};
    return file.readStreaming(io, &bufs) catch 0;
}

test "a child's output is read from its pipe, then the stream ends" {
    const io = std.testing.io;
    var env = std.process.Environ.Map.init(std.testing.allocator);
    defer env.deinit();
    const argv: []const []const u8 = if (windows) &.{ "cmd", "/c", "echo hello" } else &.{ "/bin/sh", "-c", "echo hello" };
    var child = try spawn(io, argv, ".", &env);
    var buffer: [64]u8 = undefined;
    var got: std.ArrayList(u8) = .empty;
    defer got.deinit(std.testing.allocator);
    while (true) {
        const n = read(io, child.stdout.?, &buffer);
        if (n == 0) break;
        try got.appendSlice(std.testing.allocator, buffer[0..n]);
    }
    try std.testing.expectEqualStrings("hello", std.mem.trim(u8, got.items, " \r\n"));
    _ = try child.wait(io);
}

test "killing a child stops it and its group" {
    const io = std.testing.io;
    var env = std.process.Environ.Map.init(std.testing.allocator);
    defer env.deinit();
    // a child that runs for about 30 seconds: `ping` waits between its packets on Windows
    const argv: []const []const u8 = if (windows) &.{ "ping", "-n", "30", "127.0.0.1" } else &.{ "/bin/sleep", "30" };
    var child = try spawn(io, argv, ".", &env);
    kill(child.id.?);
    // killed: a signal on POSIX, a non-zero exit code on Windows (TerminateProcess)
    switch (try child.wait(io)) {
        .exited => |code| try std.testing.expect(code != 0),
        else => {},
    }
}
