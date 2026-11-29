#!/usr/bin/env bash
# Builds the whole VIBE CODE release: the app, then every plugin (dbx, vscode, ghostty, browser), and
# publishes the plugin archives to GitHub releases (nhanfu/vibecode).
#
#   scripts/release.sh
#
# DBX is not built here: its published archive (release dbx-v<version>) is downloaded, the same file the
# registry lists. Pass --build to build it from source instead.
#
# Flags:
#   --build       run each plugin's build.sh first, DBX included (long; browser downloads CEF)
#   --no-publish  build and package only: no GitHub release, no plugins/index.json change
#   --replace     upload over the asset of a release that already exists (same tag and version).
#                 Without it, a version whose release tag is taken is bumped (patch) in plugin.json first.
#
# Outputs (gitignored):
#   dist/vibe-code-linux-x64.tar.gz      the app: bin/vibe-ui, built with ReleaseFast, no plugins
#   dist/plugins/<id>-<version>-linux-x64.tar.gz   one plugin, plugin.json at the archive root
#
# Each plugin is one release tagged <id>-v<version>, the same as the existing dbx and vscode releases.
# A published plugin's url and sha256 go into plugins/index.json, which the app's Browse list reads.
# A release that already exists is left alone (its asset's digest goes into the index) unless --replace.
#
# Needs: zig 0.16, gcc, pkg-config, gtk4, webkitgtk-6.0 (app); tar, python3; gh, logged in (publishing).
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
PLUGINS="$ROOT/plugins"
NATIVE="$ROOT/native"
DIST="$ROOT/dist"
REPO="nhanfu/vibecode"
PLUGIN_IDS=(dbx vscode ghostty browser)

BUILD=0
PUBLISH=1
REPLACE=0

for arg in "$@"; do
  case "$arg" in
    --build) BUILD=1 ;;
    --no-publish) PUBLISH=0 ;;
    --replace) REPLACE=1 ;;
    -h|--help) sed -n '2,20p' "$0"; exit 0 ;;
    *) echo "unknown argument: $arg (the script builds everything; flags: --build --no-publish --replace)" >&2; exit 2 ;;
  esac
done

log() { echo "==> $*" >&2; }
die() { echo "release: $*" >&2; exit 1; }

# ---------------------------------------------------------------- the app
build_app() {
  local version name out
  version="$(sed -n 's/.*\.version = "\([^"]*\)".*/\1/p' "$NATIVE/build.zig.zon" | head -1)"
  [ -n "$version" ] || die "no version in native/build.zig.zon"
  name="vibe-code-linux-x64"
  out="$DIST/$name"
  log "building the app $version (ReleaseFast) into $out"
  (cd "$NATIVE" && zig build test >/dev/null)
  rm -rf "$out"
  (cd "$NATIVE" && zig build -Doptimize=ReleaseFast -p "$out")
  cp "$ROOT/resources/icon.png" "$out/vibe-code.png"
  tar -czf "$DIST/$name.tar.gz" -C "$out" bin vibe-code.png
  log "app: $DIST/$name.tar.gz"
  sha256sum "$DIST/$name.tar.gz"
}

# ---------------------------------------------------------------- the plugins
# Each prints the tar arguments for one plugin: -C <dir> then the entries to ship from it.
# Only what the app needs at run time: no sources, no build folders, no caches.
pack_args() {
  case "$1" in
    dbx)
      ARGS=(-C "$PLUGINS/dbx" plugin.json bin dist LICENSE-dbx) ;;
    vscode)
      ARGS=(-C "$PLUGINS/vscode" plugin.json server) ;;
    ghostty)
      ARGS=(-C "$PLUGINS/ghostty" plugin.json bin herdr src/vibe_plugin.h
            -C "$NATIVE/vendor/libghostty-vt" LICENSE) ;;
    browser)
      ARGS=(-C "$PLUGINS/browser" plugin.json bin) ;;
    *) die "no plugin named '$1' (dbx, vscode, ghostty, browser)" ;;
  esac
}

# A plugin's archive from its published release (<id>-v<version>), with no build: the file is downloaded into
# dist/plugins and its digest checked against plugins/index.json. Nothing is published or changed.
fetch_prebuilt() {
  local id="$1" version tag asset archive sha expected
  version="$(manifest "$id" version)"
  tag="$id-v$version"
  asset="$id-$version-linux-x64.tar.gz"
  archive="$DIST/plugins/$asset"
  mkdir -p "$DIST/plugins"
  log "$id $version: prebuilt archive from release $tag"
  gh release download "$tag" -R "$REPO" --pattern "$asset" --dir "$DIST/plugins" --clobber \
    || die "release $tag has no $asset: publish it first, or build the plugin with --build"
  sha="$(sha256sum "$archive" | cut -d' ' -f1)"
  expected="$(python3 -c 'import json,sys; m=json.load(open(sys.argv[1])); print(next(p["sha256"] for p in m["plugins"] if p["id"]==sys.argv[2]))' "$PLUGINS/index.json" "$id" 2>/dev/null || true)"
  echo "    sha256 $sha"
  if [ -n "$expected" ] && [ "$expected" != "$sha" ]; then
    die "$asset differs from plugins/index.json (index $expected)"
  fi
}

build_plugin() {
  log "building plugin $1 (its build.sh)"
  bash "$PLUGINS/$1/build.sh"
}

# The plugin's name, version and tag, read from its plugin.json.
manifest() { python3 -c 'import json,sys; m=json.load(open(sys.argv[1])); print(m[sys.argv[2]])' "$PLUGINS/$1/plugin.json" "$2"; }

# The browser's runtime, trimmed for the archive: libcef.so without its debug sections (they are most of
# its size), no locales but en-US, no desktop entry of this machine. Copied from the cache (symlinks followed).
STAGE="$DIST/stage"
stage_browser() {
  local src="$PLUGINS/browser" stage="$STAGE/browser" f name
  rm -rf "$stage"
  mkdir -p "$stage/bin/locales"
  cp "$src/plugin.json" "$stage/"
  for f in "$src"/bin/*; do
    name="$(basename "$f")"
    case "$name" in __pycache__|locales|*.desktop) continue ;; esac
    cp -RL "$f" "$stage/bin/"
  done
  cp -L "$src/bin/locales/en-US.pak" "$stage/bin/locales/"
  for f in "$stage"/bin/*.so; do
    objcopy --strip-debug "$f" "$f.tmp" && mv -f "$f.tmp" "$f"
  done
}

make_archive() { # id archive
  pack_args "$1"
  log "packaging $1: $2"
  if [ "$1" = browser ]; then
    stage_browser
    tar -czf "$2" -C "$STAGE/browser" plugin.json bin
    rm -rf "$STAGE/browser"
  else
    # -h: the plugin's files are followed if they are links
    tar -czhf "$2" --exclude='__pycache__' "${ARGS[@]}"
  fi
}

# The first version from plugin.json's, bumped in its patch number, whose release tag is free. Writes it
# back to plugin.json (the index and the archive name follow it). Only when publishing.
bump_version() {
  local id="$1" old version
  old="$(manifest "$id" version)"
  version="$old"
  while gh release view "$id-v$version" -R "$REPO" >/dev/null 2>&1; do
    version="$(python3 -c 'import sys; p = sys.argv[1].split("."); p[-1] = str(int(p[-1]) + 1); print(".".join(p))' "$version")"
  done
  if [ "$version" != "$old" ]; then
    python3 - "$PLUGINS/$id/plugin.json" "$old" "$version" <<'PY'
import re, sys
path, old, new = sys.argv[1:4]
text = open(path).read()
text, n = re.subn(r'("version":\s*")' + re.escape(old) + '"', lambda m: m.group(1) + new + '"', text, count=1)
assert n == 1, "no version field to bump"
open(path, "w").write(text)
PY
    log "$id: release $id-v$old exists, using $version"
  fi
  echo "$version"
}

publish_plugin() {
  local id="$1" version tag asset archive url sha remote
  if [ "$PUBLISH" -eq 1 ] && [ "$REPLACE" -eq 0 ]; then
    version="$(bump_version "$id")"
  else
    version="$(manifest "$id" version)"
  fi
  tag="$id-v$version"
  asset="$id-$version-linux-x64.tar.gz"
  archive="$DIST/plugins/$asset"
  mkdir -p "$DIST/plugins"

  make_archive "$id" "$archive"
  sha="$(sha256sum "$archive" | cut -d' ' -f1)"
  echo "    sha256 $sha"

  if [ "$PUBLISH" -eq 0 ]; then
    return 0
  fi

  url="https://github.com/$REPO/releases/download/$tag/$asset"
  if gh release view "$tag" -R "$REPO" >/dev/null 2>&1; then
    if [ "$REPLACE" -eq 1 ]; then
      log "replacing $asset in release $tag"
      gh release upload "$tag" "$archive" -R "$REPO" --clobber
    else
      # keep the release as it is; the index takes its digest, so the app checks the same file
      remote="$(gh release view "$tag" -R "$REPO" --json assets \
        -q ".assets[] | select(.name == \"$asset\") | .digest" || true)"
      [ -n "$remote" ] || die "release $tag exists without $asset: bump the version in plugins/$id/plugin.json, or pass --replace"
      sha="${remote#sha256:}"
      log "release $tag already exists: kept (sha256 $sha)"
      if [ "$sha" != "$(sha256sum "$archive" | cut -d' ' -f1)" ]; then
        echo "    note: the local archive differs from the published one; the index uses the published digest"
      fi
    fi
  else
    log "creating release $tag"
    gh release create "$tag" -R "$REPO" --title "$(manifest "$id" name) $version (linux x64)" \
      --notes "$(manifest "$id" name) $version plugin for VIBE CODE, built for Linux x86-64. Source and license: $(manifest "$id" homepage) ($(manifest "$id" license)). Install from the Plugins panel with this link, or from the registry."
    gh release upload "$tag" "$archive" -R "$REPO"
  fi

  update_index "$id" "$url" "$sha"
}

# Adds or replaces the plugin's entry in plugins/index.json (the registry the app's Browse list reads).
update_index() {
  python3 - "$PLUGINS/index.json" "$PLUGINS/$1/plugin.json" "$2" "$3" <<'PY'
import json, sys
index_path, manifest_path, url, sha = sys.argv[1:5]
manifest = json.load(open(manifest_path))
index = json.load(open(index_path))
entry = {
    "id": manifest["id"],
    "name": manifest["name"],
    "version": manifest["version"],
    "description": manifest["description"],
    "license": manifest.get("license", ""),
    "homepage": manifest.get("homepage", ""),
    "url": url,
    "sha256": sha,
    "minAppVersion": manifest.get("minAppVersion", "0.2.0"),
    "platforms": ["linux"],  # the archives are built for linux x86-64 only
}
plugins = index["plugins"]
for i, p in enumerate(plugins):
    if p["id"] == entry["id"]:
        plugins[i] = entry
        break
else:
    plugins.append(entry)
open(index_path, "w").write(json.dumps(index, indent=2, ensure_ascii=False) + "\n")
print("    plugins/index.json:", entry["id"], entry["version"])
PY
}

# ---------------------------------------------------------------- run
build_app
for id in "${PLUGIN_IDS[@]}"; do
  if [ "$id" = dbx ] && [ "$BUILD" -eq 0 ]; then
    fetch_prebuilt "$id"   # DBX is upstream's code: its published archive is used; --build builds it from source
    continue
  fi
  [ "$BUILD" -eq 1 ] && build_plugin "$id"
  publish_plugin "$id"
done
log "done"
