//! macOS and Windows, until their process table is written. Nothing here is faked: the process listing reports
//! error.Unavailable and its numbers are 0, and the callers say so. Opening a link does work (see openUrl).
//!
//! TODO(macos): libproc (proc_listallpids, proc_pidinfo PROC_PIDTASKINFO, proc_pidpath), sysctl hw.memsize,
//!              getpid. ticks are nanoseconds there: ticks_per_second = 1_000_000_000.
//! TODO(windows): CreateToolhelp32Snapshot + GetProcessMemoryInfo, GlobalMemoryStatusEx, GetCurrentProcessId.
const std = @import("std");
const builtin = @import("builtin");
const types = @import("types.zig");

const Proc = types.Proc;
const Detail = types.Detail;

pub const ticks_per_second: u64 = 1;

pub fn selfPid() i32 {
    return 0;
}

pub fn pageSize() u64 {
    return std.heap.pageSize();
}

pub fn listProcesses(_: std.Io, _: std.mem.Allocator, _: *std.ArrayList(Proc)) types.Error!void {
    return error.Unavailable;
}

pub fn processDetail(_: std.Io, _: std.mem.Allocator, _: i32, _: usize) Detail {
    return .{};
}

pub fn processAlive(_: std.Io, _: i32) bool {
    return false;
}

/// Opens a link in the default browser: `open` on macOS, the file-protocol handler on Windows.
pub fn openUrl(io: std.Io, a: std.mem.Allocator, url: []const u8) types.Error!void {
    const argv: []const []const u8 = switch (builtin.os.tag) {
        .macos => &.{ "open", url },
        .windows => &.{ "rundll32", "url.dll,FileProtocolHandler", url },
        else => return error.Unavailable,
    };
    const timeout: std.Io.Timeout = .{ .duration = .{ .raw = std.Io.Duration.fromMilliseconds(2000), .clock = .awake } };
    const result = std.process.run(a, io, .{ .argv = argv, .timeout = timeout }) catch return error.Unavailable;
    a.free(result.stdout);
    a.free(result.stderr);
}

pub fn memTotal(_: std.Io) u64 {
    return 0;
}
