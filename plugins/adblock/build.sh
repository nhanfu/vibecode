#!/usr/bin/env bash
# Makes the filter lists the Browser reads (filters/): downloads the source lists and converts them with
# tools/filtergen.zig (see README.md). The generated files are not in git; release.sh runs this before it packs.
#
# The lists change every day, so a run downloads the current versions. VIBE_ADBLOCK_SOURCES=DIR uses the lists already
# in DIR (easylist.txt, easyprivacy.txt, privacy.txt, badware.txt, filters.txt) instead, for an offline build.
set -euo pipefail
cd "$(dirname "$0")"

SRC="$(mktemp -d)"
OUT="$(mktemp -d)"
trap 'rm -rf "$SRC" "$OUT"' EXIT

if [[ -n "${VIBE_ADBLOCK_SOURCES:-}" ]]; then
  for f in easylist.txt easyprivacy.txt privacy.txt badware.txt filters.txt; do
    cp "$VIBE_ADBLOCK_SOURCES/$f" "$SRC/$f"
  done
  echo "adblock: using the lists in $VIBE_ADBLOCK_SOURCES"
else
  get() { # get URL NAME: downloads one source list (the HTTP status must be 2xx)
    echo "adblock: downloading $2"
    curl -fL -sS --retry 3 --retry-delay 5 -o "$SRC/$2" "$1"
  }
  get https://easylist.to/easylist/easylist.txt easylist.txt
  get https://easylist.to/easylist/easyprivacy.txt easyprivacy.txt
  for f in privacy.txt badware.txt filters.txt; do
    get "https://ublockorigin.github.io/uAssets/filters/$f" "$f"
  done
fi

echo "adblock: converting"
zig run tools/filtergen.zig -- filters "$OUT" \
  "easyprivacy=$SRC/easyprivacy.txt" "easylist=$SRC/easylist.txt" "ublock=$SRC/privacy.txt,$SRC/badware.txt,$SRC/filters.txt"
zig run tools/filtergen.zig -- cosmetic "$OUT" \
  "$SRC/easylist.txt" "$SRC/easyprivacy.txt" "$SRC/privacy.txt" "$SRC/badware.txt" "$SRC/filters.txt"

# Replace the old lists in one step: no stale parts are left behind when a list gets shorter.
mkdir -p filters
rm -f filters/*.json filters/*.tsv filters/*.css filters/lists.txt
mv "$OUT"/* filters/
echo "adblock: $(ls filters | wc -l) files in filters/"
