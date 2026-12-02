#!/usr/bin/env bash
# Builds the Browser plugin (Chromium through CEF 149, with H.264 and AAC; see src/engine.h). Outputs in bin/:
#   libvibe-browser.so   the native library the app loads into its process (plugin.json "native.library")
#   vibe-browser-helper  the CEF subprocess executable (copied, not linked: CEF needs a real file)
#   CEF runtime          symlinks to the cached runtime (libcef.so, .pak, icudtl.dat, locales/, EGL, ...)
# Environment: VIBE_CEF_DIR  use this extracted runtime folder (must contain Release/libcef.so), no download
#              VIBE_CEF_CACHE  cache base folder (default $XDG_CACHE_HOME/vibe-browser-cef or ~/.cache/vibe-browser-cef)
#              VIBE_CEF_URL, VIBE_CEF_SHA256  override the archive (testing only)
set -euo pipefail
cd "$(dirname "$0")"

# CEF 149 from the cef-vaapi project (an Arch package: CEF with VAAPI and the proprietary codecs, H.264 and AAC, that the
# standard CEF builds leave out). CEF 149 needs C++20, and its libcef.so needs libminizip.so.1 (Ubuntu package
# libminizip1t64, pinned below). The runtime is laid out here as Release/, Resources/, include/, libcef_dll/ and the
# wrapper library, which this script builds once into the cache.
CEF_NAME="149.0.6-1"
CEF_ARCHIVE="cef-vaapi-${CEF_NAME}-x86_64.pkg.tar.zst"
CEF_URL="${VIBE_CEF_URL:-https://github.com/bnema/cef-vaapi/releases/download/cef-vaapi-v${CEF_NAME}/${CEF_ARCHIVE}}"
CEF_SHA256="${VIBE_CEF_SHA256:-a8002e484cef536ccf505ca462ab98d4b44061cccca1c6e772343e6ad341991c}"
MINIZIP_URL="http://archive.ubuntu.com/ubuntu/pool/universe/z/zlib/libminizip1t64_1.3.dfsg%2breally1.3.1-1ubuntu3.2_amd64.deb"
MINIZIP_SHA256="b596c5ffa1f5ecf1c63d6389ee35cabab3ad7531d215be87ee07c3727dd18977"
CACHE_BASE="${VIBE_CEF_CACHE:-${XDG_CACHE_HOME:-$HOME/.cache}/vibe-browser-cef}"
CEF_DIR="${VIBE_CEF_DIR:-$CACHE_BASE/$CEF_NAME}"

# Downloads $1 into $3 (resumable) and checks its sha256 $2.
fetch_file() {
  local url="$1" sha="$2" dest="$3"
  if [[ ! -f "$dest" ]]; then
    echo "Downloading $(basename "$dest")"
    curl -fL -sS --retry 3 --retry-delay 5 -C - -o "$dest.part" "$url"
    mv -f "$dest.part" "$dest"
  fi
  if ! echo "$sha  $dest" | sha256sum -c --quiet -; then
    rm -f "$dest"
    echo "error: sha256 mismatch for $(basename "$dest") (removed; run again to download)" >&2
    exit 1
  fi
}

fetch_runtime() {
  local archive="$CACHE_BASE/$CEF_ARCHIVE" minizip="$CACHE_BASE/libminizip1t64.deb" tmp objs
  command -v zstd >/dev/null || { echo "error: zstd is needed to unpack the CEF package" >&2; exit 1; }
  command -v dpkg-deb >/dev/null || { echo "error: dpkg-deb is needed to unpack libminizip" >&2; exit 1; }
  mkdir -p "$CACHE_BASE"
  fetch_file "$CEF_URL" "$CEF_SHA256" "$archive"
  fetch_file "$MINIZIP_URL" "$MINIZIP_SHA256" "$minizip"

  echo "Unpacking CEF runtime $CEF_NAME and building its C++ wrapper (once)"
  tmp="$(mktemp -d "$CACHE_BASE/extract.XXXXXX")"
  chmod 755 "$tmp"
  tar --zstd -xf "$archive" -C "$tmp" usr/lib/cef usr/include/cef/include usr/src/cef/libcef_dll
  mkdir -p "$tmp/Release" "$tmp/Resources" "$tmp/libcef_dll_wrapper"
  for f in "$tmp"/usr/lib/cef/*; do
    case "$(basename "$f")" in
      *.pak|icudtl.dat|locales) mv "$f" "$tmp/Resources/" ;;
      *) mv "$f" "$tmp/Release/" ;;
    esac
  done
  mv "$tmp/usr/include/cef/include" "$tmp/include"
  mv "$tmp/usr/src/cef/libcef_dll" "$tmp/libcef_dll"
  rm -rf "$tmp/usr"
  dpkg-deb -x "$minizip" "$tmp/minizip"
  cp -P "$tmp"/minizip/usr/lib/x86_64-linux-gnu/libminizip.so.1* "$tmp/Release/"
  rm -rf "$tmp/minizip"

  objs="$tmp/wrapper-objects"
  mkdir -p "$objs"
  (cd "$tmp" && find libcef_dll -name '*.cc' | xargs -P "$(nproc)" -I{} sh -c 'g++ -std=c++20 -fPIC -O2 -DWRAPPING_CEF_SHARED -I"$0" -c "$1" -o "$2/$(echo "$1" | tr / _).o"' "$tmp" {} "$objs")
  ar rcs "$tmp/libcef_dll_wrapper/libcef_dll_wrapper.a" "$objs"/*.o
  rm -rf "$objs"

  mv "$tmp" "$CEF_DIR"
  rm -f "$archive" "$minizip"
}

if [[ -n "${VIBE_CEF_DIR:-}" ]]; then
  [[ -f "$CEF_DIR/Release/libcef.so" ]] || { echo "error: VIBE_CEF_DIR has no Release/libcef.so: $CEF_DIR" >&2; exit 1; }
elif [[ ! -f "$CEF_DIR/Release/libcef.so" ]]; then
  fetch_runtime
fi
CEF_WRAPPER="$CEF_DIR/libcef_dll_wrapper/libcef_dll_wrapper.a"
[[ -f "$CEF_WRAPPER" ]] || { echo "error: missing $CEF_WRAPPER" >&2; exit 1; }

mkdir -p bin
OBJ="$(mktemp -d)"
trap 'rm -rf "$OBJ"' EXIT

# 2. The runtime, as symlinks next to the plugin library (the helper stays a real file).
for f in "$CEF_DIR"/Release/*; do
  name="$(basename "$f")"
  [[ "$name" == chrome-sandbox ]] && continue
  ln -sfn "$f" "bin/$name"
done

# 3. Objects. C sources as C, engine and blocker sources as C++/C. The helper and the library share the engine.
PKG_CFLAGS="$(pkg-config --cflags gtk4 gio-2.0 glib-2.0 cairo gdk-pixbuf-2.0)"
PKG_LIBS="$(pkg-config --libs gtk4 gio-2.0 glib-2.0 cairo gdk-pixbuf-2.0)"
OBJS=()
compile() {
  local src="$1" obj="$OBJ/$(basename "$1").o"
  case "$src" in
    *.c)  gcc -std=gnu11 -fPIC -O2 -Wall -Wextra -Wno-unused-parameter -Isrc $PKG_CFLAGS -c "$src" -o "$obj" ;;
    *.cc) g++ -std=c++20 -fPIC -O2 -Wall -Wextra -Wno-unused-parameter -Isrc -isystem "$CEF_DIR" $PKG_CFLAGS -c "$src" -o "$obj" ;;
  esac
  OBJS+=("$obj")
}
shopt -s nullglob
engines=(src/engine_cef*.cc)
shopt -u nullglob
if ((${#engines[@]})); then
  SOURCES=(src/plugin.c src/pages.c src/dialogs.c src/tabshape.c src/control.c src/store.c src/json_lite.c src/plugins_panel.c src/engine_shims.cc src/engine_input.cc src/engine_view_client.cc "${engines[@]}")
else
  echo "warning: no src/engine_cef*.cc yet; linking src/engine_stub.c (no page engine, no helper)" >&2
  SOURCES=(src/plugin.c src/pages.c src/dialogs.c src/tabshape.c src/control.c src/store.c src/json_lite.c src/plugins_panel.c src/engine_stub.c)
fi
if [[ -f src/blocker.c ]]; then
  SOURCES+=(src/blocker.c src/blocker_glob.c src/blocker_parse.c)
else
  echo "warning: src/blocker.c missing; building without the blocker" >&2
fi
echo "Compiling ${#SOURCES[@]} sources"
for src in "${SOURCES[@]}"; do compile "$src"; done

# 4. The CEF subprocess executable: the helper's main plus the engine, linked to CEF. $ORIGIN finds libcef.so in bin/.
if ((${#engines[@]})); then
  echo "Building bin/vibe-browser-helper"
  g++ -std=c++20 -O2 -Wall -Wextra -Isrc -isystem "$CEF_DIR" $PKG_CFLAGS src/engine_helper.cc src/engine_shims.cc src/engine_input.cc src/engine_view_client.cc "${engines[@]}" \
    -o bin/vibe-browser-helper '-Wl,-rpath,$ORIGIN' "$CEF_WRAPPER" -L"$CEF_DIR/Release" -Wl,--no-as-needed -Wl,-rpath-link,"$CEF_DIR/Release" -lcef \
    -Wl,--as-needed $PKG_LIBS -lpthread
else
  echo "warning: no engine, so no helper was built" >&2
fi

# 5. The runtime, as symlinks next to the plugin library (the helper stays a real file).
for f in "$CEF_DIR"/Release/*; do
  name="$(basename "$f")"
  [[ "$name" == chrome-sandbox ]] && continue
  ln -sfn "$f" "bin/$name"
done

echo "Linking bin/libvibe-browser.so"
g++ -shared -fPIC -o bin/libvibe-browser.so "${OBJS[@]}" "$CEF_WRAPPER" -L"$CEF_DIR/Release" \
  -Wl,--no-as-needed -Wl,-rpath-link,"$CEF_DIR/Release" -lcef -Wl,--as-needed -Wl,-rpath,'$ORIGIN' $PKG_LIBS

# 6. The runtime's resource files (icudtl.dat, .pak files, locales/) sit in Resources/ in this layout.
if [[ -d "$CEF_DIR/Resources" ]]; then
  for f in "$CEF_DIR"/Resources/*; do ln -sfn "$f" "bin/$(basename "$f")"; done
fi

# 7. The program that runs the browser without the app (tools/standalone.c): bin/vibe-browser, and a desktop entry.
echo "Building bin/vibe-browser"
gcc -std=gnu11 -O2 -Wall -Wextra -Wno-unused-parameter -Isrc tools/standalone.c -o bin/vibe-browser $PKG_CFLAGS $PKG_LIBS -ldl
cat > bin/vibe-browser.desktop <<DESKTOP
[Desktop Entry]
Type=Application
Name=Browser
Comment=Chromium browser with ad and tracker blocking
Exec=$(pwd)/bin/vibe-browser
Icon=web-browser
Terminal=false
Categories=Network;WebBrowser;
StartupWMClass=vibe-browser
DESKTOP

echo "Runtime folder: $CEF_DIR/Release (linked into bin/)"
echo "Built:"
echo "  $(pwd)/bin/libvibe-browser.so"
echo "  $(pwd)/bin/vibe-browser-helper"
echo "  bin/libcef.so and the other runtime files (symlinks)"
echo "  $(pwd)/bin/vibe-browser         the browser as a program of its own (no app needed)"
echo "  $(pwd)/bin/vibe-browser.desktop copy it to ~/.local/share/applications/ for the application menu"
