# Ad blocker (filter lists)

A data-only plugin: no program, only the lists the Browser plugin reads to block ads and trackers. The Browser finds
it next to its own folder (`<plugins>/adblock/filters/`) and works without it (no blocking).

## Layout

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

Downloaded 2026-11-28. Network rules come from the lists' network filters only. Cosmetic filters, scriptlets and the
options WebKit cannot express are skipped.

## Regenerate

Put the source lists in one folder and run (from this plugin's folder):

    zig run tools/filtergen.zig -- filters filters \
      "easyprivacy=easyprivacy.txt" "easylist=easylist.txt" "ublock=privacy.txt,badware.txt,filters.txt"
    zig run tools/filtergen.zig -- cosmetic filters \
      easylist.txt easyprivacy.txt privacy.txt badware.txt filters.txt

The Browser reads the new files at its next start.

## Rules the converter follows

Network rules: plain patterns, `||domain` and `|start/end` anchors, `*` and `^`, `@@` exceptions (ignore-previous-rules),
the options `third-party`, `~third-party`, the resource types script, image, stylesheet, font, media,
xmlhttprequest and subdocument, and `domain=a.com|~b.com`. Anything else (regex, `redirect=`, `csp=`, `popup`, ...) is
skipped.

Element hiding: one CSS rule per plain selector. Exception rules (`#@#`), extended uBO syntax (`:has-text`,
`:upward`, scriptlets `+js`, ...) and negated domains (`~domain##`) are skipped.

`tools/filtergen.zig` gives the same output as the Python converters it replaced, byte for byte, on the same source
lists (checked on the lists above).
