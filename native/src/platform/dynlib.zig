//! Loading a native plugin's library: dlopen on POSIX (std.DynLib), LoadLibrary on Windows. Both have the same
//! shape: open(path), lookup(T, name) for a function or a value, close().
const std = @import("std");
const builtin = @import("builtin");

pub const Library = if (builtin.os.tag == .windows) WindowsLibrary else std.DynLib;

const WindowsLibrary = struct {
    handle: *anyopaque,

    extern "kernel32" fn LoadLibraryW(path: [*:0]const u16) callconv(.winapi) ?*anyopaque;
    extern "kernel32" fn FreeLibrary(module: *anyopaque) callconv(.winapi) c_int;
    extern "kernel32" fn GetProcAddress(module: *anyopaque, name: [*:0]const u8) callconv(.winapi) ?*anyopaque;

    pub fn open(path: []const u8) !WindowsLibrary {
        var wide: [4096:0]u16 = undefined;
        const n = std.unicode.utf8ToUtf16Le(&wide, path) catch return error.PathTooLong;
        if (n >= wide.len) return error.PathTooLong;
        wide[n] = 0;
        const handle = LoadLibraryW(&wide) orelse return error.FileNotFound;
        return .{ .handle = handle };
    }

    pub fn close(self: *WindowsLibrary) void {
        _ = FreeLibrary(self.handle);
    }

    pub fn lookup(self: *WindowsLibrary, comptime T: type, name: [:0]const u8) ?T {
        const address = GetProcAddress(self.handle, name.ptr) orelse return null;
        return @ptrCast(@alignCast(address));
    }
};
