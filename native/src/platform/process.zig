//! Child processes: start a sidecar, read its output, stop it.
//!
//! A sidecar starts through std.process.spawn (the same code on every system).
//!   POSIX    its own process group. Stopping kills the group (the sidecar and what it started).
//!   Windows  its own job object, with KILL_ON_JOB_CLOSE. The sidecar starts suspended, is put in the job, and only
//!            then runs, so what it starts is in the job too. Stopping terminates the job (the whole tree). Closing
//!            the job (release) kills what is left in it; the OS closes the job when the app exits, even after a crash,
//!            so no sidecar outlives the app on Windows.
//! Orphans (a sidecar left by an app that crashed) are found by their process group on POSIX; Linux lists processes
//! to find them (see can_scan_orphans). Windows does not need that: the job already ends them.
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

/// Windows: the sidecar's job object (null when there is none). POSIX: nothing (the group is the pid).
pub const Job = if (windows) ?*anyopaque else void;

/// A started sidecar and its job.
pub const Started = struct { child: Child, job: Job };

const JobObjectExtendedLimitInformation: i32 = 9;
const JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE: u32 = 0x2000;

const JobBasicLimitInformation = extern struct {
    PerProcessUserTimeLimit: i64,
    PerJobUserTimeLimit: i64,
    LimitFlags: u32,
    MinimumWorkingSetSize: usize,
    MaximumWorkingSetSize: usize,
    ActiveProcessLimit: u32,
    Affinity: usize,
    PriorityClass: u32,
    SchedulingClass: u32,
};

const JobExtendedLimitInformation = extern struct {
    BasicLimitInformation: JobBasicLimitInformation,
    IoInfo: [6]u64,
    ProcessMemoryLimit: usize,
    JobMemoryLimit: usize,
    PeakProcessMemoryUsed: usize,
    PeakJobMemoryUsed: usize,
};

extern "kernel32" fn TerminateProcess(handle: std.os.windows.HANDLE, exit_code: u32) callconv(.winapi) c_int;
extern "kernel32" fn GetProcessId(handle: std.os.windows.HANDLE) callconv(.winapi) u32;
extern "kernel32" fn CreateJobObjectW(attributes: ?*anyopaque, name: ?[*:0]const u16) callconv(.winapi) ?*anyopaque;
extern "kernel32" fn SetInformationJobObject(job: *anyopaque, class: i32, info: *anyopaque, length: u32) callconv(.winapi) i32;
extern "kernel32" fn AssignProcessToJobObject(job: *anyopaque, process: std.os.windows.HANDLE) callconv(.winapi) i32;
extern "kernel32" fn TerminateJobObject(job: *anyopaque, exit_code: u32) callconv(.winapi) i32;
extern "kernel32" fn ResumeThread(thread: std.os.windows.HANDLE) callconv(.winapi) u32;
extern "kernel32" fn CloseHandle(handle: *anyopaque) callconv(.winapi) i32;

/// Starts `argv` in `cwd` with `env`, its stdout and stderr on pipes (stdin is closed): in a new process group on
/// POSIX, in a new job object on Windows.
pub fn spawn(io: std.Io, argv: []const []const u8, cwd: []const u8, env: *const std.process.Environ.Map) std.process.SpawnError!Started {
    if (!can_spawn) return error.OperationUnsupported;
    if (!windows) {
        const child = try std.process.spawn(io, .{
            .argv = argv,
            .cwd = .{ .path = cwd },
            .environ_map = env,
            .stdin = .ignore,
            .stdout = .pipe,
            .stderr = .pipe,
            .pgid = 0,
        });
        return .{ .child = child, .job = {} };
    }

    // suspended: it cannot start anything before it is in the job
    const child = try std.process.spawn(io, .{
        .argv = argv,
        .cwd = .{ .path = cwd },
        .environ_map = env,
        .stdin = .ignore,
        .stdout = .pipe,
        .stderr = .pipe,
        .create_no_window = true,
        .start_suspended = true,
    });
    const job = windowsJob(child.id.?) catch |err| {
        // not returned, so nothing else closes its handles: end it and close the thread here
        _ = TerminateProcess(child.id.?, 1);
        _ = CloseHandle(child.thread_handle);
        return err;
    };
    // the thread handle stays: Child.wait closes it (std owns it, as for any child)
    _ = ResumeThread(child.thread_handle);
    return .{ .child = child, .job = job };
}

/// A job that ends its processes when it is closed, with the given process in it.
fn windowsJob(process: std.os.windows.HANDLE) std.process.SpawnError!?*anyopaque {
    const job = CreateJobObjectW(null, null) orelse return error.OperationUnsupported;
    errdefer _ = CloseHandle(job);
    var info = std.mem.zeroes(JobExtendedLimitInformation);
    info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (SetInformationJobObject(job, JobObjectExtendedLimitInformation, &info, @sizeOf(JobExtendedLimitInformation)) == 0)
        return error.OperationUnsupported;
    if (AssignProcessToJobObject(job, process) == 0) return error.OperationUnsupported;
    return job;
}

/// The pid of a child (Windows: from its handle).
pub fn pidOf(id: Id) i32 {
    if (windows) return @intCast(GetProcessId(id));
    return @intCast(id);
}

/// Kills the child and what it started (POSIX: its process group; Windows: its job). Does not wait: the waiter of
/// the child reaps it.
pub fn kill(id: Id, job: Job) void {
    if (windows) {
        if (job) |j| {
            _ = TerminateJobObject(j, 1);
        } else {
            _ = TerminateProcess(id, 1);
        }
        return;
    }
    // POSIX: the group (the pid is its id); the job is void here
    _ = std.c.kill(-id, .KILL);
    _ = std.c.kill(id, .KILL);
}

/// Closes a job object (Windows), which ends what is left in it. Nothing on POSIX.
pub fn release(job: Job) void {
    if (windows) {
        if (job) |j| _ = CloseHandle(j);
    }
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
    var started = try spawn(io, argv, ".", &env);
    defer release(started.job);
    var buffer: [64]u8 = undefined;
    var got: std.ArrayList(u8) = .empty;
    defer got.deinit(std.testing.allocator);
    while (true) {
        const n = read(io, started.child.stdout.?, &buffer);
        if (n == 0) break;
        try got.appendSlice(std.testing.allocator, buffer[0..n]);
    }
    try std.testing.expectEqualStrings("hello", std.mem.trim(u8, got.items, " \r\n"));
    _ = try started.child.wait(io);
}

test "killing a child stops it and its group" {
    const io = std.testing.io;
    var env = std.process.Environ.Map.init(std.testing.allocator);
    defer env.deinit();
    // a child that runs for about 30 seconds: `ping` waits between its packets on Windows
    const argv: []const []const u8 = if (windows) &.{ "ping", "-n", "30", "127.0.0.1" } else &.{ "/bin/sleep", "30" };
    var started = try spawn(io, argv, ".", &env);
    defer release(started.job);
    kill(started.child.id.?, started.job);
    // killed: a signal on POSIX, a non-zero exit code on Windows (TerminateProcess)
    switch (try started.child.wait(io)) {
        .exited => |code| try std.testing.expect(code != 0),
        else => {},
    }
}

test "killing a sidecar also stops what it started" {
    const io = std.testing.io;
    var env = std.process.Environ.Map.init(std.testing.allocator);
    defer env.deinit();
    // the child starts a child of its own, which holds the output pipe; the kill must reach it too
    const argv: []const []const u8 = if (windows) &.{ "cmd", "/c", "ping -n 30 127.0.0.1" } else &.{ "/bin/sh", "-c", "sleep 30 & wait" };
    var started = try spawn(io, argv, ".", &env);
    defer release(started.job);
    std.Io.sleep(io, std.Io.Duration.fromMilliseconds(500), .real) catch {};
    const t0 = std.Io.Clock.awake.now(io);
    kill(started.child.id.?, started.job);
    // the pipe ends when every process holding it is gone: quickly, when the whole tree was killed
    var buffer: [64]u8 = undefined;
    while (read(io, started.child.stdout.?, &buffer) != 0) {}
    const elapsed_ns = t0.durationTo(std.Io.Clock.awake.now(io)).nanoseconds;
    try std.testing.expect(elapsed_ns < 10_000_000_000);
    _ = try started.child.wait(io);
}
