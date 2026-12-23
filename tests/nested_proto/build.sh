#!/bin/bash
# Builds the timeline-in-timeline prototype: build.sh OUTDIR (needs GCS_GST_PREFIX)
set -e
H="$(cd "$(dirname "$0")" && pwd)"; R="$H/../.."; O="$1"; mkdir -p "$O"
P="${GCS_GST_PREFIX:?}"; export PKG_CONFIG_PATH="$(echo "$P"/lib/*-linux-gnu/pkgconfig)"
Q=$(PKG_CONFIG_PATH=/usr/lib/x86_64-linux-gnu/pkgconfig pkg-config --cflags --libs Qt6Core)
G="$(pkg-config --cflags --libs gstreamer-1.0 gstreamer-base-1.0 gstreamer-app-1.0 gstreamer-gl-1.0 gstreamer-video-1.0 gstreamer-pbutils-1.0 gstreamer-controller-1.0 gst-editing-services-1.0) $(PKG_CONFIG_PATH=/usr/lib/x86_64-linux-gnu/pkgconfig pkg-config --cflags --libs gdk-pixbuf-2.0)"
C="$R/src/core"
OBJ=()
for f in "$C"/gl/*.c "$C"/gl/wipemask/*.c "$C"/cpu/*.c "$H"/nested_source.c "$H"/nested_bridge.c; do
    o="$O/$(basename "$f" .c).o"; OBJ+=("$o")
    [ "$o" -nt "$f" ] || cc -O2 -g -c "$f" -o "$o" -I"$R/src" -I"$C/gl" $G &
done; wait
for f in "$C/ClipEffects.cpp" "$C/TitleClips.cpp" "$C/GesTransitions.cpp" "$H/proto_timeline.cpp" "$H/nested_proto.cpp"; do
    o="$O/$(basename "$f" .cpp).o"; OBJ+=("$o")
    [ "$o" -nt "$f" ] || c++ -std=c++17 -DQT_NO_KEYWORDS -fPIC -O2 -g -c "$f" -o "$o" -I"$R/src" -I"$H" $Q $G &
done; wait
c++ -o "$O/nested_proto" "${OBJ[@]}" $Q $G -lm -Wl,--disable-new-dtags,-rpath,"$(pkg-config --variable=libdir gstreamer-1.0)"
