#!/bin/bash
# Builds and runs nle_qos.c against the project-local GStreamer (gstreamer/install,
# or GCS_GST_PREFIX; GCS_GST_EXTRA_PLUGINS: a folder of plugins to try before the
# installed ones). No display, sound or graphics card is used.
set -e
DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PREFIX="${GCS_GST_PREFIX:-$DIR/../../gstreamer/install}"
LIBDIR=""
for d in "$PREFIX"/lib/*-linux-gnu "$PREFIX/lib64" "$PREFIX/lib"; do
    if [ -e "$d/libgstreamer-1.0.so.0" ]; then LIBDIR="$d"; break; fi
done
[ -n "$LIBDIR" ] || { echo "FAIL: no libgstreamer-1.0.so.0 under $PREFIX" >&2; exit 2; }
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT

export PKG_CONFIG_PATH="$LIBDIR/pkgconfig"
# shellcheck disable=SC2046
cc -O1 -g -Wall -o "$WORK/nle_qos" "$DIR/nle_qos.c" $(pkg-config --cflags --libs gstreamer-1.0) -Wl,-rpath-link,"$LIBDIR"
export LD_LIBRARY_PATH="$LIBDIR" GST_PLUGIN_PATH="${GCS_GST_EXTRA_PLUGINS:-}" GST_PLUGIN_SYSTEM_PATH_1_0="$LIBDIR/gstreamer-1.0"
export GST_REGISTRY_1_0="$WORK/registry.bin"
"$WORK/nle_qos"
