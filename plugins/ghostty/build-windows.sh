#!/usr/bin/env bash
# Builds the Ghostty terminal plugin for Windows x86-64: bin/vibe-terminal.dll, a native library the app loads into
# its process. The child runs on a ConPTY (Windows 10 1809 or later); the panel is a Win32 child window (plugin_win.c).
# It needs libghostty-vt, the vendored submodule, and Zig 0.16 (the plugin and libghostty-vt both require it).
#   ./build-windows.sh            from any host (it cross-compiles)
set -euo pipefail
cd "$(dirname "$0")"
ZIG="${ZIG:-zig}"
GHOSTTY="${GHOSTTY_VT:-../../native/vendor/libghostty-vt}"
if [ ! -f "$GHOSTTY/build.zig" ]; then
  echo "libghostty-vt is missing at $GHOSTTY: git submodule update --init --depth 1 native/vendor/libghostty-vt" >&2
  exit 1
fi
TARGET=x86_64-windows-gnu
OUT="$(mktemp -d)"
trap 'rm -rf "$OUT"' EXIT
# libghostty-vt for Windows, built into the temp folder (the vendored checkout stays as it is)
(cd "$GHOSTTY" && "$ZIG" build -Demit-lib-vt -Dtarget=$TARGET -Doptimize=ReleaseFast -p "$OUT/vt")
mkdir -p bin
"$ZIG" build-obj -OReleaseFast -target $TARGET src/termcore.zig -lc -I"$GHOSTTY/include" -femit-bin="$OUT/termcore.obj"
"$ZIG" cc -shared -target $TARGET -O2 -Wall -I src -I "$GHOSTTY/include" src/plugin_win.c "$OUT/termcore.obj" \
  "$OUT/vt/lib/ghostty-vt-static.lib" -lgdi32 -luser32 -lkernel32 -o bin/vibe-terminal.dll
rm -f bin/*.lib bin/*.pdb # the import library and debug database zig writes beside the DLL
echo "built bin/vibe-terminal.dll"
