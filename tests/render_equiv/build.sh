#!/bin/bash
# Builds the headless GES render harness (ges_render.c) against the
# project-local GStreamer (gstreamer/install or GCS_GST_PREFIX).
#   tests/render_equiv/build.sh  -> $GCS_RENDER_EQUIV_OUT/ges_render
set -e
. "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/env.sh"
PCDIR=""
for d in "$GST_PREFIX"/lib/*-linux-gnu/pkgconfig "$GST_PREFIX/lib64/pkgconfig" "$GST_PREFIX/lib/pkgconfig"; do
    if [ -e "$d/gstreamer-1.0.pc" ]; then PCDIR="$d"; break; fi
done
[ -n "$PCDIR" ] || { echo "FAIL: no gstreamer-1.0.pc under $GST_PREFIX" >&2; exit 1; }
export PKG_CONFIG_PATH="$PCDIR"
case "$(pkg-config --variable=prefix gstreamer-1.0)" in
    "$GST_PREFIX"*) ;;
    *) echo "FAIL: pkg-config resolves gstreamer-1.0 outside $GST_PREFIX" >&2; exit 1 ;;
esac
mkdir -p "$RE_OUT"
PKGS="gstreamer-1.0 gstreamer-base-1.0 gstreamer-video-1.0 gstreamer-pbutils-1.0 gst-editing-services-1.0"
# shellcheck disable=SC2046
GL="$RE_ROOT/src/core/gl"
cc -O2 -g -Wall -o "$RE_OUT/ges_render" "$RE_DIR/ges_render.c" "$GL/gstglwipe.c" "$GL"/wipemask/*.c -I"$GL" \
    $(pkg-config --cflags --libs $PKGS gstreamer-gl-1.0) -lm \
    -Wl,-rpath,"$(pkg-config --variable=libdir gstreamer-1.0)"
echo "built $RE_OUT/ges_render against $(pkg-config --modversion gstreamer-1.0) ($GST_PREFIX)"
