#!/bin/bash
# Runs the equivalence harness (built by tests/gpu_equiv/build.sh) against the
# project-local GStreamer, headless (surfaceless EGL - no X display needed).
#
#   tests/gpu_equiv/run.sh BACKEND [equiv args...]
#     BACKEND  gpu       real GPU, desktop OpenGL (the app's usual API)
#              gpu-gles  real GPU, OpenGL ES
#              gpu-nvidia  NVIDIA EGL only (glvnd vendor 10_nvidia)
#              gpu-mesa    Mesa EGL on the hardware render node (Intel/AMD iGPU)
#              llvmpipe  Mesa software rasterizer
#
# Examples:
#   tests/gpu_equiv/run.sh gpu --cpu "videobalance name=effect0" \
#       --gpu "glcolorbalance name=effect0" --sweep colorbalance --bar colorbalance
#   tests/gpu_equiv/run.sh llvmpipe --cpu "gamma name=effect0" --ref --sweep gamma
#
# Environment: GCS_GST_PREFIX (default gstreamer/install), GCS_EQUIV_OUT
# (default build-equiv, where build.sh put the binary), GCS_EQUIV_BIN (default
# equiv; "thumbs" runs the node-thumbnail test, tests/gpu_equiv/thumbs.c).
set -e
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"
GST_PREFIX="${GCS_GST_PREFIX:-$REPO_ROOT/gstreamer/install}"
BIN="${GCS_EQUIV_OUT:-$REPO_ROOT/build-equiv}/${GCS_EQUIV_BIN:-equiv}"
[ -x "$BIN" ] || { echo "FAIL: $BIN not built (tests/gpu_equiv/build.sh)" >&2; exit 2; }

GST_LIBDIR=""
for d in "$GST_PREFIX"/lib/*-linux-gnu "$GST_PREFIX/lib64" "$GST_PREFIX/lib"; do
    if [ -e "$d/libgstreamer-1.0.so.0" ]; then GST_LIBDIR="$d"; break; fi
done
[ -n "$GST_LIBDIR" ] || { echo "FAIL: no libgstreamer-1.0.so.0 under $GST_PREFIX/lib*" >&2; exit 2; }
export GST_PLUGIN_SYSTEM_PATH_1_0="$GST_LIBDIR/gstreamer-1.0"
export GST_PLUGIN_PATH=
export LD_LIBRARY_PATH="$GST_LIBDIR"
# Own registry cache: never share/overwrite the one built for another prefix.
export GST_REGISTRY_1_0="${TMPDIR:-/tmp}/gcs-equiv-registry-$(id -u).bin"

BACKEND="${1:-}"; shift || true
unset DISPLAY WAYLAND_DISPLAY
export GST_GL_WINDOW=surfaceless GST_GL_PLATFORM=egl
case "$BACKEND" in
    gpu)      export GST_GL_API=opengl3 ;;
    gpu-gles) export GST_GL_API=gles2 ;;
    gpu-nvidia) export GST_GL_API=opengl3 __EGL_VENDOR_LIBRARY_FILENAMES=/usr/share/glvnd/egl_vendor.d/10_nvidia.json ;;
    gpu-mesa)  export GST_GL_API=opengl3 __EGL_VENDOR_LIBRARY_FILENAMES=/usr/share/glvnd/egl_vendor.d/50_mesa.json ;;
    llvmpipe) export GST_GL_API=opengl3 LIBGL_ALWAYS_SOFTWARE=1
              export __EGL_VENDOR_LIBRARY_FILENAMES=/usr/share/glvnd/egl_vendor.d/50_mesa.json ;;
    *) echo "usage: $0 gpu|gpu-gles|gpu-nvidia|gpu-mesa|llvmpipe [equiv args...]" >&2; exit 2 ;;
esac
echo "=== equiv: GStreamer $("$GST_PREFIX/bin/gst-inspect-1.0" --version | sed -n 2p), backend $BACKEND ==="
exec "$BIN" "$@"
