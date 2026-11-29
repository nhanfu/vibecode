# VIBE CODE

A desktop shell for plugins. The app is a GTK4 window (`native/ui`) over a Zig command layer
(`native/src/commands`). Everything that does work is a plugin: a terminal (Ghostty, `plugins/ghostty`),
a browser (Chromium, `plugins/browser`), a database client (DBX, `plugins/dbx`), VS Code (`plugins/vscode`).

## Run

```bash
cd native
zig build run-ui    # build and start VIBE CODE
zig build test      # tests of the command layer
```

Needs Zig 0.16, GTK 4 and WebKitGTK 6 (`gtk4`, `webkitgtk-6.0` in pkg-config). The browser plugin
needs its Chromium build (`plugins/browser/build.sh`).

## The window

- **Title bar:** an icon for each plugin panel (the selected one is lit), the Plugins button, and the
  CPU and memory meter. Hovering the meter lists the app's processes.
- **Content:** the selected panel. A page plugin (dbx, vscode) runs its own web page in the window; a
  native plugin (Ghostty, browser) draws its own panel.
- **Plugins** (Ctrl+Shift+X, or the title bar button): turn plugins on or off, start, stop and restart
  their pages, start them with the app, read their logs, install (a folder, a `.zip` or `.tar.gz`, or a
  link; from the registry in *Browse*), and remove them.
- **Processes** (Ctrl+Shift+Esc): the app and what it started, grouped in a tree.

Plugin settings and installed plugins are in the user data folder (`$STUDIO_USER_DATA`, else
`~/.config/TINJS Studio`). Tests can point `STUDIO_USER_DATA` at a scratch folder.

## Layout

- `native/ui/src/ui_gtk.c`: the window, the title bar, the panels, the process tree.
- `native/ui/src/manager.c`: the Plugins window.
- `native/ui/src/json.c`: a small JSON reader for the command answers.
- `native/src/ui_bridge.zig`: the C entry points (`vibe_cmd` runs a command by name).
- `native/src/commands/`: the command layer (plugins, settings, keybindings, processes).
- `plugins/`: the plugins. `docs/plugins.md` is their contract; `docs/native-ui-plan.md` the shell's plan.
