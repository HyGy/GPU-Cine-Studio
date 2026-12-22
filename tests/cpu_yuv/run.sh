#!/bin/bash
# Builds and runs the gcsrgbtoyuv check (cpu_yuv.c) against the project-local
# GStreamer. Env: GCS_GST_PREFIX.
set -e
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"
GST_PREFIX="${GCS_GST_PREFIX:-$REPO_ROOT/gstreamer/install}"
LIBDIR=""
for d in "$GST_PREFIX"/lib/*-linux-gnu "$GST_PREFIX/lib64" "$GST_PREFIX/lib"; do
    if [ -e "$d/pkgconfig/gstreamer-1.0.pc" ]; then LIBDIR="$d"; break; fi
done
[ -n "$LIBDIR" ] || { echo "FAIL: no gstreamer-1.0.pc under $GST_PREFIX" >&2; exit 1; }
OUT="$(mktemp -d)"
trap 'rm -rf "$OUT"' EXIT
export PKG_CONFIG_PATH="$LIBDIR/pkgconfig" LD_LIBRARY_PATH="$LIBDIR"
export GST_PLUGIN_SYSTEM_PATH_1_0="$LIBDIR/gstreamer-1.0" GST_PLUGIN_PATH= GST_REGISTRY="$OUT/registry.bin"
CPU="$REPO_ROOT/src/core/cpu"
# shellcheck disable=SC2046
cc -O2 -g -Wall -o "$OUT/cpu_yuv" "$SCRIPT_DIR/cpu_yuv.c" "$CPU/gstcsrgbtoyuv.c" -I"$CPU" \
    $(pkg-config --cflags --libs gstreamer-video-1.0 gstreamer-app-1.0) -lm -Wl,--allow-shlib-undefined
"$OUT/cpu_yuv"
