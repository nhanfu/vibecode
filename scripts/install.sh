#!/bin/sh
# Installs VIBE CODE for Linux x86-64. It installs the shell first, then the shell installs its plugins:
#   1. the app (from the newest release's index.json), its command and its launcher icon
#   2. `vibe-ui --install-plugins`: the shell reads its registry and installs every plugin on it
#
#   curl -fsSL https://github.com/nhanfu/vibecode/releases/latest/download/install.sh | sh
#
# Options (when piped, put them after "sh -s --"):
#   --beta            the newest beta (a prerelease tagged v<X.Y.Z>-beta.<N>) instead of the prod release
#   --plugins-only    skip the app; only run `vibe-ui --install-plugins` (the app must be installed)
#   --from-source     build the app from a checkout of this repository (zig 0.16, gtk4, webkitgtk-6.0)
#   --help
#
# Environment:
#   PREFIX            the app goes to $PREFIX/share/vibe-code, the command to $PREFIX/bin/vibe-ui (default ~/.local)
#   STUDIO_USER_DATA  the app's data folder (default ~/.config/TINJS Studio); plugins go to <data>/plugins/<id>/
#   VIBE_INDEX_URL    the index.json the app is taken from (default: the prod or beta release's)
#   VIBE_REGISTRY     the registry the shell installs plugins from (default: the same index.json)
#
# Needs curl, tar, sha256sum and awk.
set -eu

PREFIX="${PREFIX:-$HOME/.local}"
DATA="${STUDIO_USER_DATA:-${XDG_CONFIG_HOME:-$HOME/.config}/TINJS Studio}"
PLUGINS_ONLY=0
FROM_SOURCE=0
BETA=0

while [ $# -gt 0 ]; do
  case "$1" in
    --plugins-only) PLUGINS_ONLY=1 ;;
    --from-source) FROM_SOURCE=1 ;;
    --beta) BETA=1 ;;
    -h|--help) sed -n '2,20p' "$0" 2>/dev/null || echo "usage: install.sh [--beta] [--plugins-only] [--from-source]"; exit 0 ;;
    *) echo "install: unknown option $1" >&2; exit 2 ;;
  esac
  shift
done

log() { echo "==> $*"; }
die() { echo "install: $*" >&2; exit 1; }

for tool in curl tar sha256sum awk; do
  command -v "$tool" >/dev/null 2>&1 || die "$tool is needed"
done

TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT

# download URL SHA256 DEST: fetches one file; a non-empty SHA256 must match it
download() {
  log "downloading $(basename "$1")"
  curl -fL -sS --retry 3 --retry-delay 3 -o "$3" "$1" || die "could not download $1"
  if [ -n "$2" ]; then
    echo "$2  $3" | sha256sum -c --quiet - >/dev/null 2>&1 || die "sha256 mismatch for $(basename "$1")"
  fi
}

# ---------------------------------------------------------------- which release
if [ "$BETA" -eq 1 ]; then
  # the newest prerelease whose tag is a beta (v<X.Y.Z>-beta.<N>); the API lists the newest first, and its
  # fields come in the order tag_name, then prerelease
  curl -fsSL "https://api.github.com/repos/nhanfu/vibecode/releases?per_page=30" -o "$TMP/releases.json" \
    || die "could not list the releases"
  BETA_TAG="$(awk -F'"' '
    /"tag_name":/ { tag = $4 }
    /"prerelease": true/ { if (tag ~ /-beta\./) { print tag; exit } }
  ' "$TMP/releases.json")"
  [ -n "$BETA_TAG" ] || die "no beta release yet"
  log "beta $BETA_TAG"
  DEFAULT_INDEX="https://github.com/nhanfu/vibecode/releases/download/$BETA_TAG/index.json"
else
  DEFAULT_INDEX="https://github.com/nhanfu/vibecode/releases/latest/download/index.json"
fi
INDEX_URL="${VIBE_INDEX_URL:-$DEFAULT_INDEX}"
REGISTRY="${VIBE_REGISTRY:-$DEFAULT_INDEX}"

# ---------------------------------------------------------------- the app
if [ "$PLUGINS_ONLY" -eq 0 ]; then
  if [ "$FROM_SOURCE" -eq 1 ]; then
    ROOT="$(cd "$(dirname "$0")/.." && pwd)"
    [ -f "$0" ] && [ -f "$ROOT/native/build.zig" ] || die "--from-source needs the repository (run scripts/install.sh from a checkout)"
    command -v zig >/dev/null 2>&1 || die "--from-source needs zig 0.16"
    log "building the app from $ROOT"
    (cd "$ROOT/native" && zig build -Doptimize=ReleaseFast -p "$TMP/app")
    APP_DIR="$TMP/app"
    ICON_SRC="$ROOT/resources/icon.png"
  else
    download "$INDEX_URL" "" "$TMP/index.json"
    # the app's entry: its url, sha256 and version, in that order in the file (scripts/release.sh writes it)
    APP_LINE="$(awk '
      function val(line, s) { s = line; sub(/^[^:]*: "/, "", s); sub(/",?$/, "", s); return s }
      /^  "app": \{/ { inapp = 1; next }
      /^  \}/ { inapp = 0 }
      inapp && /^ *"url": "/ { url = val($0) }
      inapp && /^ *"sha256": "/ { sha = val($0) }
      inapp && /^ *"version": "/ { ver = val($0) }
      END { if (url != "") print url, sha, ver }
    ' "$TMP/index.json")"
    [ -n "$APP_LINE" ] || die "that release has no app archive: use --from-source, or --plugins-only for plugins"
    set -- $APP_LINE
    APP_URL="$1"; APP_SHA="$2"; APP_VERSION="$3"
    download "$APP_URL" "$APP_SHA" "$TMP/app.tar.gz"
    mkdir -p "$TMP/app"
    tar -xzf "$TMP/app.tar.gz" -C "$TMP/app"
    APP_DIR="$TMP/app"
    ICON_SRC="$APP_DIR/vibe-code.png"
    log "app $APP_VERSION"
  fi
  [ -x "$APP_DIR/bin/vibe-ui" ] || die "no bin/vibe-ui in the app archive"
  mkdir -p "$PREFIX/share/vibe-code" "$PREFIX/bin"
  rm -rf "$PREFIX/share/vibe-code/bin"
  cp -R "$APP_DIR/bin" "$PREFIX/share/vibe-code/"
  if [ -f "$APP_DIR/vibe-code.png" ]; then cp "$APP_DIR/vibe-code.png" "$PREFIX/share/vibe-code/"; fi
  ln -sf "$PREFIX/share/vibe-code/bin/vibe-ui" "$PREFIX/bin/vibe-ui"
  log "installed the app: $PREFIX/bin/vibe-ui"

  # The launcher and dock icon: the release's icon in the icon theme, and a desktop entry whose name is the app's
  # GTK application id (vn.tinjs.vibecode.ui), so the window and the launcher share the icon.
  if [ -f "$ICON_SRC" ]; then
    mkdir -p "$PREFIX/share/icons/hicolor/256x256/apps" "$PREFIX/share/applications"
    cp "$ICON_SRC" "$PREFIX/share/icons/hicolor/256x256/apps/vibe-code.png"
    cat > "$PREFIX/share/applications/vn.tinjs.vibecode.ui.desktop" <<EOF
[Desktop Entry]
Type=Application
Name=VIBE CODE
Comment=Plugin workspace: terminal, browser, database and VS Code panels
Exec=$PREFIX/bin/vibe-ui %U
Icon=vibe-code
Terminal=false
Categories=Development;Network;WebBrowser;
StartupNotify=true
StartupWMClass=vibe-ui
EOF
    if command -v update-desktop-database >/dev/null 2>&1; then update-desktop-database "$PREFIX/share/applications" >/dev/null 2>&1 || true; fi
    if command -v gtk-update-icon-cache >/dev/null 2>&1; then gtk-update-icon-cache -q -t "$PREFIX/share/icons/hicolor" >/dev/null 2>&1 || true; fi
    log "installed the launcher icon and desktop entry (vn.tinjs.vibecode.ui.desktop)"
  fi
fi

# ---------------------------------------------------------------- the plugins, installed by the shell
[ -x "$PREFIX/bin/vibe-ui" ] || die "the app is not installed at $PREFIX/bin/vibe-ui"
log "installing the plugins (from $REGISTRY)"
if ! STUDIO_USER_DATA="$DATA" VIBE_REGISTRY="$REGISTRY" "$PREFIX/bin/vibe-ui" --install-plugins; then
  die "some plugins did not install (see above); run vibe-ui --install-plugins again"
fi

log "done"
case ":$PATH:" in
  *":$PREFIX/bin:"*) echo "Start VIBE CODE with: vibe-ui" ;;
  *) echo "Start VIBE CODE with: $PREFIX/bin/vibe-ui (add $PREFIX/bin to your PATH to run it as vibe-ui)" ;;
esac
