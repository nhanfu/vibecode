# Browser plugin: development plan

Goal: basic browser features close to Brave's, built on the system WebKitGTK engine (webkitgtk-6.0) as a
native plugin, the same way the Ghostty terminal plugin is built. Brave Core and CEF/Chromium are out of
scope: Brave Core cannot be embedded, and CEF adds more than 1 GB to the build.

Out of scope: Brave Rewards, Wallet, Sync, Leo AI, Tor windows, Chrome Web Store extensions.

## Current state

- `src/plugin.c`: one page in a panel, with an address bar and back, forward and reload buttons.
- ABI v1 (`src/vibe_plugin.h`): only `app_overlay` and `app_eval`.
- Compiles and loads under Xvfb. Not yet checked inside the running app.

## Phase 0: ABI v2 (foundation)

ABI v1 has no data folder and no shortcuts, so a browser cannot save anything or react to keys. Add to `vibe_host`:

- `data_dir`: the plugin's own data folder, `<userData>/plugin-data/browser`.
- `register_shortcut`: registers keys such as Ctrl+T, Ctrl+L and Ctrl+F, and routes them to the plugin.
- Bump `VIBE_NATIVE_ABI` to 2. Keep v1 plugins working (ghostty must still start).

Change in the app: `native/src/commands/native_plugins.zig`, and the header copy in each plugin.

Check: ghostty still starts; the browser receives a `data_dir` that exists and is writable.

## Phase 1: Tabs and navigation

- Tab strip in GTK. One `WebKitWebView` per tab.
- Ctrl+T new tab, Ctrl+W close, Ctrl+Shift+T reopen the last closed tab.
- Tab title, favicon (WebKit favicon signal), loading progress bar.
- Back, forward and reload per tab. Ctrl+L focuses the address bar.

Check: under Xvfb, open 5 tabs, close and reopen some, and confirm no leaks.

## Phase 2: Address bar and page tools

- Tell a URL from a search. Search uses the default engine from settings.
- Suggestions from history while typing.
- Try HTTPS first when the user types a plain host.
- Zoom (Ctrl +/-) with `webkit_web_view_set_zoom_level`.
- Find in page (Ctrl+F) with `WebKitFindController`. Esc stops loading.

## Phase 3: Storage

- History, bookmarks and settings in `data_dir`. SQLite or JSON; check that `libsqlite3-dev` is installed.
- History page and bookmarks page.
- Clear browsing data through `WebKitWebsiteDataManager`.

## Phase 4: Content blocking and privacy (the Shields part)

- Block ads and trackers with `WebKitUserContentFilterStore`. EasyList and EasyPrivacy rules must be converted to WebKit's JSON rule format.
- Counter of blocked requests in the address bar. A per-site switch to turn blocking off.
- Block third-party cookies through the `WebKitWebContext` cookie policy.
- Send Global Privacy Control. Turn off unneeded data sending.
- Fingerprinting protection is partial: a script injected into pages. Tell the user it is not as complete as Brave's.

## Phase 5: Private window

- `webkit_network_session_new_ephemeral` for a session with no cookies, cache or history.
- Tabs in a private window use that session. Nothing is written to history or bookmarks.

## Phase 6: Downloads

- Handle `download-started`. Show progress. Open the folder when done.
- Choose the save folder in settings.

## Phase 7: Permissions and security

- Handle `permission-request`. Deny camera, microphone and location by default, and ask the user in a prompt.
- Error page for TLS problems. Lock icon for secure connections.
- Block web pages from opening `file://` and other dangerous schemes (`decide-policy`).
- Turn JavaScript off per site.

## Phase 8: Settings and polish

- Settings page. Dark mode that follows the app's theme.
- Build through `build.sh`. Bump `version` in `plugin.json`.

## Cross-cutting

- **Performance:** measure cold start, memory per tab, and content-blocker load time. Before and after each change, review the hot paths.
- **Testing:** the Xvfb harness, plus a local test page server for navigation, downloads and permissions.
- **Packaging:** `build.sh` builds `bin/libvibe-browser.so`. Keep `plugin.json` platforms at linux until a Windows or macOS port exists.

## Open questions

1. Which default search engine: DuckDuckGo, Google, or another?
2. Which filter lists: EasyList and EasyPrivacy, uBlock Origin lists, or a custom selection?
