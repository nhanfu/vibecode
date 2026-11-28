# Filter lists

The Browser plugin blocks ads and trackers with WebKit content rule lists. WebKit compiles one list at a time and
accepts at most 50,000 rules per list, so each source is split into parts. `lists.txt` names every part; the
plugin loads them all.

| Parts | Source | License |
|---|---|---|
| `easyprivacy-0`, `easyprivacy-1` | EasyPrivacy (https://easylist.to) | GPL-3.0 and CC BY-SA 3.0 |
| `easylist-0`, `easylist-1` | EasyList (https://easylist.to) | GPL-3.0 and CC BY-SA 3.0 |
| `ublock-0` | uBlock Origin `privacy.txt`, `badware.txt`, `filters.txt` (https://github.com/uBlockOrigin/uAssets) | GPL-3.0 |

Downloaded 2026-11-28. Rules come from the network filters only; cosmetic filters, scriptlets and options WebKit
cannot express are skipped (see `tools/convert-filters.py`).

Regenerate from the source lists:


    # e.g.
    python3 tools/convert-filters.py filters \
      "easyprivacy=easyprivacy.txt" "easylist=easylist.txt" "ublock=privacy.txt,badware.txt,filters.txt"

Then bump `LIST_VERSION` in `src/plugin.c` so WebKit recompiles the lists. The first start after a change takes a
few seconds per part; WebKit then keeps a compiled copy in the plugin's data folder (about 26 MB per 50,000 rules).

## Element hiding (cosmetic filters)

`cosmetic-generic.css` has one rule per generic `##selector` (applied to every page), and `cosmetic-domains.tsv`
is a table (domain TAB rules) for `domain##selector`; the plugin looks up the page's host and its parent domains. Both come from the same lists (`tools/convert-cosmetic.py`):

    python3 tools/convert-cosmetic.py filters easylist.txt easyprivacy.txt privacy.txt badware.txt filters.txt

Exception rules (`#@#`), extended uBO syntax (`:has-text`, `:upward`, scriptlets) and negated domains are skipped.
