//! The child's terminal on Windows: a pseudo-console (ConPTY, Windows 10 1809 and later). The child runs in a console
//! whose input and output are pipes. A reader thread moves the console's output into a ring buffer and calls the
//! notify function (the panel posts a message to its window); the UI thread takes the bytes with poll(). See pty.zig.

const std = @import("std");

const HANDLE = std.os.windows.HANDLE;
const BOOL = i32;
const HPCON = *anyopaque;
const COORD = extern struct { X: i16, Y: i16 };

const PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE: usize = 0x00020016;
const EXTENDED_STARTUPINFO_PRESENT: u32 = 0x00080000;
const CREATE_UNICODE_ENVIRONMENT: u32 = 0x00000400;

const StartupInfoW = extern struct {
    cb: u32 = 0,
    lpReserved: ?*anyopaque = null,
    lpDesktop: ?*anyopaque = null,
    lpTitle: ?*anyopaque = null,
    dwX: u32 = 0,
    dwY: u32 = 0,
    dwXSize: u32 = 0,
    dwYSize: u32 = 0,
    dwXCountChars: u32 = 0,
    dwYCountChars: u32 = 0,
    dwFillAttribute: u32 = 0,
    dwFlags: u32 = 0,
    wShowWindow: u16 = 0,
    cbReserved2: u16 = 0,
    lpReserved2: ?*anyopaque = null,
    hStdInput: ?HANDLE = null,
    hStdOutput: ?HANDLE = null,
    hStdError: ?HANDLE = null,
};

const StartupInfoExW = extern struct {
    StartupInfo: StartupInfoW,
    lpAttributeList: ?*anyopaque,
};

const ProcessInformation = extern struct {
    hProcess: HANDLE,
    hThread: HANDLE,
    dwProcessId: u32,
    dwThreadId: u32,
};

extern "kernel32" fn CreatePipe(read: *HANDLE, write: *HANDLE, attributes: ?*anyopaque, size: u32) callconv(.winapi) BOOL;
extern "kernel32" fn CreatePseudoConsole(size: COORD, input: HANDLE, output: HANDLE, flags: u32, out: *?HPCON) callconv(.winapi) i32;
extern "kernel32" fn ResizePseudoConsole(console: HPCON, size: COORD) callconv(.winapi) i32;
extern "kernel32" fn InitializeProcThreadAttributeList(list: ?*anyopaque, count: u32, flags: u32, size: *usize) callconv(.winapi) BOOL;
extern "kernel32" fn UpdateProcThreadAttribute(list: *anyopaque, flags: u32, attribute: usize, value: *anyopaque, size: usize, previous: ?*anyopaque, returned: ?*usize) callconv(.winapi) BOOL;
extern "kernel32" fn DeleteProcThreadAttributeList(list: *anyopaque) callconv(.winapi) void;
extern "kernel32" fn CreateProcessW(app: ?[*:0]const u16, cmd: [*:0]u16, process_attrs: ?*anyopaque, thread_attrs: ?*anyopaque, inherit: BOOL, flags: u32, env: ?*anyopaque, cwd: ?[*:0]const u16, info: *StartupInfoExW, process: *ProcessInformation) callconv(.winapi) BOOL;
extern "kernel32" fn ReadFile(file: HANDLE, buf: [*]u8, n: u32, read: *u32, overlapped: ?*anyopaque) callconv(.winapi) BOOL;
extern "kernel32" fn WriteFile(file: HANDLE, buf: [*]const u8, n: u32, written: *u32, overlapped: ?*anyopaque) callconv(.winapi) BOOL;
extern "kernel32" fn CloseHandle(handle: HANDLE) callconv(.winapi) BOOL;
extern "kernel32" fn CreateThread(attrs: ?*anyopaque, stack: usize, start: *const fn (?*anyopaque) callconv(.winapi) u32, param: ?*anyopaque, flags: u32, id: ?*u32) callconv(.winapi) ?HANDLE;
extern "kernel32" fn Sleep(ms: u32) callconv(.winapi) void;
extern "kernel32" fn AcquireSRWLockExclusive(lock: *usize) callconv(.winapi) void;
extern "kernel32" fn ReleaseSRWLockExclusive(lock: *usize) callconv(.winapi) void;
extern "kernel32" fn GetEnvironmentVariableW(name: [*:0]const u16, buf: [*]u16, size: u32) callconv(.winapi) u32;

const ring_size = 1 << 20;
// The output ring: written by the reader thread, taken by poll on the UI thread. ring_lock is an SRW lock (zero is
// unlocked); closed is set under it once the console's output has ended.
var ring: [ring_size]u8 = undefined;
var ring_head: usize = 0;
var ring_len: usize = 0;
var ring_lock: usize = 0;
var closed = false;

var console: ?HPCON = null;
var input_write: ?HANDLE = null;
var output_read: ?HANDLE = null;
var notify_fn: ?*const fn () callconv(.c) void = null;

pub fn isOpen() bool {
    return console != null;
}

/// Windows has no descriptor to watch: the reader thread calls the notify function instead.
pub fn watchFd() c_int {
    return -1;
}

pub fn setNotify(f: ?*const fn () callconv(.c) void) void {
    @atomicStore(?*const fn () callconv(.c) void, &notify_fn, f, .seq_cst);
}

fn notifyOwner() void {
    if (@atomicLoad(?*const fn () callconv(.c) void, &notify_fn, .seq_cst)) |f| f();
}

/// The child's command line: each argument quoted when it needs it (spaces, tabs, quotes or empty).
fn commandLine(a: std.mem.Allocator, argv: [*c][*c]u8) ![:0]u16 {
    var line: std.ArrayList(u8) = .empty;
    defer line.deinit(a);
    var i: usize = 0;
    while (argv[i] != null) : (i += 1) {
        if (i > 0) try line.append(a, ' ');
        const arg = std.mem.span(argv[i]);
        const quote = arg.len == 0 or std.mem.indexOfAny(u8, arg, " \t\"") != null;
        if (quote) try line.append(a, '"');
        for (arg) |ch| {
            if (ch == '"') try line.append(a, '\\');
            try line.append(a, ch);
        }
        if (quote) try line.append(a, '"');
    }
    return std.unicode.utf8ToUtf16LeAllocZ(a, line.items);
}

fn reader(_: ?*anyopaque) callconv(.winapi) u32 {
    const out = output_read orelse return 0;
    var chunk: [4096]u8 = undefined;
    while (true) {
        var got: u32 = 0;
        if (ReadFile(out, &chunk, chunk.len, &got, null) == 0 or got == 0) break;
        var off: usize = 0;
        while (off < got) {
            AcquireSRWLockExclusive(&ring_lock);
            const room = ring_size - ring_len;
            if (room == 0) {
                // the UI thread has not taken the bytes yet: wait for it (the child blocks on its full output)
                ReleaseSRWLockExclusive(&ring_lock);
                Sleep(2);
                continue;
            }
            const n = @min(room, got - off);
            for (0..n) |i| ring[(ring_head + ring_len + i) % ring_size] = chunk[off + i];
            ring_len += n;
            off += n;
            ReleaseSRWLockExclusive(&ring_lock);
            notifyOwner();
        }
    }
    AcquireSRWLockExclusive(&ring_lock);
    closed = true;
    ReleaseSRWLockExclusive(&ring_lock);
    notifyOwner();
    return 0;
}

/// Starts `argv` (NULL-terminated) in a new console of the given size, in the user's folder. The herdr config is not
/// used on Windows (herdr is not built for it).
pub fn start(cols: u16, rows: u16, argv: [*c][*c]u8, herdr_config: ?[*:0]const u8) !void {
    _ = herdr_config;
    if (console != null) return error.AlreadyStarted;
    var in_read: HANDLE = undefined;
    var in_write: HANDLE = undefined;
    var out_read: HANDLE = undefined;
    var out_write: HANDLE = undefined;
    if (CreatePipe(&in_read, &in_write, null, 0) == 0) return error.PipeFailed;
    errdefer _ = CloseHandle(in_write);
    if (CreatePipe(&out_read, &out_write, null, 0) == 0) {
        _ = CloseHandle(in_read);
        _ = CloseHandle(in_write);
        return error.PipeFailed;
    }
    errdefer _ = CloseHandle(out_read);

    var hpc: ?HPCON = null;
    if (CreatePseudoConsole(.{ .X = @intCast(cols), .Y = @intCast(rows) }, in_read, out_write, 0, &hpc) < 0) {
        _ = CloseHandle(in_read);
        _ = CloseHandle(out_write);
        return error.ConsoleFailed;
    }
    // the console has its own copies of the pipe ends it reads and writes
    _ = CloseHandle(in_read);
    _ = CloseHandle(out_write);

    const a = std.heap.c_allocator;
    var attr_size: usize = 0;
    _ = InitializeProcThreadAttributeList(null, 1, 0, &attr_size);
    const attrs = try a.alloc(u8, attr_size);
    defer a.free(attrs);
    if (InitializeProcThreadAttributeList(attrs.ptr, 1, 0, &attr_size) == 0) return error.ProcessFailed;
    defer DeleteProcThreadAttributeList(attrs.ptr);
    if (UpdateProcThreadAttribute(attrs.ptr, 0, PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE, hpc.?, @sizeOf(HPCON), null, null) == 0) return error.ProcessFailed;

    var info = StartupInfoExW{
        .StartupInfo = .{ .cb = @sizeOf(StartupInfoExW) },
        .lpAttributeList = attrs.ptr,
    };
    var proc: ProcessInformation = undefined;
    const line = try commandLine(a, argv);
    defer a.free(line);
    // the user's folder is the start folder, as the POSIX panel's home is
    var home: [512]u16 = undefined;
    const home_len = GetEnvironmentVariableW(std.unicode.utf8ToUtf16LeStringLiteral("USERPROFILE"), &home, home.len);
    const cwd: ?[*:0]const u16 = if (home_len > 0 and home_len < home.len) @ptrCast(&home) else null;
    if (CreateProcessW(null, line.ptr, null, null, 0, EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT, null, cwd, &info, &proc) == 0) {
        ClosePseudoConsole(hpc.?);
        _ = CloseHandle(in_write);
        _ = CloseHandle(out_read);
        return error.ProcessFailed;
    }
    _ = CloseHandle(proc.hThread);
    _ = CloseHandle(proc.hProcess);

    console = hpc;
    input_write = in_write;
    output_read = out_read;
    if (CreateThread(null, 0, reader, null, 0, null) == null) return error.ThreadFailed;
}

extern "kernel32" fn ClosePseudoConsole(console: HPCON) callconv(.winapi) void;

/// Takes what the child wrote into `buf`. Returns the byte count, 0 when there is nothing yet, -1 once the child's
/// output has ended (the child exited) and everything was taken.
pub fn poll(buf: []u8) i64 {
    AcquireSRWLockExclusive(&ring_lock);
    defer ReleaseSRWLockExclusive(&ring_lock);
    if (ring_len == 0) return if (closed) -1 else 0;
    const n = @min(buf.len, ring_len);
    for (0..n) |i| buf[i] = ring[(ring_head + i) % ring_size];
    ring_head = (ring_head + n) % ring_size;
    ring_len -= n;
    return @intCast(n);
}

/// Sends bytes to the child. Returns early when there is no child or it has gone.
pub fn write(data: []const u8) void {
    const h = input_write orelse return;
    var off: usize = 0;
    while (off < data.len) {
        var written: u32 = 0;
        if (WriteFile(h, data.ptr + off, @intCast(data.len - off), &written, null) == 0 or written == 0) return;
        off += written;
    }
}

pub fn resize(cols: u16, rows: u16, px_w: u32, px_h: u32) void {
    _ = px_w;
    _ = px_h;
    const hpc = console orelse return;
    _ = ResizePseudoConsole(hpc, .{ .X = @intCast(cols), .Y = @intCast(rows) });
}
