//! The values the platform layer hands to the command layer. Every system fills these the same way.
const std = @import("std");

/// The most processes one listing keeps: a bound for the fixed buffers of the callers.
pub const max_processes = 4096;

pub const Error = error{ Unavailable, OutOfMemory };

/// One process, as the listing reads it.
pub const Proc = struct {
    pid: i32,
    ppid: i32,
    /// the process group (Linux: field 5 of /proc/<pid>/stat)
    pgid: i32,
    /// CPU time used so far, user and system together, in ticks (see ticksPerSecond)
    ticks: u64,
    /// resident memory in bytes
    rss_bytes: u64,
};

/// What one process is: its short name, the program it runs, and its command line.
pub const Detail = struct {
    name: []const u8 = "",
    exe: []const u8 = "",
    cmdline: []const u8 = "",
};
