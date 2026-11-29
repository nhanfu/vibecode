# Plan: native UI (GTK4) replaces the webview

Branch: `plugin-rewrite`. Decided: GTK4 for the UI on Linux, macOS and Windows; the UI moves one
screen at a time; plugins that are web content (dbx, vscode, browser) keep their web content.

## Stack

- **UI layer:** GTK4 in C (`native/ui/`), because GTK's headers do not translate with Zig's `@cImport`
  (the `G_DECLARE_FINAL_TYPE` macros fail). Zig calls it through a small `extern` entry point.
  The same C style as zero-native's `gtk_host.c`.
- **Logic:** the existing Zig command layer (`native/src/commands/*.zig`) is called in-process.
  The JSON bridge between the page and Zig goes away with the page.
- **Code:** `native/ui/src/ui_gtk.c` (GTK4 window, title bar meter, process tree) and
  `native/ui/src/main.zig` (Zig root). `native/src/ui_bridge.zig` exports the C entry points the UI
  calls (`vibe_app_snapshot`); it reuses the Zig sampler in `commands/appcmds.zig`.
  Build: `cd native && zig build ui`; run: `zig build run-ui`. Checked on Linux under X11 (XWayland).
  Not yet checked on macOS or Windows.

## Platform risk (check first)

GTK4 has builds for macOS and Windows, but the runtime must ship with the app, and the look and
input handling (IME, HiDPI, touchpad) are not native. Before writing many screens, build the spike
on macOS and Windows and check: window opens, text input and IME work, HiDPI scale is right,
installer size. If one of these fails, stop and decide again (see option B in the discussion).

## The shell is the plugin host

The shell does not know what a plugin does. It reads `plugin.json` and gives each plugin the host it
already expects, so **plugin code does not change**. The three kinds of panel:

| Kind | Contract (docs/plugins.md) | In the native shell |
| --- | --- | --- |
| `native` | `vibe_host` ABI 1 and 2 (`plugins/*/src/vibe_plugin.h`) | Done. `app_overlay` is the shell's GtkOverlay; `app_eval` is accepted and dropped (see below). ghostty and browser run unchanged. |
| `sidecar` + `panel` | a web page at `http://127.0.0.1:<port>` (plus `vibeTheme`, `vibeSettings`) | Done. The shell starts the sidecar on a worker thread and shows the page in a WebKitGTK view (dbx, vscode checked). |
| `native` + `panel` | `vibe_host` ABI 1 and 2 (`plugins/*/src/vibe_plugin.h`) | Done. `app_overlay` is the shell's GtkOverlay; `app_eval` is accepted and dropped (see below). ghostty and browser run unchanged. |

The `launch` contract (a program opened in its own window) is removed: no shipped plugin used it, and the
Open button in the manager is gone with it.

Other contracts, in the Zig core and not the shell: sidecar supervisor, `mcp`, `theme`, install and
registry (`native/src/commands/plugins.zig`). The shell calls them directly (no JSON), as it does for the
meter and the process tree.

Known gaps in the plugin contract:

- `app_eval` runs a script in the page. The native shell has no page: the two forms plugins send
  (a keydown for Ctrl+Shift+arrows, F11, Ctrl+Shift+R, and `window.__vibeFocusPanel`) are dropped. GTK
  focus works on its own. The app-level keys still have to be handled by the shell (step 2 of the shell).
- `renderer: "ui.js"` modules run in the React renderer. No plugin in this repo uses it. The native shell
  cannot run them without a JavaScript runtime: decide before step 7 whether the contract is kept.
- The browser plugin's CEF GPU process exits with code 139 under the shell in this session. The page still
  draws. Check whether the page-based app shows the same before changing anything.

Built and checked (Linux, X11 through XWayland), with all plugins enabled in a scratch user data folder
(`STUDIO_USER_DATA`): the title bar has icons for Browser, Database, Terminal and VS Code; the browser (CEF), dbx,
vscode pages and the terminal panel (the user's shell) draw in the shell. Clicks sent with XTest do not reach
GTK windows in this session, so each panel was checked by starting the shell with it selected.

Panel rules: the title bar has an icon for each enabled plugin that has a panel and is available on this system (the old app's layout: icons only, the selected one lit). The CPU and memory meter is compact: two 10-segment bars with a text beside them, and a hover list. The
shell follows the app's theme setting (`light`; anything else is shown dark, until the shell reads the desktop
theme). A page starts when its panel is first chosen, and stays up after that (its state is kept).

Not yet in the shell: a folder for `"folder": true` panels (the React pane passes the project folder), and
restart or stop buttons for a page (the Zig core has both).

## Steps

Each screen ends with a check in the running window and the perf numbers from
`docs/rewrite-plan.md` (cold start, idle RSS, idle CPU). A metric that gets worse needs a reason
written in `docs/perf/`.

1. **Shell.** Done in `native/ui`: window, title bar with the CPU/Memory bars and text, hover list,
   content area. Ctrl+Shift+Esc opens the process tree (name first, then tab, CPU,
   memory, ID, path). Not yet: the keyboard shortcut was not tested with synthetic input (the test
   tool did not deliver the keys on this session); the tree was checked by opening it at start.
   The app still runs on zero-native until the screens move (steps 2–6).
2. **Chat list and chat view** (`Stack.tsx`, the sessions commands).
3. **Files and editor** (file tree, file reading, git state, diff view).
4. **Settings, keybindings editor, plugin manager** (`KeybindingsEditor.tsx`, `PluginManager.tsx`).
5. **Process tree and resource meter** (`ProcessTree.tsx`, `app_stats`, `app_tree` commands).
6. **Plugin panels.** ghostty is already native (GTK/cairo) and keeps working. dbx, vscode and
   browser are shown as web content inside a GTK widget (WebKitGTK on Linux, WKWebView on macOS,
   WebView2 on Windows) only where a plugin needs it.
7. **Remove the webview.** Delete the React renderer, `styles.css`, the Vite build for the app
   shell, and the webview entry in `native/app.zon`. Measure the bundle size and RSS again.

## Open questions

- Which web engine the web-content plugins use on each platform (WebKitGTK, WKWebView, WebView2),
  and whether the browser plugin's CEF stays as it is.
- Who tests macOS and Windows: the spike needs a run on each before step 1 is finished.
