#!/usr/bin/env python3
"""Convert element-hiding (cosmetic) filters to WebKit-usable CSS and a per-domain table.

usage: convert-cosmetic.py OUTDIR LIST.txt [LIST.txt ...]

Writes:
  OUTDIR/cosmetic-generic.css   one rule per selector: "SEL{display:none!important}" for rules without a domain
  OUTDIR/cosmetic-domains.tsv   one line per domain: "domain<TAB>CSS rules"; the plugin looks up the page's host

Each selector is its own CSS rule, so one invalid selector only drops its own rule (WebKit drops a whole rule
with a bad selector list). Extended uBO syntax (:has-text, :upward, :xpath, :matches-css, scriptlet +js, ...) is
not CSS and is skipped, as are exception rules (#@#) and negated domains (~domain##).
"""
import json
import re
import sys

BAD = re.compile(r"[{}\\\n\r]|:(has-text|upward|xpath|matches-css|matches-path|others|min-width|max-width|"
                 r"style|remove|remove-attr|remove-class|nth-ancestor|-abp-|matches-attr|watch-attr|has)\(|\+js\(|\^")


def selectors(paths):
    generic, per_domain = [], {}
    seen_g, seen_d = set(), {}
    for path in paths:  # noqa
        with open(path, encoding="utf-8", errors="replace") as f:
            for line in f:
                s = line.strip()
                if not s or s.startswith("!") or s.startswith("[") or "##" not in s or "#@#" in s:
                    continue
                pre, _, sel = s.partition("##")
                sel = sel.strip()
                if not sel or BAD.search(sel) or sel.startswith("+"):
                    continue
                if not pre:
                    if sel not in seen_g:
                        seen_g.add(sel)
                        generic.append(sel)
                    continue
                for d in pre.split(","):
                    d = d.strip().lower()
                    if not d or d.startswith("~") or "*" in d or "/" in d:
                        continue
                    seen_d.setdefault(d, set())
                    if sel not in seen_d[d]:
                        seen_d[d].add(sel)
                        per_domain.setdefault(d, []).append(sel)
    return generic, per_domain


def main(argv):
    outdir = argv[1]
    generic, per_domain = selectors(argv[2:])
    with open(f"{outdir}/cosmetic-generic.css", "w", encoding="utf-8") as f:
        for sel in generic:
            f.write(f"{sel}{{display:none!important}}\n")
    table = {d: "".join(f"{sel}{{display:none!important}}" for sel in sels) for d, sels in per_domain.items()}
    with open(f"{outdir}/cosmetic-domains.tsv", "w", encoding="utf-8") as f:
        for d, css in sorted(table.items()):
            f.write(f"{d}\t{css}\n")
    print(f"generic selectors: {len(generic)}; domains: {len(table)}; "
          f"domain selectors: {sum(len(v) for v in per_domain.values())}")


if __name__ == "__main__":
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    main(sys.argv)
