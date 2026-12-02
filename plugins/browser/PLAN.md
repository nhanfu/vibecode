# Browser plugin: development plan and status

Goal: basic browser features close to Brave's, built on the system WebKitGTK engine (webkitgtk-6.0) as a native
plugin (ABI 2), the same way the Ghostty terminal plugin is built.

Out of scope (Brave features that need Brave Core, or are services): Brave Rewards, Wallet, Sync, Leo AI, Tor
windows, Chrome Web Store extensions. Brave Core cannot be embedded; CEF/Chromium adds over 1 GB to the build.

## Status

| Phase | Status | Notes |
|---|---|---|
| 0. ABI v2 (data_dir, per-plugin host table) | done | ghostty stays on ABI 1 |
| 1. Tabs and navigation | done | tab strip, Ctrl+T/W/Shift+T, Ctrl+Tab, favicon not shown (title and URL shown) |
| 2. Address bar and page tools | done | URL or search, history suggestions while typing, zoom, find, Esc stops loading |
| 3. Storage | done | history and bookmarks in `plugin-data/browser`, history/bookmarks/settings pages, clear history |
| 4. Ad and tracker blocking | done (element hiding costs about 35 ms per page, see performance notes) | 5 WebKit content-rule lists (about 190,000 rules) from EasyPrivacy, EasyList, uBO; element hiding (13k generic rules, 8k domains); per-site switch; Global Privacy Control; third-party cookies refused |
| 5. Private tabs | done | ephemeral network session; no history; data cleared when the last private tab closes |
| 6. Downloads | done | `~/Downloads` (setting `downloads-dir`), unique names, progress rows |
| 7. Permissions and security | done | prompts for camera, microphone, location, clipboard, pointer lock; TLS warning page with "Continue anyway"; `file:` links from web pages blocked; per-site JavaScript switch |
| 8. Settings and polish | done | search engine (Google, DuckDuckGo, Bing), block switch, settings page, build version 0.2.0 |

Verified in the running app (through `browser-ctl`):
- navigation, tabs, `target=_blank` and `window.open` open in a new tab (no crash: WebKit's own new-window path asserts without the opener's window features, so the plugin cancels it and opens a tab);
- ad and tracker scripts do not load (googletag and ga undefined, no resource requests); `site ads off` lets them load again;
- `site js off` stops page scripts; `site js on` runs them;
- a web page cannot run internal actions; `vibe:action` from a web page is ignored;
- private tab writes no history; the TLS warning page and "Continue anyway" load the site;
- downloads save to `~/Downloads`;
- search from the start page uses the chosen engine; bookmarks, bookmark page, history page, clear history, settings toggles work.

Verified under Xvfb with real key presses (XTEST) and screenshots:
- Ctrl+T, Ctrl+W, Ctrl+=, Ctrl+0, Ctrl+D, Ctrl+H, Alt+Left, Ctrl+F, Escape, Ctrl+Shift+N (`[private]` label);
- the find bar shows the match count and highlights matches;
- the permission prompt for location shows "wants to know your location" with Deny and Allow;
- the suggestion list appears only while typing.

Not verified:
- the shield popover (site switches) is built but was not opened by a click; the same switches work through `browser-ctl site`;
- Ctrl+Shift+T reopens a closed page tab (only page tabs are remembered, not the start page);
- dark mode follows the system theme, not the app's theme setting.

Known gaps against Brave:
- no count of blocked requests (WebKit does not report blocked rules);
- fingerprinting protection is partial: only Global Privacy Control is set; canvas/font/audio noise is not added;
- notification permission cannot be prompted: WebKitGTK 6.0 denies notifications before the permission signal, so the page is always told "denied";
- no scriptlets and no `:has-text`/`:upward` cosmetic rules (not CSS); exception rules (`#@#`) are skipped;
- no Chrome extensions, no sync, no wallet, no rewards.

## Filter lists

The converted lists are in the adblock plugin (`plugins/adblock/filters/`, made by `plugins/adblock/tools/filtergen.zig`),
next to this plugin, and `lists.txt` names the parts. WebKit compiles
each part once (about 2 seconds per 50,000 rules) and caches it in the plugin's data folder (about 60 MB in total).
Later starts load the cache in about 1 ms. Sources and licenses: `plugins/adblock/README.md`.

## Control CLI

`bin/browser-ctl` drives the running panel over `<data_dir>/control.sock` (mode 0600). The skill for Claude is
`.claude/skills/browser-ctl/SKILL.md`. Commands: `state navigate back forward reload stop wait text eval screenshot
tabs newtab privatetab select closetab zoom find bookmark history site`.

## Decisions made while building

1. The control socket and the internal pages are plain GTK/WebKit code; no bridge into the app page.
2. Internal actions (clear history, engine, block switch, bookmark removal, TLS allow) are navigations to
   `vibe:action?...` caught by the navigation policy, and only run from an internal page.
3. Filter lists are split into parts of at most 50,000 rules; WebKit accepts one list per compile.
4. Key shortcuts are a capture-phase key controller on the panel, not the app's shortcut table (vendored code is not changed).

## Performance notes

- Startup: cached filter lists load in about 1 ms. First run compiles them in the background; blocking applies as soon as each part is ready.
- Suggestions use keys casefolded once when an entry is stored, so typing does not re-fold the whole history.
- History is appended to a file on each finished page, not rewritten.
- Per-site switches reload only the current page.
- Element hiding costs about 35 ms per page on a trivial test page (DOMContentLoaded about 25 ms with ads off, about 65 ms with ads on). Measured: the cost is the generic stylesheet (13,388 single-selector rules, 519 KB); with that file emptied, on and off were the same. The per-domain table is now looked up in C, and only the page's own domain rules are injected (a few hundred bytes for most sites), so it adds nothing measurable.
  Next steps if this matters: (1) a setting to turn element hiding off globally; (2) fewer generic rules (drop selectors that match nothing on common sites); (3) validate selectors at build time and merge them into a few rules, which needs a CSS parser check because one invalid selector drops its whole rule.

## Testing

- `browser-ctl` against the running app (see the skill).
- Xvfb harness with the GTK window, XTEST key presses (`tools/` is not part of the plugin; the test helpers were kept in the job folder).
- Local test server: an HTTP page with tracker scripts and a download; an HTTPS server with a self-signed certificate.

## Look (Chrome-style)

- Tab strip: rounded tabs on a grey strip; the active tab takes the toolbar colour; favicon, title, close button; "+" button.
- Toolbar: round icon buttons (back, forward, reload); one rounded address bar with the site button (opens the site switches) and the bookmark star; a three-dot menu (new tab, private tab, reopen closed tab, find, history, bookmarks, settings) with shortcut labels.
- Thin blue load bar under the toolbar; the find bar floats over the page's top right; the status bubble over its bottom left; download chips at the bottom.
- Light and dark palettes (`LIGHT_COLORS`, `DARK_COLORS`), chosen from the system colour scheme. Rules are scoped to `.vb-browser`, so the app's own widgets are not affected.
- Internal pages share the palette: the new tab page has a search pill and bookmark tiles; history, bookmarks and settings are lists with pills.
- Testing: `VIBE_BROWSER_THEME=light|dark` forces a palette. Screenshots were checked under Xvfb in both palettes.
- Not checked by screenshot: the three-dot menu popover itself (no control command opens it); the site popover; the suggestion list. Their CSS uses the same tokens.

## Build

- `./build.sh` downloads the CEF 144 runtime once (about 450 MB, sha256-checked, resumable) into `$XDG_CACHE_HOME/vibe-browser-cef/<version>` (default `~/.cache/...`), then builds `bin/libvibe-browser.so` and `bin/vibe-browser-helper` and links the runtime into `bin/`.
- `VIBE_CEF_DIR=/path/to/extracted` uses an existing runtime (must contain `Release/libcef.so`); `VIBE_CEF_CACHE=/dir` changes the cache base.
- The engine finds the runtime from the library's own folder (`bin/`, RPATH `$ORIGIN`); `bin/` holds the links to `libcef.so`, the `.pak` files, `icudtl.dat` and `locales/`. The helper is a real file, not a link.

## Engine port (src/engine.h)

`src/plugin.c` no longer uses WebKit or JavaScriptCore. Every page call goes through `src/engine.h`; the tab
strip, toolbar, menus, look, control socket and internal pages are unchanged. `src/engine_stub.c` is the placeholder
engine for builds without `src/engine_cef*.cc`: its views are empty, `engine_init` succeeds, and eval and
screenshot fail at once. Ad blocking is `blocker_load(<plugins>/adblock/filters)` plus `engine_set_block_filter`; the per-site
ads switch is checked by the filter only after a rule matches. Element hiding and JavaScript switches are applied
per site by `tab_apply_site` before each navigation, and only sent to the engine when they change.

WebKit to engine mapping: load, back, forward, reload, stop, state and title are the `engine_view_*` calls and the
`load_changed`, `address_changed` and `title_changed` events; `decide-policy` is `engine_set_nav_filter`; internal
pages are `engine_set_page_provider`; find is `engine_view_find` and `find_result`; zoom is `engine_view_zoom` and
`engine_view_set_zoom`; permissions are `permission_request` with `engine_permission_answer`; the TLS page uses
`tls_error` and `engine_allow_certificate`; downloads are the `download_*` events with `engine_set_download_dir`;
favicons and link hover are the `favicon` and `link_hover` events; `target=_blank` and `window.open` are
`new_view_request`; private tabs are `engine_view_new(..., priv)`; eval and screenshot are `engine_view_eval` and
`engine_view_screenshot` (the control reply waits for the callback).

Not provided by the engine contract yet (left out, or handled as noted):
- Global Privacy Control: dropped (WebKit injected a script; engine.h has no hook for it).
- Third-party cookie refusal: dropped; the engine owns cookies and there is no policy call.
- Cancelling a download when its row is closed: the row goes, the download continues.
- Unique file names in the download folder: the engine decides the name; the plugin no longer renames.
- Download failure text: `download_done` carries no error message.
- Dismissing a permission dialog when the page withdraws the request (`permission_cancelled` is not used).
- Find shows the match count only; the engine's active index is not shown.
- Engine start failure: `vibe_panel_open` returns -1 and the panel is not created.
- Assumptions to confirm with the engine: setters copy their strings; `vibe:` queries arrive percent-encoded; the
  navigation filter may call `engine_view_load` (internal actions, search, TLS "Continue") for a navigation it is
  cancelling; `engine_view_uri` may return NULL.

## Engine: Chromium through CEF (switched)

The panel now renders with Chromium (CEF 144), off-screen, into a GTK4 drawing area. The WebKit engine is gone from
the plugin. Contract: `src/engine.h`; implementation `src/engine_cef.cc`; helper `src/engine_helper.cc`; blocker
`src/blocker.c` (reads the same adblock lists); UI `src/plugin.c` (Chrome-style look unchanged).

Verified in the integrated plugin (real app on Wayland, and Xvfb with the same code):
- navigation, title, address, `browser-ctl` state/text/eval/screenshot; eval 1+41 = 42
- ad blocking: with blocking on, `googletag` is undefined; with the site's ads turned off it loads
- `file:` navigation from a web page is cancelled; zoom in/out/reset
- per-site JavaScript off (CSP) and back on
- a real pointer click on a download link saves the file and shows the download bubble
- TLS warning page and "Continue anyway" load the site
- internal pages (history, settings, new tab, TLS) in normal and private tabs
- new tabs load their URL (URLs queued before the browser exists are loaded when it is created)

Changed on purpose:
- The sandbox is off for now (`no_sandbox` in `engine_cef.cc`, one place). Fix before release.
- Global Privacy Control and third-party cookie refusal are not provided (WebKit-only settings).
- Notifications permission is answered by the engine, not verified.
- Build downloads the 450 MB runtime into ~/.cache/vibe-browser-cef on first run (`build.sh`).

Not verified yet: mouse wheel scrolling, element hiding (cosmetic CSS) on the CEF engine, favicon in the tab on
the real app, popups such as select menus (not painted), find-clear callbacks.

Known issues:
- A utility child reports "stack smashing detected" during a download; the download completes.
- A GTK critical about widget unparenting appears at exit; origin not isolated.
- Converter bug (the Python converter, now plugins/adblock/tools/filtergen.zig): path rules with options keep the options as text and never match
  (about 1,700 rules). Needs the original source lists to regenerate.
