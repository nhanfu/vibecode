# VIBE CODE

A desktop shell for plugins. The app is a GTK4 window (`native/ui`) over a Zig command layer
(`native/src/commands`). Everything that does work is a plugin: a terminal (Ghostty, `plugins/ghostty`),
a browser (Chromium, `plugins/browser`), a database client (DBX, `plugins/dbx`), VS Code (`plugins/vscode`).

## Install

Linux x86-64. One command installs the app and every plugin in the registry:

```bash
curl -fsSL https://github.com/nhanfu/vibecode/releases/latest/download/install.sh | sh
```

Then start it with `vibe-ui`. If `~/.local/bin` is not on your `PATH`, the script prints the full path.

What it does:

- Reads the newest release's registry (`index.json`) and installs the app to `~/.local/share/vibe-code`,
  with the command `~/.local/bin/vibe-ui`.
- Downloads each plugin (dbx, vscode, browser, adblock, ghostty), checks its sha256, and unpacks it into
  `~/.config/TINJS Studio/plugins/<id>/`.

Options (when piped, put them after `sh -s --`):

```bash
# plugins only, when the app is already installed
curl -fsSL https://github.com/nhanfu/vibecode/releases/latest/download/install.sh | sh -s -- --plugins-only

# the newest beta instead of the prod release (see docs/releasing.md)
curl -fsSL https://github.com/nhanfu/vibecode/releases/latest/download/install.sh | sh -s -- --beta

# the app built from a checkout of this repository (needs Zig 0.16, GTK 4 and WebKitGTK 6 for building)
git clone https://github.com/nhanfu/vibecode && cd vibecode && scripts/install.sh --from-source
```

Environment:

- `PREFIX`: where the app goes (default `~/.local`).
- `STUDIO_USER_DATA`: the app's data folder (default `~/.config/TINJS Studio`). Plugins go under `plugins/`.
- `VIBE_INDEX_URL`: another registry to install from.

The app needs GTK 4 and WebKitGTK 6 at run time (`libgtk-4-1`, `libwebkitgtk-6.0-4` on Debian and Ubuntu).
The install needs `curl`, `tar`, `sha256sum` and `python3`.

To remove it: delete `~/.local/share/vibe-code`, `~/.local/bin/vibe-ui`, and the plugin folders under
`~/.config/TINJS Studio/plugins/`.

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
