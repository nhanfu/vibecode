const std = @import("std");

// The VIBE CODE app: a GTK4 shell (ui/src/ui_gtk.c) over the Zig command layer (src/commands).
//   zig build           build vibe-ui
//   zig build run-ui    run it
//   zig build test      unit tests of the command layer
pub fn build(b: *std.Build) void {
    const target = b.standardTargetOptions(.{});
    const optimize = b.standardOptimizeOption(.{});

    const bridge_mod = b.createModule(.{
        .root_source_file = b.path("src/ui_bridge.zig"),
        .target = target,
        .optimize = optimize,
        .link_libc = true,
    });
    const ui_mod = b.createModule(.{
        .root_source_file = b.path("ui/src/main.zig"),
        .target = target,
        .optimize = optimize,
        .link_libc = true,
    });
    ui_mod.addImport("ui_bridge", bridge_mod);
    const c_flags: []const []const u8 = &.{ "-std=c11", "-Wno-deprecated-declarations" };
    ui_mod.addCSourceFiles(.{ .root = b.path("ui/src"), .files = &.{ "ui_gtk.c", "manager.c", "json.c", "keys.c", "shortcuts.c", "icons.c" }, .flags = c_flags });
    ui_mod.linkSystemLibrary("gtk4", .{});
    ui_mod.linkSystemLibrary("webkitgtk-6.0", .{});

    const ui_exe = b.addExecutable(.{ .name = "vibe-ui", .root_module = ui_mod });
    b.installArtifact(ui_exe);

    const run_ui = b.addRunArtifact(ui_exe);
    if (b.args) |args| run_ui.addArgs(args);
    b.step("run-ui", "Run VIBE CODE (GTK4)").dependOn(&run_ui.step);

    const tests = b.addTest(.{ .root_module = bridge_mod });
    b.step("test", "Unit tests of the command layer").dependOn(&b.addRunArtifact(tests).step);
}
