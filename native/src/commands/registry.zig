//! Every command the shell can run by name (`vibe_cmd` in ui_bridge.zig). The name is the one the shell passes.

const cmd = @import("root.zig");
const keybindings = @import("keybindings.zig");
const appcmds = @import("appcmds.zig");
const client_log = @import("client_log.zig");
const plugins = @import("plugins.zig");

pub const table = [_]cmd.Command{
    .{ .name = "keybindings_path", .run = keybindings.path },
    .{ .name = "keybindings_read", .run = keybindings.read },
    .{ .name = "keybindings_write", .run = keybindings.write },
    .{ .name = "client_log", .run = client_log.log },
    .{ .name = "plugin_list", .run = plugins.list },
    .{ .name = "plugin_start", .run = plugins.start },
    .{ .name = "plugin_settings_file", .run = plugins.settingsFile },
    .{ .name = "plugin_stop", .run = plugins.stop },
    .{ .name = "plugin_restart", .run = plugins.restart },
    .{ .name = "plugin_set", .run = plugins.set },
    .{ .name = "plugin_logs", .run = plugins.logsFor },
    .{ .name = "plugin_install", .run = plugins.install },
    .{ .name = "plugin_uninstall", .run = plugins.uninstall },
    .{ .name = "plugin_registry", .run = plugins.registry },
    .{ .name = "plugin_registry_url", .run = plugins.registryUrlCommand },
    .{ .name = "app_settings", .run = appcmds.appSettings },
    .{ .name = "app_set_settings", .run = appcmds.appSetSettings },
    .{ .name = "app_open_external", .run = appcmds.appOpenExternal },
    .{ .name = "app_relaunch", .run = appcmds.appRelaunch },
    .{ .name = "app_stats", .run = appcmds.appStats },
    .{ .name = "app_tree", .run = appcmds.appTree },
};

/// The command with this name, or null.
pub fn find(name: []const u8) ?cmd.Command {
    for (table) |c| {
        if (std.mem.eql(u8, c.name, name)) return c;
    }
    return null;
}

const std = @import("std");
