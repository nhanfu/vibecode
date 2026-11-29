#!/usr/bin/env python3
"""Convert Adblock Plus / uBlock Origin network filters to WebKit content-blocker JSON.

usage: convert-filters.py OUTDIR NAME=LIST.txt[,LIST2.txt...] [NAME2=...]

WebKit accepts about 50,000 rules per compiled list. Each NAME is split into OUTDIR/NAME-0.json, NAME-1.json, ...
of at most 50,000 rules each, and OUTDIR/lists.txt names every part (one per line) for the plugin to load.

Converted: plain patterns, ||domain anchors, |start/end anchors, * and ^, @@ exceptions (ignore-previous-rules),
the options third-party and ~third-party, the resource types script, image, stylesheet, font, media,
xmlhttprequest, subdocument (mapped to WebKit types), and domain=a.com|~b.com (if-domain / unless-domain).
Skipped: cosmetic (##, #@#), regex (/.../), other options (redirect=, csp=, removeparam=, popup, ...), and
anything WebKit cannot express.
"""
import json
import re
import sys

TYPES = {
    "script": "script", "image": "image", "stylesheet": "style-sheet", "font": "font",
    "media": "media", "xmlhttprequest": "raw", "subdocument": "document",
}
SUPPORTED = set(TYPES) | {"third-party", "~third-party"}
CAP = 50000


def pattern_to_regex(p):
    out = []
    i = 0
    if p.startswith("||"):
        out.append(r"^[^:/?#]+://([^/?#]*\.)?")
        p = p[2:]
    elif p.startswith("|"):
        out.append("^")
        p = p[1:]
    end = False
    if p.endswith("|"):
        end = True
        p = p[:-1]
    while i < len(p):
        c = p[i]
        if c == "*":
            out.append(".*")
        elif c == "^":
            out.append(r"[^a-zA-Z0-9_.%-]")
        elif c in r".+?()[]{}\|$":
            out.append("\\" + c)
        else:
            out.append(c)
        i += 1
    if end:
        out.append("$")
    return "".join(out)


def convert(line):
    line = line.strip()
    if not line or line.startswith("!") or line.startswith("[") or "##" in line or "#@#" in line or "#?#" in line:
        return None, None
    exception = line.startswith("@@")
    if exception:
        line = line[2:]
    options = []
    if "$" in line and not line.startswith("/"):
        line, _, opt = line.rpartition("$")
        options = [o.strip() for o in opt.split(",") if o.strip()]
    if not line or line.startswith("/") and line.endswith("/"):
        return None, None
    domains = []
    for o in options:
        if o.startswith("domain="):
            domains = o[len("domain="):].split("|")
    if any(o not in SUPPORTED and not o.startswith("domain=") for o in options):
        return None, None
    trigger = {"url-filter": pattern_to_regex(line)}
    types = [TYPES[o] for o in options if o in TYPES]
    if types:
        trigger["resource-type"] = sorted(set(types))
    if "third-party" in options:
        trigger["load-type"] = ["third-party"]
    if "~third-party" in options:
        trigger["load-type"] = ["first-party"]
    if domains:
        allow = [d for d in domains if d and not d.startswith("~")]
        deny = [d[1:] for d in domains if d.startswith("~")]
        # WebKit: "*example.com" matches example.com and its subdomains, as ABP's domain= does
        if allow and not deny:
            trigger["if-domain"] = sorted({"*" + d for d in allow})
        elif deny and not allow:
            trigger["unless-domain"] = sorted({"*" + d for d in deny})
        elif allow:
            trigger["if-domain"] = sorted({"*" + d for d in allow})
            trigger["unless-domain"] = sorted({"*" + d for d in deny})
    action = {"type": "ignore-previous-rules"} if exception else {"type": "block"}
    return {"trigger": trigger, "action": action}, exception


def build(paths):
    rules, seen = [], set()
    # all rules, no cap: the caller splits them into lists of CAP rules
    for path in paths:
        with open(path, encoding="utf-8", errors="replace") as f:
            for line in f:
                rule, _ = convert(line)
                if rule is None:
                    continue
                key = json.dumps(rule, sort_keys=True)
                if key in seen:
                    continue
                seen.add(key)
                rules.append(rule)
    return rules


def main(argv):
    outdir = argv[1]
    parts = []
    for spec in argv[2:]:
        name, _, files = spec.partition("=")
        rules = build(files.split(","))
        for n, start in enumerate(range(0, len(rules), CAP)):
            part = f"{name}-{n}"
            path = f"{outdir}/{part}.json"
            with open(path, "w", encoding="utf-8") as f:
                json.dump(rules[start:start + CAP], f, separators=(",", ":"))
            parts.append(part)
            print(f"{len(rules[start:start + CAP])} rules written to {path}")
    with open(f"{outdir}/lists.txt", "w", encoding="utf-8") as f:
        f.write("\n".join(parts) + "\n")


if __name__ == "__main__":
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    main(sys.argv)
