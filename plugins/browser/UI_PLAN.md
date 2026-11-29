# Browser UI/UX refactor: match Chrome

Goal: the panel looks and behaves like Chrome (desktop, Linux, standard density) for the parts a user touches
every day: tabs, toolbar, address bar, menus, find, downloads, and the internal pages. Chrome branding (logo,
name, Google account UI) is not copied. Scope stays inside the panel: no changes to the app's own UI.

Status now (Chrome-style pass, see PLAN.md "Look"): tab strip with rounded tabs and favicons, round toolbar
buttons, pill address bar with site button and star, three-dot menu, floating find bar, download chips, light and
dark palettes, internal pages in the same palette. Known differences from Chrome are listed in section 2.

## 1. Reference

- Measured reference (done): Chrome for Testing 151 (Chromium build from Playwright, dark theme) captured under Xvfb
  with `--ozone-platform=x11` and `xwininfo` to find the window. Measured at 100%: tab strip about 40 px high, active
  tab the same colour as the toolbar, toolbar about 46 px high, omnibox 34 px high and 6 px below the toolbar top.
  Reference also shows a tab-search chevron at the left of the strip.
- Visual reference: Chrome itself. A Chromium build is installed for Playwright
  (`~/.cache/ms-playwright/chromium-1234/chrome-linux64/chrome`, run with `--no-sandbox` for testing only). A first
  headed capture under Xvfb came out black; setting it up as a reference is step 0 of phase 1.
- Until a capture works, the targets are Chrome's standard-density values below. Each is checked against the
  reference once it exists; the number changes if the reference differs.

## 2. Gap list (current vs Chrome)

| Area | Now | Chrome | Gap |
|---|---|---|---|
| Tab shape | rounded top corners, no inverse corners | active tab has concave "feet" joining the toolbar | visible at the joint; needs a drawn shape |
| Tab size | min 150 px, no max width | 80–240 px, shrinks as tabs grow | no shrink, tabs never compress |
| Tab separators | none | thin separator between inactive tabs | missing |
| Tab drag | none | drag to reorder, drag out to tear off | reorder missing; tear-off not possible here |
| Tab close | always visible on the active tab | shown on hover and the active tab | close visible on all tabs |
| Tab loading | favicon only | spinner replaces favicon while loading | missing |
| Tab audio/private | private prefix text | private icon; audio icon | prefix text instead of icon |
| Toolbar height | 42 px | 36–40 px | slightly tall |
| Omnibox | pill, 36 px | pill, 32 px, text 15 px | a bit tall, text small |
| Omnibox dropdown | rows, plain | icon per row, bold match, grey URL, dividers | no icons, no match highlight |
| Menu | 8 items, plain list | icons, separators, zoom row, bottom row | no icons, no zoom |
| Load bar | 2 px blue | 2 px blue under toolbar | matches |
| Focus ring | none on icon buttons | focus ring on keyboard focus | missing |
| Animations | none | short fades and tab-width changes | missing (GTK CSS transitions can do fades) |
| New tab page | search pill + bookmark tiles | search, shortcuts with icons, customize link | no icons on shortcuts |
| History page | flat list | grouped by day, search box, checkboxes | no groups, no search |
| Settings | list with pills | sections with a left sidebar | no sidebar, no sections |
| Error page | card | large icon, title, details, buttons | plain |
| Downloads | chips at bottom | bubble at the bottom right with a "Show all" | different placement |

## 3. Target specification (standard density, values from Chrome)

Layout (px, at 100% scale):
- Tab strip: 34 high. Tabs: 30 high, 8 radius top corners, min 80, max 240, shrink to fit, 1 px separators
  between inactive tabs, separator hidden next to the active tab. "+" button 28 px, 6 px from the last tab.
- Toolbar: 46 high incl. padding (measured), icon buttons 28 px in a 32 px hit area, 8 px spacing.
- Omnibox: 34 high (measured), 6 px below the toolbar top, pill radius, 15 px text, 4 px inner padding; site icon 16 px at the left, star 16 px at the
  right; focused: white background with 1 px outline and a soft shadow.
- Load bar: 2 px at the bottom edge of the toolbar.
- Menu: 240 wide, 8 px radius, rows 32 high, 13 px text, shortcut text right-aligned in grey.
- Find bar: top right, 8 px radius, 12 px inset, 13 px text.
- Downloads: a single row at the bottom right, pill per item, 13 px text.

Colours (light; dark in brackets), taken from the existing palette in `LIGHT_COLORS` / `DARK_COLORS`:
- strip #dee1e6 (#202124), active tab and toolbar #ffffff (#35363a), inactive tab text #5f6368 (#9aa0a6), omnibox
  #f1f3f4 (#303134), text #202124 (#e8eaed), hover #f1f3f4 (#44464a), accent #1a73e8 (#8ab4f8).

Typography: system UI font (the GTK default); tabs 13 px, omnibox 15 px, menu 13 px, page titles 22 px.

Icons: symbolic icons from the installed theme, 16 px in toolbars and 20 px in menus. A three-dot vertical menu
icon drawn with CSS (dots) because the theme has no vertical version. Private: a shield-with-eye icon if the theme
has one, else a text label.

Motion: tab selection background fades 120 ms; hover fades 100 ms; no motion on page load.

## 4. Work breakdown

### Phase 0: reference and measurement (1–2 steps)
1. Make the reference capture work: start the Chromium build with a fixed window size (`--window-size=1100,600`),
   wait for it to map (poll with `xwininfo` until the window appears), then capture only that window.
2. Measure from the capture: strip height, tab height, toolbar height, omnibox height and radius, icon size, menu
   width. Write the measured values next to the targets in section 3 and change the targets where they differ.

### Phase 1: tab strip (the most visible part)
- Shape: draw the active tab's shape with a `GtkDrawingArea` behind the tab (rounded rectangle plus the concave
  feet, drawn with cairo), so the tab joins the toolbar. Inactive tabs stay CSS.
- Sizing: tabs shrink between 80 and 240 px as the count grows: set the tab width from the strip width in a
  size-allocate handler, not with CSS min/max.
- Separators between inactive tabs; hide the one next to the active tab.
- Close button: visible on hover and on the active tab.
- Loading: replace the favicon with a `GtkSpinner` while the page loads; back to the favicon when done.
- Private tabs: a shield icon instead of the "Private ·" text prefix.
- Drag to reorder: `GtkDragSource` on the tab, `GtkDropTarget` on the strip, reorder the tabs array and the stack
  order. Tear-off out of the window is not possible inside the app's window and is not planned.

### Phase 2: toolbar and omnibox
- Heights and radii from section 3; omnibox text 15 px; focused omnibox with white background and outline.
- Focus rings on icon buttons for keyboard navigation (`:focus-visible` in GTK CSS).
- Dropdown rows: icon at the left (history clock, bookmark star, search magnifier), the typed text in bold within
  the match, URL in grey, a divider before the bookmark group. Keyboard: Up/Down move through rows, Enter opens.
- Site button: site info popover with the switches (already built) and a short "Connection is secure/not secure"
  line.

### Phase 3: menus and find
- Three-dot menu: icons, separators, a zoom row (minus, percent, plus, full screen), and the bottom row
  (Settings, Help, Exit as in Chrome: Settings only here).
- Find bar: counts and arrows aligned as in Chrome, Escape closes, focus stays in the bar.

### Phase 4: internal pages
- New tab: search pill centred, then a row of shortcut tiles with icons (up to 8 bookmarks), no logo.
- History: grouped by day (Today, Yesterday, the date), search box at the top, "Clear browsing data" button.
- Settings: left sidebar (Search engine, Ads and trackers, Browsing data, About) with a section per item.
- Error page: large icon, title, the one-line reason, "Details" expander, "Reload" and "Back to safety" buttons.
- All pages share the palette and the same type scale; dark mode through `prefers-color-scheme` in the page and
  the GTK palette for the panel.

### Phase 5: downloads and status
- Downloads: a bubble at the bottom right with the active items, progress and "Show all"; the chip row goes away.
- Status bubble at the bottom left for link URLs on hover (Chrome behaviour), with the same styling.

### Phase 6: polish and checks
- Focus order: Tab moves through toolbar, omnibox, menu; Escape closes popovers.
- Narrow window: at 700 px width the tab strip shrinks to icons, and the omnibox keeps its minimum size.
- Keyboard shortcuts shown in the menu match the real keys (checked with the key injection helper from earlier).

## 5. Verification

- Screenshots, every phase, both palettes: side by side with the reference where a reference exists, plus a list
  of measured numbers (heights, widths, radii) checked against section 3.
- `browser-ctl` for behaviour: tab count, selection, reorder (`select` order), find counts, downloads.
- Xvfb key presses (XTEST) for focus and shortcuts.
- No CSS parse warnings in the GTK log.
- Panel still works in the running app (same socket checks as before).

## 6. Risks

- Chrome's concave tab feet need custom drawing; if the joint looks wrong at 1x, fall back to the rounded tab.
- Tab animations with GTK CSS transitions are limited to some properties; width changes are done by allocation,
  not animated.
- Reference capture may not work on this machine (the first try was black). If it cannot be fixed quickly, the
  targets in section 3 stay as the spec and are checked by eye.
- WebKit's own dark mode follows the system; the internal pages and the GTK palette can differ in edge cases.

## 7. Decisions (made)

1. Density: standard (section 3), with the measured values above.
2. Tab drag: reorder inside the window only. No tear-off.
3. Downloads: bubble at the bottom right, as in Chrome; the chip row is removed.
4. Added from the reference: tab-search chevron at the left of the strip.

## 8. Status (after the first Chrome pass)

Done and checked by screenshot (Xvfb, both palettes unless noted):
- Phase 0: reference measured (Chrome for Testing 151): strip about 40 px, toolbar about 46 px, omnibox 34 px.
- Phase 1: tabs drawn with cairo (concave feet into the toolbar), separators hidden next to the active or hovered
  tab, close button on hover and the active tab, spinner while loading, tabs share the strip width (80–240 px),
  tab-search chevron with the tab list (current tab bold), reorder by drag inside the window. Reorder was checked
  with `browser-ctl move`; a mouse drag was not checked (no pointer drag tool here).
- Phase 2: toolbar and omnibox heights as measured; dropdown rows with icons, bold matched text, grey URL, arrow
  keys (focus stays in the address bar), link URL at the bottom left on hover.
- Phase 3: menu with icons, shortcut labels right-aligned, separators, zoom row (minus, level, plus) that shows
  the current level.
- Phase 4: history grouped by day with a filter box; settings with a left sidebar and sections; privacy error page
  with icon, text, "Back to safety" and an "Advanced" section.
- Phase 5: downloads as a bubble at the bottom right.
- Phase 6 (partly): focus outline for keyboard focus on buttons; address-bar focus shows no theme outline.

Not verified visually:
- Dragging a tab with the mouse (reorder logic checked with the command).
- Popover shadows and the black border around popovers: Xvfb has no compositor, so popovers have no alpha channel
  in the captures. Check on a real desktop.
- Narrow window behaviour (700 px and below).
- Tooltips and focus order with Tab.

Known differences left: Chrome's tab-search list has favicons and tab groups (no groups here); Chrome's site info
has more rows; the new tab page has no shortcut icons beyond the letter tiles.

## 9. Status (second pass)

Done and checked by screenshot (Xvfb):
- Private tabs: a shield icon in the strip instead of the "Private ·" text prefix; the tooltip says "Private".
- Site popover: first line "Connection is secure" / "Connection is not secure", as Chrome's site info shows.
- Hover fades: 100 ms background transition on toolbar buttons, menu rows and the tab close button.
- Narrow window: below 110 px a tab shows only its icon (the title stays in the tooltip); tabs keep at least
  40 px, so ten tabs fit at 700 px and the active tab stays in view.
- Internal pages follow the panel palette (`data-theme` on the page), so a forced or system-dark panel gets
  matching pages. Checked: settings page in dark, new tab in light.

Decisions (not done, on purpose):
- Tab selection fade: the tab shape is drawn with cairo, so GTK CSS transitions do not apply. Not animated.
- Audio icon: the engine contract has no audio signal. Not shown.
- New tab shortcut icons: bookmarks store no favicon, so tiles keep the first letter.
- Error page: no "Reload" button (it would show the same warning again); the disclosure is "Advanced", Chrome's wording,
  not "Details".
- History "Clear browsing data" and settings "Clear history" are both present.

Checked after that (real pointer and key presses through XTEST, `xkeys drag@X1,Y1,X2,Y2` added):
- Mouse drag of tabs: a drag to the middle of the strip moved the tab; a drag past the last tab moved it last.
- Tab focus order (fixed in the third pass, see below).

Still not verified or not done:
- Tab focus order (above): fix the focus chain so the toolbar comes in Chrome's order.
- Popover shadows (Xvfb has no compositor).
- More than about 14 tabs at 700 px: the strip clips past the minimum width (no scroll arrows).
- Tab selection fade (cairo-drawn tabs), audio icon, new-tab shortcut icons, error-page Reload: see decisions above.

## 10. Status (third pass)

Done and checked (XTEST keys and screenshots, Xvfb):
- Tab focus: Reload, then the site button, then the address bar, as Tab order in Chrome. Causes fixed:
  (a) the new-tab page had `autofocus` on its search box and took the keyboard after every load; it no longer
  does, and a new tab starts with the focus in the address bar, as in Chrome;
  (b) when Back became disabled while it had the keyboard, GTK moved focus to the window's first control;
  focus now goes to Reload instead.
- Tab selection: 120 ms colour fade (the active tab's white eases in, the hover tone eases out) by a frame tick.
- Many tabs: the strip scrolls, and selecting a tab scrolls it into view (checked with 20 tabs at 700 px, first
  and last tab). Tabs share the width down to 40 px; titles show only at 110 px and wider.
- Dragging a tab with the mouse reorders it (checked earlier in this section).

Decisions (not done):
- No scroll arrow buttons: the strip scrolls by its scroll bar (touch, shift+wheel, or dragging); Chrome shows
  arrows only in some builds.
- Audio icon, new-tab shortcut icons, error-page Reload: as in section 9.

Still open:
- Popover shadows: Xvfb has no compositor; check on a real desktop.

## 10. Review after the third pass: gaps found, and the work in waves

A code review (plugin.c, store.c, engine_cef.cc) found that the panel looks like Chrome but lacks behaviour a Chrome
user takes for granted. Each wave ends with screenshots (light and dark, Xvfb), `browser-ctl` checks, and an idle
CPU check of the panel.

### 10.1 Missing browser behaviour (wave 1)
- A1 Cursor does not change (no `OnCursorChange`): hand over links, I-beam over text.
- A2 No page context menu (no `ContextMenuHandler`): back/reload, copy, open link in new tab, save image, inspect.
- A3 No HTML tooltips (`title=`, no `OnTooltip`).
- A4 No UI for `alert/confirm/prompt/beforeunload` (no `JSDialogHandler`).
- A5 No file chooser for `<input type=file>`.
- A6 No HTML5 fullscreen (the video fullscreen button does nothing).
- A7 No error page for network errors or a crashed renderer (CEF's plain page, or blank).
- A8 No DevTools (F12) and no view-source.
- A9 No middle-click to close a tab, no double-click on the empty strip to open a tab.
- A10 `localhost:3000` is searched instead of opened (`to_url` needs a dot).

### 10.2 Robustness and speed (wave 2)
- Dropping any text on the tab strip casts it to `Tab *` (crash): validate the pointer; keep pinned tabs apart.
- `window.open` without a user gesture opens a tab: block it with a "popup blocked" note.
- CEF is pumped every 10 ms even when idle: use the external message pump.
- Background tabs and a hidden panel keep rendering: `WasHidden(true)`.
- Every sub-resource request hops to the UI thread (`BlockTask`): match on the IO thread, post only on a match.
- `host_list_has` parses the string list on every call: cache it as a hash set.
- `sync_toolbar` runs on every load-progress tick: split progress from URL state.
- History is unbounded and the History page is built on the UI thread (3 GDateTime per row): group by day once, limit.
- The tab context popover is parented to a tab that `tab_close` frees; engine callbacks may arrive after the Tab is freed.
- Shortcuts compare the keyval, so they break on non-Latin layouts: use the Latin group.

### 10.3 The five visual points from the user (wave 3)
1. Remove the tab-search drop-down at the far left (and its popover and `tabsearch_*` leftovers); `tab_space` 88 → about 44.
2. Rounder tabs (radius 12, concave feet drawn with arcs); close button 16 px with `margin_end = foot + 8`.
3. The "+" button right after the last tab (no `hexpand` on the scroller; a spacer after it; pinned right on overflow).
4. Thin back/forward/reload/star/menu icons: our own symbolic SVGs, 2 px stroke, in `plugins/browser/icons/`.
5. Web content follows the app theme: ABI 3 `vibe_plugin_set_theme(dark)`; the engine sends
   `Emulation.setEmulatedMedia` (prefers-color-scheme) and `Emulation.setAutoDarkModeOverride` through DevTools on
   each tab and load; the dark-look button and the GSettings lookup go away. Spike first: the auto-dark override
   may not work on this CEF build (fallback: `--enable-features=WebContentsForceDark`, restart on change).

### 10.4 Address bar and other parts (wave 4)
- B1 Padlock: neutral icon for `vibe:` and `about:` pages (now "not secure").
- B2 First click in the address bar selects everything. B3 Domain bold, rest grey when not editing.
- B4 Placeholder names the chosen search engine. B6 Starred bookmark in the accent colour. B7 Zoom indicator in the bar.
- B5 Dropdown: width of the address bar, first row "search or open what was typed", no duplicates, inline completion.
- C1 Bookmarks bar: overflow ">>" menu, right-click menu, drag to reorder, remembered toggle, only on New Tab by default.
- C2 Find bar: "2/7", Shift+Enter for previous. C3 Downloads: hide the bubble when the last row is closed; cancel, open, show in folder.
- C4 Permission prompts as a bubble under the padlock, with "Always allow". C5 Tab drop marker, drag image, pinned tabs stay in front.

### 10.5 Internal pages, shortcuts, accessibility (wave 5)
- The dark branch of `page_html` lacks the viewport meta; add `color-scheme`; visible focus; New Tab search focused; shortcut tiles with icons.
- Ctrl+PgUp/PgDn, F6, Ctrl+P, Ctrl+U, F12. Accessible names on icon buttons; arrow keys between tabs.

### 10.6 Status of wave 1

Built and checked in Xvfb (a small harness loads `libvibe-browser.so` as the app does; `browser-ctl` and XTEST clicks
drive it; screenshots in light and dark):
- A1 Cursor: the engine passes CEF's cursor type to the page widget (`OnCursorChange` → CSS cursor name). Checked:
  pointer over a link, text over an input (events seen). The cursor image itself is not in an Xvfb screenshot.
- A2 Page context menu: our own popover (`RunContextMenu`): link (open in new tab in the background, copy, save as),
  image, editable (cut, copy, paste, select all), selection (copy, search), plain page (back, forward, reload), and
  View page source and Inspect. Checked: link menu, editable menu, open in background tab, dark palette.
- A3 Tooltips: `OnTooltip` sets the widget tooltip; checked on screen ("This is the tooltip"). The tooltip is cleared on
  an address change.
- A4 `alert`, `confirm`, `prompt`, "leave site?": checked all three that a page can start by script (alert shows
  "host says" and OK; confirm returned yes; prompt returned the typed default).
- A5 File chooser: the event reaches the UI and a `GtkFileDialog` is opened; the answer path (cancel) is checked. The
  picker itself cannot be checked under Xvfb (GTK dismisses it at once, also in a standalone test), so choosing a file
  is still to be tried on a real desktop.
- A6 Page full screen: the bars hide, the video fills the panel, Esc leaves and restores them (checked with
  `requestFullscreen()` after a real click). Selecting another tab or closing the tab also leaves full screen.
- A7 Error pages: `vibe:error` with the Chrome wording per error (name not resolved, refused, timed out, reset, no
  internet, blocked by the filter) and "Aw, Snap!" for a killed renderer; Reload loads the failed address again (also
  the toolbar Reload); the address bar keeps the failed address. Checked: name not resolved, a killed renderer.
- A8 View source (Ctrl+U, menu) opens `view-source:URL` in a tab (CEF's own `ViewSource()` opens the system's text
  editor, so it is not used). F12 and Inspect open CEF's DevTools in its own window (checked: the window appears; it
  is not docked in the panel).
- A9 Middle-click closes a tab; double-click on the empty strip opens a tab (both checked with real clicks).
- A10 `localhost`, `localhost:3000`, `host:port`, IPv4 and `[IPv6]` open as addresses (http for localhost and IPs, https
  for names); checked `localhost:8777/...`. `view-source:` is kept as typed.
- The dark branch of the internal pages now has the viewport meta (it was only in the light branch).

Known gaps and notes:
- Address bar of a `view-source:` tab shows the page's address (the engine reports the underlying URL): wave 4.
- The panel's popovers and tooltips have a black frame in Xvfb (no compositor), as noted before.
- Wave 1 does not change the 10 ms pump or the request path: those are wave 2 (see 10.7).

### 10.7 The browser without the app, and the status of wave 2

**vibe-browser** (`tools/standalone.c`, built by `build.sh` into `bin/vibe-browser`, plus `bin/vibe-browser.desktop`):
the plugin as a program of its own. It opens a window, gives the plugin the window's overlay, follows the window size,
handles F11 and SIGINT/SIGTERM, and calls `engine_shutdown` on close so cookies and the cache are written. Data folder:
`--data DIR`, default `~/.local/share/vibe-browser` (one program at a time per folder, so not the app's own folder while
the app runs). Checked in Xvfb: starts, loads a page through the control socket, exits cleanly on SIGTERM.
`build.sh` also links the runtime's `Resources/` (icudtl.dat, .pak files), which a fresh build lacked.

Wave 2 (robustness and speed), checked in Xvfb with `vibe-browser`:
- Message pump: `external_message_pump`. CEF says when it needs its loop (`OnScheduleMessagePumpWork`, any thread); one
  GLib timeout carries the earliest request, and a 250 ms timer is a safety net. The plugin's 10 ms timer (100 wake-ups
  a second, always) is gone. Measured with counters: idle, the loop ran 0 to 3 times a second. Alert, confirm, prompt,
  page loads and tab switches all work with it.
- Block filter: `OnBeforeResourceLoad` decides on CEF's network thread (`block_mu` guards `blocker_match`'s scratch
  buffers; `host_list_has` reads a hash set under a lock; `ads_on` is atomic). Before, every request of a page went to
  the GTK thread and back. A blocked page itself now shows "This page was blocked" (it used to do nothing).
- `host_list_has`: hash sets built at start and when a list changes, not a settings-file parse per call.
- Background tabs and a hidden panel: `WasHidden(true)` (`engine_view_set_hidden`); the shown tab of a shown panel
  paints. Checked: a tab loaded in the background renders when selected; a background tab still answers `eval`.
- `window.open` without a user gesture is blocked with "Popup blocked: host" in the status bubble (4 s); a click on a
  `target=_blank` link opens the tab. Checked both.
- Drop on the tab strip: only the address of one of our tabs is accepted (any other text was cast to a `Tab *`);
  pinned tabs stay in front. Checked by reading and by build; a real drag of text onto the strip was not tried.
- Load progress ticks no longer redo the toolbar (`sync_toolbar`, favicon, strip): only the bar moves; the rest runs when
  loading starts and stops.
- History: at most 20000 newest entries (the file is trimmed at start and in steps while running); the History page
  makes a heading only when the calendar day changes (was 3 `GDateTime` per row).
- The tab's right-click menu is unparented after its signal and with the tab; "Close tab" closes after the menu is gone.
- Shortcuts use the key's Latin letter when the active layout gives none (Cyrillic, Greek, ...). Checked by build
  only: no second layout in Xvfb.

Not a result of wave 2: with Xvfb and the software renderer the browser's main thread uses a whole core even when idle,
in the build before wave 2 too (an empty GTK4 window does not). The app on a real desktop does not. It is a test
environment effect that is not understood: a first look with `LD_PRELOAD` counters shows GTK-internal zero-interval
timeouts at about 60 a second, not our code. Check on a real desktop before wave 3.

### 10.8 Status of wave 3 (the five visual points)

Built and checked in Xvfb with `vibe-browser` (light and dark), and the app side checked end to end (see the last item):
1. The tab-search drop-down at the left is gone (button, popover and `tabsearch_*` code). `tab_space` is now 56.
2. Rounder tabs: top corners radius 12, concave feet are quarter circles of radius 10 (cairo arcs instead of bezier
   curves); the shape scales down in narrow tabs (pinned, many tabs). The close button is 16 px and the content keeps
   18 px from the sides (foot + 8), so it no longer touches the curve; a tab narrower than 80 px shows its icon alone,
   centred, with no close button. The close button has the muted text colour (it was nearly invisible in light).
3. The "+" button follows the last tab: the strip is as wide as its tabs (natural width), a spacer fills the rest; on
   overflow the strip scrolls and "+" stays at the right. A drop past the last tab still moves a tab last (the drop
   target is the whole row now); a double-click on the spacer opens a tab.
4. Thin icons: `plugins/browser/icons/` (Material paths, Apache-2.0, 24 px, `-symbolic` so GTK colours them): back,
   forward, reload, close, add, star. The reload button becomes a stop button (an X) while a page loads; a bookmarked
   page has an accent-coloured filled star.
5. Pages follow the app's theme. The dark-look button and the GSettings-only lookup are gone from the toolbar logic:
   - The plugin exports an optional `vibe_plugin_set_theme(dark)` (documented in `vibe_plugin.h`; ABI structs are not
     changed, so plugins without it are fine). The host calls it when it loads a plugin, before the panel opens, and from
     `appSetSettings` when the theme setting changes (`native_plugins.setThemeAll`; the list of entry points is append-only
     and read with acquire/release, no lock). "light" is light, every other value is dark, as the app's own
     `vibe_app_prefers_dark` already said.
   - The engine puts every view in the theme through the DevTools protocol (`Emulation.setEmulatedMedia` with
     prefers-color-scheme, and `Emulation.setAutoDarkModeOverride` for dark): sites with a dark style use it; sites
     without one are darkened. It applies to new views and to the open ones at once, without reloading them. The auto
     dark mode worked on this CEF build, so the fallback of the plan (a command line switch) was not needed.
   - The panel's palette, the internal pages (the open ones are reloaded) and the web content change together.
   - `vibe-browser --theme light|dark` tells the plugin; without it (the default) the plugin reads the desktop's colour
     scheme itself (GSettings, answered at once, followed when it changes). GTK's `gtk-interface-color-scheme` was tried
     first and dropped: it is not known yet when the window opens, so the first page came out light on a dark desktop.
     `browser-ctl`'s socket has `theme light|dark` to try a switch.
   - The browser's own pages (`vibe:`) already come in the theme's colours, so the engine keeps its automatic dark mode off
     for them (it is switched at each main-frame navigation, and for the view's first page at creation); otherwise they
     were darkened a second time (background 18,18,18 instead of 32,33,36). Checked: first page, web page, and back.
   - Checked: panel and pages light and dark; a switch while running (panel, page without reload, open New Tab page);
     the app (own D-Bus session) with the setting `light` gives pages that see `prefers-color-scheme: light`, with `dark`
     gives `dark`. Not checked: changing the theme through the app's `appSetSettings` while it runs (compiled, and it
     calls the same function the socket command does); the app's window itself showed black under Xvfb, which is why the
     app was checked through the plugin's socket and not by a screenshot.

Left for wave 4 (seen again in the screenshots): the empty bookmarks bar still takes 40 px under the toolbar; the
padlock on internal pages; the address bar of a `view-source:` tab.

Found while looking at the standalone again (all fixed in the same commit): a CSS rule inserted in the middle of another
rule gave "Theme parser error" and dropped the accent colour of the bookmark star (now 138,180,248 in dark; the log has
no parser errors); the tab's close icon is 12 px.

### 10.9 Status of wave 4 (first part)
Done, checked in the standalone (dark) with screenshots:
- The bookmarks bar is shown only when it has bookmarks, the user has not hidden it (Ctrl+Shift+B, remembered in the
  `bookmarks-bar` setting) and no page is full screen: no empty 40 px strip under the toolbar.
- B1 Padlock: a neutral icon and "This is a page of the browser" for `vibe:`, `about:` and `view-source:` pages.
- A `view-source:` tab shows `view-source:URL` in the address bar (the engine reports the underlying address; the tab
  remembers which one it shows).
- B2 The first click in the address bar selects the whole address. B4 The placeholder names the search engine in use.
Left for wave 4: B3 (domain in bold), B5 dropdown, B6 done in wave 3, B7 zoom indicator, C1 (overflow menu, right-click,
reorder), C2–C5.

### 10.10 Status of wave 4 (second part)
Done, checked with screenshots in the standalone (dark): B3 host in bold and the rest dimmed while the bar is not being
edited; C2 find shows "1/2" and Shift+Enter goes to the previous match; B7 a zoom indicator ("120%") in the address bar,
click resets; C1 the bookmarks bar clips what does not fit instead of stretching the panel, and a right click on a
bookmark opens a menu (new tab, private tab, remove). Bar shows and hides as bookmarks are added and removed.
Not checked: the right-click menu itself (no pointer device under Xvfb).
Left: B5 dropdown (width, first row, inline completion), C1 ">>" overflow menu and drag to reorder, C3 downloads
bubble, C4 permission bubble, C5 tab drop marker.

### 10.11 Status of B5 (address bar dropdown)
Done, checked with screenshots (typing is simulated with the new control command `type TEXT`, which has no
browser-ctl subcommand yet): the dropdown is as wide as the address bar and sits under it; the first row is what
was typed ("Google search", or the address to open); a page is listed once (bookmark before history, compared
without scheme, "www." and closing slash); inline completion adds the rest of the best address, selected, and only
while the text grows (Backspace removes it); suggestions start from the first character.
Not checked with a real keyboard: Backspace over the selection, and Enter taking the completed address.
Left: C1 ">>" menu and reorder, C3, C4, C5.

### 10.12 New Tab page like Google's start page
The empty tab (`vibe:newtab`) shows the Google word in its colours (the engine's name for the others), the search box with
the engine named in it, and up to eight tiles: the sites visited most (last 4000 history entries, by host, front page),
or the bookmarks when there is no history. Each tile carries a thumbnail: 1.8 s after a page has loaded in the current,
non-private tab a screenshot is taken, scaled to 320 px wide and kept as `<data>/thumbs/<sha1 of host>.jpg` (once a
day per site, about 5 KB each); tiles without one show the first letter. The thumbnails go into the page as data URIs.
Checked with screenshots (4 sites). Not done: removing a tile, pinning a tile, a tile for "add shortcut".
The address bar's entry is also centred vertically (a report of its placeholder being clipped at the top could not be
reproduced here; it may depend on the desktop's fonts or scale).

### 10.13 Picture of the day behind the New Tab page
Bing's daily picture (Microsoft; Google has no public one) is the background of `vibe:newtab`, with a dark veil, frosted
tiles, a white search box and the picture's caption bottom left. It is fetched 2 s after the panel opens, at most twice
a day, by the engine's network stack (new `engine_fetch`, bounded to 8 MB), kept as `<data>/ntp-bg/bg.jpg` and
`bg.txt`, and put in the page as a data URI; the open New Tab reloads when a new picture arrives. Settings > New tab turns
it off (`ntp-bg`); nothing is fetched then. This is the only request the browser makes by itself (to bing.com).
Checked with screenshots in light and dark.

### 10.14 Wave 4 finished (C1, C3, C4, C5)
- C3 downloads: the bubble has Cancel while running, then Open and Show in folder; closing a running row stops it; the bubble is hidden when the last row is closed. Checked with a 3 MB file.
- C4 permissions: a bubble under the padlock (one at a time, queued), Allow / Block, "Remember for this site" (kept per permission kind in the settings; a remembered choice answers at once); withdrawn requests close it. Checked with a geolocation request.
- C1 bookmarks: what does not fit goes behind a ">>" button (checked with 19 bookmarks); dragging a bookmark reorders (not checked: no pointer under Xvfb).
- C5 tabs: an accent marker shows where the dragged tab would go, and the tab itself is the drag image (not checked: same reason). Pinned tabs already stayed in front.

### 10.15 Wave 5 and the end of the plan
Done: Ctrl+PgUp/PgDn (tabs), Ctrl+Shift+PgUp/PgDn (move the tab), F6 and Alt+D (address bar), Alt+Home (start page);
accessible names on the icon buttons and the tabs; arrow keys, Home, End, Enter and Delete on a focused tab, with a
visible focus ring; visible focus on the internal pages, `lang`, and reduced motion; New Tab shortcuts can be removed
(Settings > New tab restores them) and added (the "Add shortcut" tile; the user's own come first); Ctrl+P prints the
page to a PDF in the download folder (CEF PrintToPDF; the downloads bubble offers Open and Show in folder; also in the
menu). `browser-ctl` gained `type`, `print`, `viewsource`, `devtools` and `theme`.

Checked with a real (synthetic X) pointer and keyboard under Xvfb, using XTest from a small script: tab drag reorders
(and shows the tab as the drag image); the bookmark right-click menu opens and Remove works; dragging a bookmark
reorders; Ctrl+PgUp/PgDn go to the previous/next tab and wrap; Backspace removes the inline completion and Enter opens the
completed address.

Also checked under Xvfb afterwards: shortcuts on a non-Latin layout (layouts `us,ru`, the Russian group locked with
XkbLockGroup: Ctrl+T opened a tab and Ctrl+W closed it; with a Russian layout alone there is no Latin letter to fall back
on, which is how the toolkit reports it); the address bar's placeholder at GDK_SCALE=2 and GDK_DPI_SCALE=1.4 (not clipped);
a theme change with the whole app running (earlier, through the app's settings and the plugin's socket: the page followed
light and dark).

The file chooser was checked too (Xvfb with a tiny window manager written for the test, and GDK_DEBUG=no-portals so the
toolkit's own dialog is used): clicking a page's file input opens "Pick a File", choosing a file and Open gives the page
that file (`input.files[0].name`). Without a window manager, or with the desktop portal missing, the dialog never appears
(the request stays pending without an error); on a normal desktop the portal's own dialog is used. `VB_DEBUG=1` prints
"file dialog requested" and any error of the dialog.

Still open, and it can only be settled on the user's own screen: the report of the address bar placeholder clipped at the
top. It does not show here at 100%, 140% text or 2x scale; if it persists, a screenshot of the whole window (with the
tab strip) and the screen's scale are needed.

Hardening for the placeholder report (not a confirmed fix, since it could not be reproduced): the address bar's inner text
and placeholder nodes get no margin, padding or minimum height of their own, so a theme of the host shell cannot make
them taller than the bar. The look here is unchanged. The report stays open until the user's screen confirms it.

### 10.16 A different background picture on each New Tab
The browser keeps Bing's last eight daily pictures (`<data>/ntp-bg/<yyyymmdd>.jpg` and `.txt`, older ones removed) and each
New Tab page shows one of them at random, never the one shown just before. The list is renewed at most twice a day; the first
picture reloads an open New Tab as soon as it arrives. Settings > New tab > Background pictures turns it off. Checked: eight
pictures downloaded, four new tabs in a row showed Nice, Fiddlehead fern, Prague, Fiddlehead fern (no two alike in a row).
Pictures from the earlier single-file version (`bg.jpg`) are ignored and can be deleted.

### 10.17 A theme button for each tab
The toolbar has a sun / moon button (left of the menu) that switches the pages of the current tab between light and dark
without touching the other tabs or the app. A tab starts by following the app's theme; after the button it keeps its own
(the tooltip says "this tab only"). It applies to web pages (prefers-color-scheme and the engine's automatic dark mode,
per view: `engine_view_set_dark`) and to the browser's own pages, which now read the theme from the tab (`data-theme` is set
from prefers-color-scheme). The browser's own bars follow the app. Checked: two tabs of a test page, one switched to light:
PAGE LIGHT in that tab and PAGE DARK in the other, the Settings page light in the switched tab, the button shows a moon
when the other tab is selected. The tab's choice is not kept after the tab closes or the app restarts.
