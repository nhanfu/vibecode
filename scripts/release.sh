#!/usr/bin/env bash
# Releases VIBE CODE. One tag makes one GitHub release that holds every artifact of that version.
#
#   prod  v<X.Y.Z>            e.g. v0.3.0. A normal release: GitHub's "Latest", so releases/latest/download/... works.
#   beta  v<X.Y.Z>-beta.<N>   e.g. v0.3.0-beta.1. A prerelease: never "Latest"; installed with install.sh --beta.
#
# The tag's version must match: the app's version (native/build.zig.zon) and each plugin's (plugin.json) are the
# versions in the archive names. Bump them in the commit you tag.
#
# Only what changed is built and uploaded. A plugin that is not in --only keeps the URL it has in plugins/index.json,
# so the index can point at archives of several releases. Keep those releases.
#
#   scripts/release.sh --tag v0.3.0 --only browser,adblock --app     build and publish the changed artifacts
#   scripts/release.sh --only browser --no-publish                   build and package locally, publish nothing
#
# Flags:
#   --tag TAG       the release to publish to: v<X.Y.Z> (prod) or v<X.Y.Z>-beta.<N> (beta). Required to publish.
#   --only IDS      plugins to build and publish, comma separated (dbx, vscode, ghostty, browser, adblock)
#   --app           build the app and publish it (its archive and the index's "app" entry)
#   --build         build DBX from source too (by default DBX's archive from its existing release is used)
#   --no-publish    build and package only: no release, and plugins/index.json is not changed
#
# Every release also gets plugins/index.json (the registry) and scripts/install.sh, so the installer's URLs work.
# plugins/index.json changes in this checkout: commit it with the tag's commit.
#
# Outputs (gitignored): dist/vibe-code-linux-x64.tar.gz, dist/vibe-code-windows-x64.zip and
# dist/plugins/<id>-<version>-linux-x64.tar.gz
#
# Needs: zig 0.16, gcc, pkg-config, gtk4, webkitgtk-6.0 (Linux app); tar, python3; gh, logged in (publishing).
# The Windows shell needs only zig 0.16 (it is cross-compiled).
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
PLUGINS="$ROOT/plugins"
NATIVE="$ROOT/native"
DIST="$ROOT/dist"
STAGE="$DIST/stage"
REPO="nhanfu/vibecode"
ALL_PLUGINS=(dbx vscode ghostty browser adblock)

TAG=""
ONLY=""
APP=0
BUILD=0
PUBLISH=1

while [ $# -gt 0 ]; do
  case "$1" in
    --tag) [ $# -ge 2 ] || { echo "--tag needs a tag" >&2; exit 2; }; TAG="$2"; shift ;;
    --tag=*) TAG="${1#--tag=}" ;;
    --only) [ $# -ge 2 ] || { echo "--only needs plugin ids" >&2; exit 2; }; ONLY="$2"; shift ;;
    --only=*) ONLY="${1#--only=}" ;;
    --app) APP=1 ;;
    --build) BUILD=1 ;;
    --no-publish) PUBLISH=0 ;;
    -h|--help) sed -n '2,27p' "$0"; exit 0 ;;
    *) echo "unknown argument: $1" >&2; exit 2 ;;
  esac
  shift
done

log() { echo "==> $*" >&2; }
die() { echo "release: $*" >&2; exit 1; }

# ---------------------------------------------------------------- checks
ONLY="${ONLY//,/ }"
for id in $ONLY; do
  case " ${ALL_PLUGINS[*]} " in *" $id "*) ;; *) die "no plugin named '$id' (${ALL_PLUGINS[*]})" ;; esac
done
if [ "$PUBLISH" -eq 1 ]; then
  [ -n "$TAG" ] || die "publishing needs --tag v<X.Y.Z> (prod) or v<X.Y.Z>-beta.<N> (beta); or pass --no-publish"
  [[ "$TAG" =~ ^v[0-9]+\.[0-9]+\.[0-9]+(-beta\.[0-9]+)?$ ]] || die "tag '$TAG' is not v<X.Y.Z> or v<X.Y.Z>-beta.<N>"
  [ -n "$ONLY" ] || [ "$APP" -eq 1 ] || die "nothing to publish: pass --app and/or --only"
fi
[ -n "$ONLY" ] || [ "$APP" -eq 1 ] || die "nothing to do: pass --app and/or --only"

prerelease() { case "$TAG" in *-beta.*) echo 1 ;; *) echo 0 ;; esac; }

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
  # A portable CPU level, not the build machine's: the default is "native", and a binary built on a CI runner can use
  # instructions that a user's CPU lacks (it died with "Illegal instruction"). x86_64_v2: SSE4.2 and POPCNT, any x86-64
  # CPU since 2009.
  (cd "$NATIVE" && zig build -Doptimize=ReleaseFast -Dcpu=x86_64_v2 -p "$out")
  cp "$ROOT/resources/icon.png" "$out/vibe-code.png"
  tar -czf "$DIST/$name.tar.gz" -C "$out" bin vibe-code.png
  log "app: $DIST/$name.tar.gz"
  sha256sum "$DIST/$name.tar.gz"
}

# The Windows shell: vibe-ui.exe and WebView2Loader.dll, cross-compiled here (no Windows machine needed). It has no
# plugins yet (they are built for Linux), so its archive is the shell alone; it is listed as the index's "app_windows".
build_app_windows() {
  local out="$DIST/vibe-code-windows-x64" zip="$DIST/vibe-code-windows-x64.zip"
  log "building the Windows shell into $out"
  rm -rf "$out" "$zip"
  (cd "$NATIVE" && zig build win-ui -Doptimize=ReleaseFast -p "$out")
  python3 - "$out/win" "$zip" <<'PY'
import os, sys, zipfile
src, dst = sys.argv[1:3]
with zipfile.ZipFile(dst, "w", zipfile.ZIP_DEFLATED) as z:
    for name in ("vibe-ui.exe", "WebView2Loader.dll"):
        z.write(os.path.join(src, name), name)
PY
  log "app (Windows): $zip"
  sha256sum "$zip"
}

# The app's archives go into the release: the index's "app" entry (Linux) and "app_windows" point at them.
add_app() {
  local version archive sha url base zip wsha wurl
  build_app
  build_app_windows
  version="$(sed -n 's/.*\.version = "\([^"]*\)".*/\1/p' "$NATIVE/build.zig.zon" | head -1)"
  base="${TAG%-beta.*}"
  if [ "$PUBLISH" -eq 1 ] && [ "$base" != "v$version" ]; then
    die "the app is version $version (native/build.zig.zon) but the tag is $TAG"
  fi
  archive="$DIST/vibe-code-linux-x64.tar.gz"
  sha="$(sha256sum "$archive" | cut -d' ' -f1)"
  url="https://github.com/$REPO/releases/download/$TAG/vibe-code-linux-x64.tar.gz"
  zip="$DIST/vibe-code-windows-x64.zip"
  wsha="$(sha256sum "$zip" | cut -d' ' -f1)"
  wurl="https://github.com/$REPO/releases/download/$TAG/vibe-code-windows-x64.zip"
  if [ "$PUBLISH" -eq 1 ]; then
    python3 - "$PLUGINS/index.json" "$version" "$url" "$sha" "$wurl" "$wsha" <<'PY'
import json, sys
path, version, url, sha, wurl, wsha = sys.argv[1:7]
index = json.load(open(path))
index["app"] = {"version": version, "url": url, "sha256": sha}
index["app_windows"] = {"version": version, "url": wurl, "sha256": wsha}
open(path, "w").write(json.dumps(index, indent=2, ensure_ascii=False) + "\n")
PY
    UPLOADS+=("$archive" "$zip")
  fi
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
    adblock)
      ARGS=(-C "$PLUGINS/adblock" plugin.json README.md filters) ;;
    *) die "no plugin named '$1'" ;;
  esac
}

# The plugin's name, version and so on, read from its plugin.json.
manifest() { python3 -c 'import json,sys; m=json.load(open(sys.argv[1])); print(m[sys.argv[2]])' "$PLUGINS/$1/plugin.json" "$2"; }

build_plugin() {
  log "building plugin $1 (its build.sh)"
  bash "$PLUGINS/$1/build.sh"
}

# DBX is upstream's code: its archive from its existing release (dbx-v<version>), checked against the index.
fetch_prebuilt() {
  local id="$1" version tag asset archive sha expected
  version="$(manifest "$id" version)"
  tag="$id-v$version"
  asset="$id-$version-linux-x64.tar.gz"
  archive="$DIST/plugins/$asset"
  mkdir -p "$DIST/plugins"
  log "$id $version: prebuilt archive from release $tag"
  gh release download "$tag" -R "$REPO" --pattern "$asset" --dir "$DIST/plugins" --clobber \
    || die "release $tag has no $asset: build it with --build"
  sha="$(sha256sum "$archive" | cut -d' ' -f1)"
  expected="$(python3 -c 'import json,sys; m=json.load(open(sys.argv[1])); print(next((p["sha256"] for p in m["plugins"] if p["id"]==sys.argv[2]), ""))' "$PLUGINS/index.json" "$id" 2>/dev/null || true)"
  if [ -n "$expected" ] && [ "$expected" != "$sha" ]; then
    die "$asset differs from plugins/index.json (index $expected)"
  fi
}

# The browser's runtime, trimmed for the archive: libcef.so without its debug sections (they are most of
# its size), no locales but en-US, no desktop entry of this machine. Copied from the cache (symlinks followed).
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
  cp -RL "$src/icons" "$stage/"   # the GTK icon theme the Browser adds to its search path (plugin.c)
  for f in "$stage"/bin/*.so; do
    objcopy --strip-debug "$f" "$f.tmp" && mv -f "$f.tmp" "$f"
  done
}

make_archive() { # id archive
  pack_args "$1"
  log "packaging $1: $2"
  if [ "$1" = browser ]; then
    stage_browser
    tar -czf "$2" -C "$STAGE/browser" plugin.json bin icons
    rm -rf "$STAGE/browser"
  else
    # -h: the plugin's files are followed if they are links
    tar -czhf "$2" --exclude='__pycache__' "${ARGS[@]}"
  fi
}

# Sets the plugin's entry in plugins/index.json to this archive's URL and digest. A plugin with a "parent" in its
# plugin.json is listed under the parent's "plugins" (nested); the parent is kept as a placeholder (no url) when it
# has not been published, so its nested plugins can be offered before it is.
update_index() {
  python3 - "$PLUGINS/index.json" "$PLUGINS/$1/plugin.json" "$2" "$3" "$PLUGINS" <<'PY'
import json, os, sys
index_path, manifest_path, url, sha, plugins_dir = sys.argv[1:6]
manifest = json.load(open(manifest_path))
index = json.load(open(index_path))

def entry_of(m, url, sha):
    return {
        "id": m["id"],
        "name": m["name"],
        "version": m["version"],
        "description": m["description"],
        "license": m.get("license", ""),
        "homepage": m.get("homepage", ""),
        "url": url,
        "sha256": sha,
        "minAppVersion": m.get("minAppVersion", "0.2.0"),
        "platforms": ["linux"],  # the archives are built for linux x86-64 only
    }

def put(plugins, entry):
    # keeps what the entry nests (its "plugins") when the entry is replaced
    for i, p in enumerate(plugins):
        if p["id"] == entry["id"]:
            if "plugins" in p and "plugins" not in entry:
                entry["plugins"] = p["plugins"]
            plugins[i] = entry
            return
    plugins.append(entry)

parent = manifest.get("parent")
entry = entry_of(manifest, url, sha)
top = index["plugins"]
if parent:
    # the nested plugin leaves the top level (where an older index may have it)
    top[:] = [p for p in top if p["id"] != entry["id"]]
    holder = next((p for p in top if p["id"] == parent), None)
    if holder is None:
        parent_manifest = json.load(open(os.path.join(plugins_dir, parent, "plugin.json")))
        holder = entry_of(parent_manifest, "", "")
        holder["plugins"] = []
        top.append(holder)
    holder.setdefault("plugins", [])
    put(holder["plugins"], entry)
    where = parent + " > " + entry["id"]
else:
    put(top, entry)
    where = entry["id"]
open(index_path, "w").write(json.dumps(index, indent=2, ensure_ascii=False) + "\n")
print("    plugins/index.json:", where, entry["version"])
PY
}

add_plugin() {
  local id="$1" version asset archive sha url
  version="$(manifest "$id" version)"
  asset="$id-$version-linux-x64.tar.gz"
  archive="$DIST/plugins/$asset"
  mkdir -p "$DIST/plugins"
  if [ "$id" = dbx ] && [ "$BUILD" -eq 0 ]; then
    fetch_prebuilt "$id"
  else
    build_plugin "$id"
    make_archive "$id" "$archive"
  fi
  sha="$(sha256sum "$archive" | cut -d' ' -f1)"
  echo "    sha256 $sha"
  if [ "$PUBLISH" -eq 1 ]; then
    url="https://github.com/$REPO/releases/download/$TAG/$asset"
    update_index "$id" "$url" "$sha"
    UPLOADS+=("$archive")
  fi
}

# ---------------------------------------------------------------- the release
# Creates the tag's release when it is missing (a prerelease for a beta), then uploads every archive of this run,
# plugins/index.json and scripts/install.sh. An existing asset with the same name is replaced.
publish_release() {
  local flags=()
  if ! gh release view "$TAG" -R "$REPO" >/dev/null 2>&1; then
    [ "$(prerelease)" -eq 1 ] && flags+=(--prerelease)
    log "creating release $TAG"
    gh release create "$TAG" -R "$REPO" --title "VIBE CODE $TAG" "${flags[@]}" \
      --notes "VIBE CODE $TAG: the app for Linux x86-64 and Windows x86-64, the plugins that changed (Linux), the registry (index.json) and the installers (install.sh, install.ps1)."
  fi
  log "uploading ${#UPLOADS[@]} archive(s), index.json, install.sh and install.ps1 to $TAG"
  gh release upload "$TAG" "${UPLOADS[@]}" "$PLUGINS/index.json" "$ROOT/scripts/install.sh" "$ROOT/scripts/install.ps1" -R "$REPO" --clobber
}

# ---------------------------------------------------------------- run
UPLOADS=()
[ "$APP" -eq 1 ] && add_app
for id in $ONLY; do add_plugin "$id"; done
if [ "$PUBLISH" -eq 1 ]; then
  publish_release
  if [ "$(prerelease)" -eq 1 ]; then log "published $TAG as a beta (prerelease)"; else log "published $TAG as prod (latest)"; fi
fi
log "done"
