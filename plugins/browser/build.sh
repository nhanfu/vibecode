#!/usr/bin/env bash
# Builds the Browser plugin: bin/libvibe-browser.so, a native library the app loads into its process.
# It needs GTK 4 and WebKitGTK 6.0 development files (webkitgtk-6.0.pc).
set -euo pipefail
cd "$(dirname "$0")"
mkdir -p bin
gcc -shared -fPIC -O2 -Wall -Wextra -Wno-unused-parameter -I src src/plugin.c \
  $(pkg-config --cflags --libs gtk4 webkitgtk-6.0) -o bin/libvibe-browser.so
echo "built bin/libvibe-browser.so"
