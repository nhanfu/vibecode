---
name: browser-ctl
description: Drive the running app's Browser plugin panel from the shell with plugins/browser/bin/browser-ctl: navigate, read the page text, run JavaScript in the page, take a screenshot, go back/forward/reload. Use when asked to open a web page in the Browser panel, check what a page shows, read a page's text, run a script in it, or capture the panel.
---

# browser-ctl

Controls the Browser plugin (`plugins/browser`, Chromium through CEF) of the app that is already running.

The agent never uses the user's tab. Page commands work on the agent's own headless tab: it is not shown in the tab strip, its visits are not added to the history, and the user's tabs are left alone.

## Before you use it

1. The app must be running, and the Browser panel must have been opened once (the control socket is created when the panel opens).
2. Check the socket exists: `ls "${STUDIO_USER_DATA:-$HOME/.config/TINJS Studio}/plugin-data/browser/control.sock"`.
   If it is missing, the app is not running or the panel was never opened. Ask the user to open the Browser panel; do not try to start the app yourself unless asked.
3. Call the CLI by its path: `plugins/browser/bin/browser-ctl` (from the repo root).

Exit codes: `0` success, `1` the browser reported an error (message on stderr), `2` the browser cannot be reached or the call was wrong.

## Commands

| Command | What it does | Output |
|---|---|---|
| `state` | URL, title, loading status, back/forward availability | four labelled lines |
| `navigate URL` | load an address; `https://` is added when no scheme is given | the final URL |
| `wait [SECONDS]` | block until the page stops loading (default 30) | the URL; exit 1 on timeout |
| `text` | visible text of the page (`document.body.innerText`) | the text |
| `eval JS` | run JavaScript in the page | the value as text |
| `screenshot FILE.png` | save the visible part of the page as PNG | the path |
| `back`, `forward`, `reload`, `stop` | history and loading | nothing |
| `newtab [URL]` | load URL (the start page when none) in the agent's headless tab; no user tab is opened | nothing |
| `tabs` | list the user's tabs: index, `*` for the shown one, URL, title | one line per tab |
| `privatetab [URL]` | open a private tab for the user: no history, its own cookies, cleared when the last private tab closes | nothing |
| `select N` | make the user's tab N the shown one | nothing |
| `closetab` | close the user's shown tab | nothing |
| `zoom [in\|out\|reset]` | change the zoom of the agent's page (no argument: print the level) | the level, e.g. `1.10` |
| `find TEXT` | search the agent's page (the user's find bar is not used) | nothing |
| `bookmark` | toggle the bookmark for the user's shown page | `bookmarked` or `removed` |
| `history` | the 50 newest history entries | `URL<TAB>title` per line |
| `site ads\|js on\|off` | block or allow ads and trackers on this site; run or stop JavaScript on this site (reloads the page) | nothing |

## Typical sequence

```sh
CTL=plugins/browser/bin/browser-ctl
$CTL navigate example.com
$CTL wait 30
$CTL state
$CTL text
$CTL screenshot "$CLAUDE_JOB_DIR/tmp/page.png"   # or any scratch path
```

Always `wait` after `navigate`: `state` and `text` read whatever is on screen right now, so they can be stale while a page loads.

## Notes

- `eval` returns a value converted to text. Use `JSON.stringify(...)` for objects. Exceptions come back as `err` with the message.
- `screenshot` captures the visible region only. Read the PNG with the Read tool to look at it.
- The socket path can be overridden with `VIBE_BROWSER_SOCKET=/path/to/control.sock`.
- The socket is mode 0600 in the user's data folder. It gives full access to the page, so do not paste its contents or the socket path into shared output, and do not send pages the user did not ask about.
- `navigate` replaces the page of the agent's headless tab. To read a page the user has open, ask the user; the agent does not take over their tab.
- Links with `target=_blank` or `window.open` load in the agent's headless tab when clicked; they are not opened as user tabs.
- The user's tabs come back when the browser is reopened: every normal tab (its address, pinned or not, and which one was shown) is restored, and its page loads when it is first shown. Private tabs are not kept.
- Internal pages: `navigate vibe:history`, `vibe:bookmarks`, `vibe:settings`, `vibe:newtab`. They are read the same way as web pages (`text`, `screenshot`).
- Ads and trackers are blocked with WebKit content rules (EasyList, EasyPrivacy, uBlock Origin lists). `site ads off` allows them on the current site.

## Troubleshooting

- `cannot reach the browser at ...`: the app is not running, or the panel has not been opened (exit 2).
- `the browser is not open`: the socket exists but the page object is not ready yet; retry after a second.
- `still loading after N seconds`: the page is slow or stuck; `stop`, then `state`.
