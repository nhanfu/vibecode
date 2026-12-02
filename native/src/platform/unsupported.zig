//! Systems without an implementation yet (macOS, Windows). Nothing here is faked: the process calls report
//! error.Unavailable, the numbers are 0, and the callers say so.
//!
//! TODO(macos): libproc (proc_listallpids, proc_pidinfo PROC_PIDTASKINFO, proc_pidpath), sysctl hw.memsize,
//!              getpid. ticks are nanoseconds there: ticks_per_second = 1_000_000_000.
//! TODO(windows): CreateToolhelp32Snapshot + GetProcessMemoryInfo, GlobalMemoryStatusEx, GetCurrentProcessId.
const std = @import("std");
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

pub fn openUrl(_: std.Io, _: std.mem.Allocator, _: []const u8) types.Error!void {
    return error.Unavailable;
}

pub fn memTotal(_: std.Io) u64 {
    return 0;
}
