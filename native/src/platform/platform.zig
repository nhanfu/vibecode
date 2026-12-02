//! The operating-system calls the command layer makes, one implementation per system. The command layer (commands/)
//! asks for processes, memory and a few facts by these names; it never reads /proc or calls a platform API itself.
//!
//!   linux.zig        /proc, the process group, the page size
//!   windows.zig      Toolhelp, process handles, GlobalMemoryStatusEx
//!   unsupported.zig  macOS for now: the calls fail with error.Unsupported (see the TODO there)
const std = @import("std");
const builtin = @import("builtin");
const types = @import("types.zig");

/// Starting, reading and stopping child processes (sidecars).
pub const process = @import("process.zig");
/// Loading the libraries of native plugins.
pub const dynlib = @import("dynlib.zig");

pub const Proc = types.Proc;
pub const Detail = types.Detail;
pub const max_processes = types.max_processes;
pub const Error = types.Error;

const impl = switch (builtin.os.tag) {
    .linux => @import("linux.zig"),
    .windows => @import("windows.zig"),
    else => @import("unsupported.zig"),
};

/// The app's own process id.
pub fn selfPid() i32 {
    return impl.selfPid();
}

/// Every process on the system, into `out` (at most `max_processes`): its pid, parent, process group, CPU ticks so
/// far and resident memory. Error.Unavailable when the process table cannot be read.
pub fn listProcesses(io: std.Io, a: std.mem.Allocator, out: *std.ArrayList(Proc)) Error!void {
    return impl.listProcesses(io, a, out);
}

/// The name, program path and command line of process `pid`. The command line is cut to `max_cmd` bytes, its NUL
/// separators shown as spaces. Empty fields when they cannot be read (another user's process).
pub fn processDetail(io: std.Io, a: std.mem.Allocator, pid: i32, max_cmd: usize) Detail {
    return impl.processDetail(io, a, pid, max_cmd);
}

/// Whether a process with this pid is running.
pub fn processAlive(io: std.Io, pid: i32) bool {
    return impl.processAlive(io, pid);
}

/// Opens an http(s) link in the desktop's browser (Linux: xdg-open). Error.Unavailable when the system has no way.
pub fn openUrl(io: std.Io, a: std.mem.Allocator, url: []const u8) Error!void {
    return impl.openUrl(io, a, url);
}

/// Fills `buf` with cryptographically secure random bytes. Linux uses the getrandom syscall: glibc's arc4random
/// (used by the std implementation there) needs glibc 2.36, and the shell is kept runnable on glibc 2.34.
pub fn randomBytes(io: std.Io, buf: []u8) !void {
    if (builtin.os.tag == .linux) {
        var done: usize = 0;
        while (done < buf.len) {
            const rc = std.os.linux.getrandom(buf[done..].ptr, buf.len - done, 0);
            switch (std.os.linux.errno(rc)) {
                .SUCCESS => done += rc,
                .INTR => continue,
                else => return error.RandomUnavailable,
            }
        }
        return;
    }
    try io.randomSecure(buf);
}

/// The machine's total memory in bytes (0 when unknown).
pub fn memTotal(io: std.Io) u64 {
    return impl.memTotal(io);
}

/// CPU ticks a second, as the Proc.ticks counts them (per core).
pub fn ticksPerSecond() u64 {
    return impl.ticks_per_second;
}

/// The size of a memory page in bytes.
pub fn pageSize() u64 {
    return impl.pageSize();
}

test "the process list has the app itself, with its name and program" {
    const io = std.testing.io;
    var arena = std.heap.ArenaAllocator.init(std.testing.allocator);
    defer arena.deinit();
    const a = arena.allocator();
    var list: std.ArrayList(Proc) = .empty;
    listProcesses(io, a, &list) catch return error.SkipZigTest; // no process table on this system
    const self = selfPid();
    var found = false;
    for (list.items) |p| {
        if (p.pid != self) continue;
        found = true;
        const info = processDetail(io, a, p.pid, 240);
        try std.testing.expect(info.name.len > 0);
        try std.testing.expect(info.exe.len > 0);
    }
    try std.testing.expect(found);
    try std.testing.expect(memTotal(io) > 0);
}
