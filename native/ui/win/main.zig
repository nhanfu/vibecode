//! Entry point of the Windows shell (win_ui.c). The GUI subsystem is set in build.zig: no console window.
const std = @import("std");

const bridge = @import("ui_bridge");

// Keeps the command bridge (its C exports) in the executable.
comptime {
    _ = @import("ui_bridge");
}

extern fn vibe_win_main(smoke: c_int) c_int;

pub fn main(init: std.process.Init.Minimal) u8 {
    bridge.setEnviron(init.environ);
    var smoke = false;
    // Windows needs an allocator to split the command line
    var args = std.process.Args.Iterator.initAllocator(init.args, std.heap.page_allocator) catch return 1;
    defer args.deinit();
    _ = args.skip();
    while (args.next()) |arg| {
        if (std.mem.eql(u8, arg, "--smoke")) smoke = true;
    }
    return @intCast(vibe_win_main(@intFromBool(smoke)));
}
