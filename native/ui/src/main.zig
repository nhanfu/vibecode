//! Root of the native UI executable. The GTK window lives in ui_gtk.c; this file only starts it.
const std = @import("std");

// Keeps the command bridge (its C exports) in the executable.
comptime {
    _ = @import("ui_bridge");
}

extern fn vibe_ui_main(argc: c_int, argv: ?[*][*:0]u8) c_int;

pub fn main() u8 {
    return @intCast(vibe_ui_main(0, null));
}
