#!/bin/bash
# Builds and runs positioner_deadlock.c against the project-local GStreamer
# (gstreamer/install, or GCS_GST_PREFIX).
#   tests/ges_deadlock/run.sh [rounds]
# GCS_GL_TIMELINE=1: GES in GL mode. No display and no sound are used.
set -e
DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PREFIX="${GCS_GST_PREFIX:-$DIR/../../gstreamer/install}"
LIBDIR=""
for d in "$PREFIX"/lib/*-linux-gnu "$PREFIX/lib64" "$PREFIX/lib"; do
    if [ -e "$d/libges-1.0.so.0" ]; then LIBDIR="$d"; break; fi
done
[ -n "$LIBDIR" ] || { echo "FAIL: no libges-1.0.so.0 under $PREFIX" >&2; exit 2; }
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT

export PKG_CONFIG_PATH="$LIBDIR/pkgconfig"
# shellcheck disable=SC2046
cc -O1 -g -Wall -o "$WORK/positioner_deadlock" "$DIR/positioner_deadlock.c" \
    $(pkg-config --cflags --libs gst-editing-services-1.0 gstreamer-controller-1.0) \
    -Wl,-rpath-link,"$LIBDIR"
python3 - "$WORK/picture.png" <<'PY'
import struct, sys, zlib
w, h = 320, 180
row = b"\0" + bytes(255 if c == 3 else x % 256 for x in range(w) for c in range(4))
chunk = lambda t, d: struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d))
open(sys.argv[1], "wb").write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0))
                              + chunk(b"IDAT", zlib.compress(row * h)) + chunk(b"IEND", b""))
PY

export LD_LIBRARY_PATH="$LIBDIR" GST_PLUGIN_PATH= GST_PLUGIN_SYSTEM_PATH_1_0="$LIBDIR/gstreamer-1.0"
export GST_REGISTRY_1_0="$WORK/registry.bin"
unset DISPLAY WAYLAND_DISPLAY GES_GL_MODE
if [ "${GCS_GL_TIMELINE:-0}" = "1" ]; then
    export GES_GL_MODE=1 GST_GL_WINDOW=surfaceless GST_GL_PLATFORM=egl
fi
"$WORK/positioner_deadlock" "$WORK/picture.png" "${1:-300}"
