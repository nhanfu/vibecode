#!/usr/bin/env bash
# Builds the Browser plugin (Chromium through CEF, see src/engine.h). Outputs in bin/:
#   libvibe-browser.so   the native library the app loads into its process (plugin.json "native.library")
#   vibe-browser-helper  the CEF subprocess executable (copied, not linked: CEF needs a real file)
#   CEF runtime          symlinks to the cached runtime (libcef.so, .pak, icudtl.dat, locales/, EGL, ...)
# Environment: VIBE_CEF_DIR  use this extracted runtime folder (must contain Release/libcef.so), no download
#              VIBE_CEF_CACHE  cache base folder (default $XDG_CACHE_HOME/vibe-browser-cef or ~/.cache/vibe-browser-cef)
#              VIBE_CEF_URL, VIBE_CEF_SHA256  override the archive (testing only)
set -euo pipefail
cd "$(dirname "$0")"

CEF_NAME="144.0.6+g5f7e671+chromium-144.0.7559.59"
CEF_ARCHIVE="zero-native-cef-${CEF_NAME}-linux64.tar.gz"
CEF_URL="${VIBE_CEF_URL:-https://github.com/vercel-labs/zero-native/releases/download/cef-144.0.6%2Bg5f7e671%2Bchromium-144.0.7559.59/zero-native-cef-144.0.6%2Bg5f7e671%2Bchromium-144.0.7559.59-linux64.tar.gz}"
CEF_SHA256="${VIBE_CEF_SHA256:-109a9010cca62cdafdbb3137748f4ee10f72cd7d2bab91227b7df1d99ff5ece1}"
CACHE_BASE="${VIBE_CEF_CACHE:-${XDG_CACHE_HOME:-$HOME/.cache}/vibe-browser-cef}"
CEF_DIR="${VIBE_CEF_DIR:-$CACHE_BASE/$CEF_NAME}"

fetch_runtime() {
  local archive="$CACHE_BASE/$CEF_ARCHIVE" tmp
  mkdir -p "$CACHE_BASE"
  if [[ ! -f "$archive" ]]; then
    echo "Downloading CEF runtime $CEF_NAME (about 450 MB, resumable) into $CACHE_BASE"
    curl -fL -sS --retry 3 --retry-delay 5 -C - -o "$archive.part" "$CEF_URL"
    mv -f "$archive.part" "$archive"
  fi
  if ! echo "$CEF_SHA256  $archive" | sha256sum -c --quiet -; then
    rm -f "$archive"
    echo "error: sha256 mismatch for $CEF_ARCHIVE (removed; run again to download)" >&2
    exit 1
  fi
  echo "Extracting CEF runtime"
  tmp="$(mktemp -d "$CACHE_BASE/extract.XXXXXX")"
  tar -xzf "$archive" -C "$tmp"
  chmod 755 "$tmp"
  mv "$tmp" "$CEF_DIR"
  rm -f "$archive"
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
    *.cc) g++ -std=c++17 -fPIC -O2 -Wall -Wextra -Wno-unused-parameter -Isrc -isystem "$CEF_DIR" $PKG_CFLAGS -c "$src" -o "$obj" ;;
  esac
  OBJS+=("$obj")
}
shopt -s nullglob
engines=(src/engine_cef*.cc)
shopt -u nullglob
if ((${#engines[@]})); then
  SOURCES=(src/plugin.c src/store.c "${engines[@]}")
else
  echo "warning: no src/engine_cef*.cc yet; linking src/engine_stub.c (no page engine, no helper)" >&2
  SOURCES=(src/plugin.c src/store.c src/engine_stub.c)
fi
if [[ -f src/blocker.c ]]; then
  SOURCES+=(src/blocker.c)
else
  echo "warning: src/blocker.c missing; building without the blocker" >&2
fi
echo "Compiling ${#SOURCES[@]} sources"
for src in "${SOURCES[@]}"; do compile "$src"; done

# 4. The CEF subprocess executable: the helper's main plus the engine, linked to CEF. $ORIGIN finds libcef.so in bin/.
if ((${#engines[@]})); then
  echo "Building bin/vibe-browser-helper"
  g++ -std=c++17 -O2 -Wall -Wextra -Isrc -isystem "$CEF_DIR" $PKG_CFLAGS src/engine_helper.cc "${engines[@]}" \
    -o bin/vibe-browser-helper '-Wl,-rpath,$ORIGIN' "$CEF_WRAPPER" -L"$CEF_DIR/Release" -Wl,--no-as-needed -lcef \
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
  -Wl,--no-as-needed -lcef -Wl,--as-needed -Wl,-rpath,'$ORIGIN' $PKG_LIBS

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
