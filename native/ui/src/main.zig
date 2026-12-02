//! Root of the native UI executable. The GTK window lives in ui_gtk.c; this file only starts it.
const std = @import("std");

const bridge = @import("ui_bridge");

// Keeps the command bridge (its C exports) in the executable.
comptime {
    _ = @import("ui_bridge");
}

extern fn vibe_ui_main(argc: c_int, argv: ?[*][*:0]u8) c_int;

pub fn main(init: std.process.Init.Minimal) u8 {
    bridge.setEnviron(init.environ);
    // `vibe-ui --install-plugins`: the shell installs the plugins of its registry, then exits (no window)
    var args = std.process.Args.Iterator.init(init.args);
    _ = args.skip();
    while (args.next()) |arg| {
        if (std.mem.eql(u8, arg, "--install-plugins")) return bridge.installPluginsCli();
    }
    return @intCast(vibe_ui_main(0, null));
}
