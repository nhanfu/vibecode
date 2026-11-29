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
