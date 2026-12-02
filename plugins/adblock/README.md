# Ad blocker (filter lists)

A data-only plugin: no program, only the lists the Browser plugin reads to block ads and trackers. The Browser finds
it next to its own folder (`<plugins>/adblock/filters/`) and works without it (no blocking).

## Layout

- `build.sh`: downloads the source lists and runs `tools/filtergen.zig` on them, which writes the files in `filters/`.
- `filters/` holds the generated files. They are not in git (see `filters/.gitignore`); `build.sh` makes them, and
  `scripts/release.sh` runs it before packing the plugin.
  - `filters/NAME-N.json`: network rules in WebKit content-rule format, at most 50,000 rules per file. `lists.txt`
    names every part, one per line. The Browser's request matcher reads these (`browser/src/blocker.c`).
  - `filters/cosmetic-generic.css`: element hiding for every page (`##selector`).
  - `filters/cosmetic-domains.tsv`: element hiding per domain, `domain<TAB>CSS rules`, looked up by the page's host.
- `tools/filtergen.zig`: converts the source lists into the files above.

## Sources and licenses

| Parts | Source | License |
|---|---|---|
| `easyprivacy-0`, `easyprivacy-1`, and its cosmetic rules | EasyPrivacy (https://easylist.to) | GPL-3.0 and CC BY-SA 3.0 |
| `easylist-0`, `easylist-1`, and its cosmetic rules | EasyList (https://easylist.to) | GPL-3.0 and CC BY-SA 3.0 |
| `ublock-0`, and the cosmetic rules of `privacy.txt`, `badware.txt`, `filters.txt` | uBlock Origin `privacy.txt`, `badware.txt`, `filters.txt` (https://github.com/uBlockOrigin/uAssets) | GPL-3.0 |

Network rules come from the lists' network filters only. Cosmetic filters, scriptlets and the options WebKit cannot
express are skipped.

## Build

    plugins/adblock/build.sh

It downloads the current lists (EasyList and EasyPrivacy from easylist.to, uBlock Origin's lists from uAssets) and
converts them into `filters/`. The lists change every day, so the output changes with each run. For an offline build,
put the five files (`easylist.txt`, `easyprivacy.txt`, `privacy.txt`, `badware.txt`, `filters.txt`) in a folder and run
`VIBE_ADBLOCK_SOURCES=that-folder plugins/adblock/build.sh`.

The Browser reads the files at its next start. Without them it blocks nothing.

## Rules the converter follows

Network rules: plain patterns, `||domain` and `|start/end` anchors, `*` and `^`, `@@` exceptions (ignore-previous-rules),
the options `third-party`, `~third-party`, the resource types script, image, stylesheet, font, media,
xmlhttprequest and subdocument, and `domain=a.com|~b.com`. Anything else (regex, `redirect=`, `csp=`, `popup`, ...) is
skipped.

Element hiding: one CSS rule per plain selector. Exception rules (`#@#`), extended uBO syntax (`:has-text`,
`:upward`, scriptlets `+js`, ...) and negated domains (`~domain##`) are skipped.

`tools/filtergen.zig` gives the same output as the Python converters it replaced, byte for byte, on the same source
lists (checked on the lists above).
