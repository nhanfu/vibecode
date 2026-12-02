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
    ui_mod.addCSourceFiles(.{ .root = b.path("ui/src"), .files = &.{ "ui_gtk.c", "manager.c", "tray.c", "json.c", "keys.c", "shortcuts.c", "palette.c", "icons.c" }, .flags = c_flags });
    ui_mod.linkSystemLibrary("gtk4", .{});
    ui_mod.linkSystemLibrary("webkitgtk-6.0", .{});

    const ui_exe = b.addExecutable(.{ .name = "vibe-ui", .root_module = ui_mod });
    b.installArtifact(ui_exe);

    const run_ui = b.addRunArtifact(ui_exe);
    b.step("run-ui", "Run VIBE CODE (GTK4)").dependOn(&run_ui.step);

    const tests = b.addTest(.{ .root_module = bridge_mod });
    b.step("test", "Unit tests of the command layer").dependOn(&b.addRunArtifact(tests).step);

    // The Windows shell (Win32, native/ui/win): `zig build win-ui` builds vibe-ui.exe for x86_64 Windows, with the
    // GUI subsystem (no console window). It runs on Windows only; this step cross-compiles from any host.
    const win_target = b.resolveTargetQuery(.{ .cpu_arch = .x86_64, .os_tag = .windows });
    const win_bridge = b.createModule(.{
        .root_source_file = b.path("src/ui_bridge.zig"),
        .target = win_target,
        .optimize = optimize,
        .link_libc = true,
    });
    const win_mod = b.createModule(.{
        .root_source_file = b.path("ui/win/main.zig"),
        .target = win_target,
        .optimize = optimize,
        .link_libc = true,
    });
    win_mod.addImport("ui_bridge", win_bridge);
    win_mod.addIncludePath(b.path("include"));
    win_mod.addIncludePath(b.path("third_party/webview2/compat"));
    win_mod.addIncludePath(b.path("third_party/webview2/include"));
    win_mod.addCSourceFiles(.{ .root = b.path("ui/win"), .files = &.{ "win_ui.c", "win_webview.c" }, .flags = &.{ "-std=c11", "-Wall", "-Wno-unknown-pragmas" } });
    win_mod.linkSystemLibrary("user32", .{});
    win_mod.linkSystemLibrary("gdi32", .{});
    win_mod.linkSystemLibrary("comctl32", .{});
    win_mod.linkSystemLibrary("shell32", .{});
    const win_exe = b.addExecutable(.{ .name = "vibe-ui", .root_module = win_mod });
    win_exe.subsystem = .windows;
    const win_install = b.addInstallArtifact(win_exe, .{ .dest_dir = .{ .override = .{ .custom = "win" } } });
    // the WebView2 loader is loaded from the app's folder at run time
    const win_loader = b.addInstallFile(b.path("third_party/webview2/WebView2Loader.dll"), "win/WebView2Loader.dll");
    const win_step = b.step("win-ui", "The Windows shell: zig-out/win/vibe-ui.exe (x86_64 Windows)");
    win_step.dependOn(&win_install.step);
    win_step.dependOn(&win_loader.step);

    // The command layer as a static library for iOS (arm64). The iOS app links zig-out/lib/libvibe_core.a and calls
    // the C API in include/vibe_core.h. Nothing is started or loaded at run time on iOS (see platform/process.zig).
    // Not part of the default step: `zig build ios-core`.
    const ios_target = b.resolveTargetQuery(.{ .cpu_arch = .aarch64, .os_tag = .ios });
    const core_ios = b.addLibrary(.{
        .name = "vibe_core",
        .linkage = .static,
        .root_module = b.createModule(.{
            .root_source_file = b.path("src/ui_bridge.zig"),
            .target = ios_target,
            .optimize = .ReleaseFast,
            .link_libc = true,
        }),
    });
    const install_core = b.addInstallArtifact(core_ios, .{});
    const install_header = b.addInstallFileWithDir(b.path("include/vibe_core.h"), .header, "vibe_core.h");
    const ios_step = b.step("ios-core", "The command layer as libvibe_core.a for iOS (arm64), with its C header");
    ios_step.dependOn(&install_core.step);
    ios_step.dependOn(&install_header.step);
}
