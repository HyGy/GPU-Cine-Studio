#!/bin/bash
# Builds the GPU equivalence harness against the project-local GStreamer
# (gstreamer/install, or GCS_GST_PREFIX) - never the system GStreamer.
#   tests/gpu_equiv/build.sh            -> build-equiv/equiv, build-equiv/thumbs
#   GCS_EQUIV_OUT=/some/dir tests/gpu_equiv/build.sh
set -e
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"
GST_PREFIX="${GCS_GST_PREFIX:-$REPO_ROOT/gstreamer/install}"
OUT="${GCS_EQUIV_OUT:-$REPO_ROOT/build-equiv}"

PCDIR=""
for d in "$GST_PREFIX"/lib/*-linux-gnu/pkgconfig "$GST_PREFIX/lib64/pkgconfig" "$GST_PREFIX/lib/pkgconfig"; do
    if [ -e "$d/gstreamer-1.0.pc" ]; then PCDIR="$d"; break; fi
done
[ -n "$PCDIR" ] || { echo "FAIL: no gstreamer-1.0.pc under $GST_PREFIX" >&2; exit 1; }
export PKG_CONFIG_PATH="$PCDIR${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
PKGS="gstreamer-1.0 gstreamer-base-1.0 gstreamer-video-1.0 gstreamer-gl-1.0 gstreamer-app-1.0 gstreamer-controller-1.0 gdk-pixbuf-2.0 gio-2.0 gst-editing-services-1.0"
case "$(pkg-config --variable=prefix gstreamer-1.0)" in
    "$GST_PREFIX"*) ;;
    *) echo "FAIL: pkg-config resolves gstreamer-1.0 outside $GST_PREFIX" >&2; exit 1 ;;
esac
mkdir -p "$OUT"
GL="$REPO_ROOT/src/core/gl"
# shellcheck disable=SC2046
cc -O2 -g -Wall -o "$OUT/equiv" "$SCRIPT_DIR/equiv.c" \
    "$GL/gstgllut3d.c" "$GL/gstglcurves.c" "$GL/gstglbrightcontrast.c" "$GL/gstglchroma.c" "$GL/gstglbalance.c" "$GL/gstglgamma.c" "$GL/gstgloverlay.c" \
    "$GL/gstglgrade.c" "$REPO_ROOT/src/core/cpu/gstcsgrade.c" \
    "$REPO_ROOT/src/core/cpu/gstcut.c" "$GL/gstobjectmask.c" "$GL/gstgradepicture.c" "$GL/gstglgradegraph.c" "$REPO_ROOT/src/core/cpu/gstcsgradegraph.c" \
    -I"$GL" -I"$REPO_ROOT/src/core/cpu" $(pkg-config --cflags --libs $PKGS) -lm \
    -Wl,-rpath,"$(pkg-config --variable=libdir gstreamer-1.0)"
# shellcheck disable=SC2046
cc -O2 -g -Wall -o "$OUT/thumbs" "$SCRIPT_DIR/thumbs.c" \
    "$REPO_ROOT/src/core/cpu/gstcut.c" "$GL/gstobjectmask.c" "$GL/gstgradepicture.c" "$GL/gstglgradegraph.c" "$REPO_ROOT/src/core/cpu/gstcsgradegraph.c" \
    -I"$GL" -I"$REPO_ROOT/src/core/cpu" $(pkg-config --cflags --libs $PKGS) -lm \
    -Wl,-rpath,"$(pkg-config --variable=libdir gstreamer-1.0)"
echo "built $OUT/equiv against $(pkg-config --modversion gstreamer-1.0) ($GST_PREFIX)"
