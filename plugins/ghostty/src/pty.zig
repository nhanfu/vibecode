//! The child's terminal: a pseudo-terminal on POSIX (forkpty, pty_posix.zig) or a pseudo-console on Windows (ConPTY,
//! pty_windows.zig). termcore.zig uses only this interface.

const builtin = @import("builtin");

const impl = if (builtin.os.tag == .windows) @import("pty_windows.zig") else @import("pty_posix.zig");

pub const start = impl.start;
pub const poll = impl.poll;
pub const write = impl.write;
pub const resize = impl.resize;
pub const isOpen = impl.isOpen;
pub const watchFd = impl.watchFd;
pub const setNotify = impl.setNotify;
