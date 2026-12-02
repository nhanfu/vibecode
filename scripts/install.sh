#!/usr/bin/env bash
# Installs VIBE CODE for Linux x86-64: the app and every plugin in the registry.
#
#   scripts/install.sh                 the app from the newest release, then all plugins
#   scripts/install.sh --from-source   build the app from this checkout (needs zig 0.16, gtk4, webkitgtk-6.0)
#   scripts/install.sh --plugins-only  plugins only (the app is already installed)
#
# Also runs from the web:  curl -fsSL https://raw.githubusercontent.com/nhanfu/vibecode/develop/scripts/install.sh | bash
#
# Where things go (override with the environment):
#   PREFIX=$HOME/.local              the app: $PREFIX/share/vibe-code, and the command $PREFIX/bin/vibe-ui
#   STUDIO_USER_DATA=~/.config/TINJS Studio   plugins: <data>/plugins/<id>/ (the app's own user folder)
#
# The registry is the newest release's index.json (plugins/index.json at release time). A plugin's archive is
# checked against its sha256 before it is unpacked. Needs: curl, tar, sha256sum, python3.
set -euo pipefail

REPO="nhanfu/vibecode"
INDEX_URL="https://github.com/$REPO/releases/latest/download/index.json"
PREFIX="${PREFIX:-$HOME/.local}"
DATA="${STUDIO_USER_DATA:-${XDG_CONFIG_HOME:-$HOME/.config}/TINJS Studio}"
FROM_SOURCE=0
PLUGINS_ONLY=0

while [ $# -gt 0 ]; do
  case "$1" in
    --from-source) FROM_SOURCE=1 ;;
    --plugins-only) PLUGINS_ONLY=1 ;;
    -h|--help) sed -n '2,14p' "$0"; exit 0 ;;
    *) echo "unknown argument: $1" >&2; exit 2 ;;
  esac
  shift
done

log() { echo "==> $*"; }
die() { echo "install: $*" >&2; exit 1; }

for tool in curl tar sha256sum python3; do
  command -v "$tool" >/dev/null || die "$tool is needed"
done

TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT

# download URL SHA256 DEST: fetches one archive and checks its digest
download() {
  log "downloading $(basename "$1")"
  curl -fL -sS --retry 3 --retry-delay 3 -o "$3" "$1"
  if [ -n "$2" ]; then
    echo "$2  $3" | sha256sum -c --quiet - || die "sha256 mismatch for $(basename "$1")"
  fi
}

# ---------------------------------------------------------------- the registry
download "$INDEX_URL" "" "$TMP/index.json"

# Lines of "kind id url sha256 version": the app (if the index has one) and every plugin with an archive, nested ones
# included. A placeholder parent with no url is skipped.
ITEMS="$(python3 -I - "$TMP/index.json" <<'PY'
import json, sys
index = json.load(open(sys.argv[1]))
def walk(entries):
    for e in entries:
        if e.get("url"):
            print("plugin", e["id"], e["url"], e.get("sha256", ""), e.get("version", ""))
        walk(e.get("plugins", []))
walk(index.get("plugins", []))
app = index.get("app")
if app and app.get("url"):
    print("app", "vibe-code", app["url"], app.get("sha256", ""), app.get("version", ""))
PY
)"

# ---------------------------------------------------------------- the app
if [ "$PLUGINS_ONLY" -eq 0 ]; then
  if [ "$FROM_SOURCE" -eq 1 ]; then
    ROOT="$(cd "$(dirname "$0")/.." && pwd)"
    [ -f "$ROOT/native/build.zig" ] || die "--from-source needs the repository checkout (this script is not in one)"
    log "building the app from $ROOT"
    (cd "$ROOT/native" && zig build -Doptimize=ReleaseFast -p "$TMP/app")
    APP_DIR="$TMP/app"
  else
    APP_LINE="$(printf '%s\n' "$ITEMS" | awk '$1 == "app" { print; exit }')"
    [ -n "$APP_LINE" ] || die "the newest release has no app archive yet: use --from-source (or --plugins-only)"
    read -r _ _ APP_URL APP_SHA APP_VERSION <<<"$APP_LINE"
    download "$APP_URL" "$APP_SHA" "$TMP/app.tar.gz"
    mkdir -p "$TMP/app" && tar -xzf "$TMP/app.tar.gz" -C "$TMP/app"
    APP_DIR="$TMP/app"
    log "app $APP_VERSION"
  fi
  [ -x "$APP_DIR/bin/vibe-ui" ] || die "no bin/vibe-ui in the app archive"
  mkdir -p "$PREFIX/share/vibe-code" "$PREFIX/bin"
  rm -rf "$PREFIX/share/vibe-code/bin"
  cp -R "$APP_DIR/bin" "$PREFIX/share/vibe-code/"
  [ -f "$APP_DIR/vibe-code.png" ] && cp "$APP_DIR/vibe-code.png" "$PREFIX/share/vibe-code/"
  ln -sf "$PREFIX/share/vibe-code/bin/vibe-ui" "$PREFIX/bin/vibe-ui"
  log "installed the app: $PREFIX/bin/vibe-ui"
fi

# ---------------------------------------------------------------- the plugins
mkdir -p "$DATA/plugins"
printf '%s\n' "$ITEMS" | while read -r kind id url sha version; do
  [ "$kind" = plugin ] || continue
  dir="$TMP/plugin-$id"
  mkdir -p "$dir"
  download "$url" "$sha" "$dir/archive.tar.gz"
  rm -rf "$DATA/plugins/$id"
  mkdir -p "$DATA/plugins/$id"
  tar -xzf "$dir/archive.tar.gz" -C "$DATA/plugins/$id"
  log "installed plugin $id ${version}"
done

log "done. Start the app with: vibe-ui"
case ":$PATH:" in *":$PREFIX/bin:"*) ;; *) echo "note: $PREFIX/bin is not on your PATH" ;; esac
