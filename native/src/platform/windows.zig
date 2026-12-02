//! Windows: the process table from Toolhelp; each process's CPU time and memory from its handle; the machine's memory
//! from GlobalMemoryStatusEx. A process another user runs cannot be opened: it is listed with its name when that can be
//! read, and its numbers are 0. The command line is not read yet (it needs the process's memory: TODO).
const std = @import("std");
const types = @import("types.zig");
const unsupported = @import("unsupported.zig");

const Proc = types.Proc;
const Detail = types.Detail;

/// CPU time on Windows is counted in units of 100 ns.
pub const ticks_per_second: u64 = 10_000_000;

pub const pageSize = unsupported.pageSize;
pub const openUrl = unsupported.openUrl;

const Handle = *anyopaque;
const TH32CS_SNAPPROCESS: u32 = 0x2;
const PROCESS_QUERY_LIMITED_INFORMATION: u32 = 0x1000;
const STILL_ACTIVE: u32 = 259;

const ProcessEntry = extern struct {
    dwSize: u32,
    cntUsage: u32,
    th32ProcessID: u32,
    th32DefaultHeapID: usize,
    th32ModuleID: u32,
    cntThreads: u32,
    th32ParentProcessID: u32,
    pcPriClassBase: i32,
    dwFlags: u32,
    szExeFile: [260]u16,
};

const FileTime = extern struct { low: u32, high: u32 };

const ProcessMemoryCounters = extern struct {
    cb: u32,
    PageFaultCount: u32,
    PeakWorkingSetSize: usize,
    WorkingSetSize: usize,
    QuotaPeakPagedPoolUsage: usize,
    QuotaPagedPoolUsage: usize,
    QuotaPeakNonPagedPoolUsage: usize,
    QuotaNonPagedPoolUsage: usize,
    PagefileUsage: usize,
    PeakPagefileUsage: usize,
};

const MemoryStatusEx = extern struct {
    dwLength: u32,
    dwMemoryLoad: u32,
    ullTotalPhys: u64,
    ullAvailPhys: u64,
    ullTotalPageFile: u64,
    ullAvailPageFile: u64,
    ullTotalVirtual: u64,
    ullAvailVirtual: u64,
    ullAvailExtendedVirtual: u64,
};

extern "kernel32" fn CreateToolhelp32Snapshot(flags: u32, pid: u32) callconv(.winapi) ?Handle;
extern "kernel32" fn Process32FirstW(snapshot: Handle, entry: *ProcessEntry) callconv(.winapi) i32;
extern "kernel32" fn Process32NextW(snapshot: Handle, entry: *ProcessEntry) callconv(.winapi) i32;
extern "kernel32" fn CloseHandle(handle: Handle) callconv(.winapi) i32;
extern "kernel32" fn OpenProcess(access: u32, inherit: i32, pid: u32) callconv(.winapi) ?Handle;
extern "kernel32" fn GetProcessTimes(handle: Handle, created: *FileTime, exited: *FileTime, kernel: *FileTime, user: *FileTime) callconv(.winapi) i32;
extern "kernel32" fn K32GetProcessMemoryInfo(handle: Handle, counters: *ProcessMemoryCounters, cb: u32) callconv(.winapi) i32;
extern "kernel32" fn QueryFullProcessImageNameW(handle: Handle, flags: u32, name: [*]u16, size: *u32) callconv(.winapi) i32;
extern "kernel32" fn GetExitCodeProcess(handle: Handle, code: *u32) callconv(.winapi) i32;
extern "kernel32" fn GlobalMemoryStatusEx(status: *MemoryStatusEx) callconv(.winapi) i32;
extern "kernel32" fn GetCurrentProcessId() callconv(.winapi) u32;

/// INVALID_HANDLE_VALUE: the value -1 that Toolhelp returns on failure.
fn isInvalid(handle: ?Handle) bool {
    const h = handle orelse return true;
    return @intFromPtr(h) == std.math.maxInt(usize);
}

fn fileTimeTo100ns(t: FileTime) u64 {
    return (@as(u64, t.high) << 32) | t.low;
}

pub fn selfPid() i32 {
    return @intCast(GetCurrentProcessId());
}

pub fn listProcesses(io: std.Io, a: std.mem.Allocator, out: *std.ArrayList(Proc)) types.Error!void {
    _ = io;
    const snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (isInvalid(snapshot)) return error.Unavailable;
    defer _ = CloseHandle(snapshot.?);
    var entry = std.mem.zeroes(ProcessEntry);
    entry.dwSize = @sizeOf(ProcessEntry);
    if (Process32FirstW(snapshot.?, &entry) == 0) return error.Unavailable;
    while (true) {
        if (out.items.len == types.max_processes) break;
        const numbers = numbersOf(entry.th32ProcessID);
        try out.append(a, .{
            .pid = @intCast(entry.th32ProcessID),
            .ppid = @intCast(entry.th32ParentProcessID),
            .pgid = 0, // Windows has no process groups: nothing is found as an orphan by group
            .ticks = numbers.ticks,
            .rss_bytes = numbers.rss,
        });
        if (Process32NextW(snapshot.?, &entry) == 0) break;
    }
}

/// CPU time (kernel and user, in 100 ns units) and the working set of a process; zeros when it cannot be opened.
fn numbersOf(pid: u32) struct { ticks: u64, rss: u64 } {
    const handle = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, 0, pid) orelse return .{ .ticks = 0, .rss = 0 };
    defer _ = CloseHandle(handle);
    var created: FileTime = undefined;
    var exited: FileTime = undefined;
    var kernel: FileTime = undefined;
    var user: FileTime = undefined;
    var ticks: u64 = 0;
    if (GetProcessTimes(handle, &created, &exited, &kernel, &user) != 0) {
        ticks = fileTimeTo100ns(kernel) + fileTimeTo100ns(user);
    }
    var counters = std.mem.zeroes(ProcessMemoryCounters);
    counters.cb = @sizeOf(ProcessMemoryCounters);
    var rss: u64 = 0;
    if (K32GetProcessMemoryInfo(handle, &counters, counters.cb) != 0) rss = counters.WorkingSetSize;
    return .{ .ticks = ticks, .rss = rss };
}

pub fn processDetail(io: std.Io, a: std.mem.Allocator, pid: i32, max_cmd: usize) Detail {
    _ = io;
    _ = max_cmd;
    const handle = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, 0, @intCast(pid)) orelse return .{};
    defer _ = CloseHandle(handle);
    var wide: [1024]u16 = undefined;
    var size: u32 = wide.len;
    if (QueryFullProcessImageNameW(handle, 0, &wide, &size) == 0) return .{};
    const exe = std.unicode.utf16LeToUtf8Alloc(a, wide[0..size]) catch return .{};
    // the file name after the last backslash
    const name_start = if (std.mem.lastIndexOfScalar(u8, exe, '\\')) |i| i + 1 else 0;
    return .{ .name = exe[name_start..], .exe = exe, .cmdline = "" };
}

pub fn processAlive(io: std.Io, pid: i32) bool {
    _ = io;
    const handle = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, 0, @intCast(pid)) orelse return false;
    defer _ = CloseHandle(handle);
    var code: u32 = 0;
    if (GetExitCodeProcess(handle, &code) == 0) return false;
    return code == STILL_ACTIVE;
}

pub fn memTotal(io: std.Io) u64 {
    _ = io;
    var status = std.mem.zeroes(MemoryStatusEx);
    status.dwLength = @sizeOf(MemoryStatusEx);
    if (GlobalMemoryStatusEx(&status) == 0) return 0;
    return status.ullTotalPhys;
}
