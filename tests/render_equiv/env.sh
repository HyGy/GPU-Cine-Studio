# Sourced by the tests/render_equiv scripts: project-local GStreamer
# (gstreamer/install or GCS_GST_PREFIX) - never the system GStreamer - and
# headless EGL for one GL backend.
#   render_equiv_env BACKEND
#     gpu-nvidia  NVIDIA EGL (glvnd vendor 10_nvidia), if installed
#     gpu-mesa    Mesa EGL on the first hardware render node (Intel/AMD)
#     llvmpipe    Mesa software rasterizer
#     display     keep DISPLAY/WAYLAND_DISPLAY (app tests)
RE_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
RE_ROOT="$(cd "$RE_DIR/../.." && pwd)"
GST_PREFIX="${GCS_GST_PREFIX:-$RE_ROOT/gstreamer/install}"
RE_OUT="${GCS_RENDER_EQUIV_OUT:-${TMPDIR:-/tmp}/gcs-render-equiv-$(id -u)}"

render_equiv_env() {
    local libdir=""
    for d in "$GST_PREFIX"/lib/*-linux-gnu "$GST_PREFIX/lib64" "$GST_PREFIX/lib"; do
        if [ -e "$d/libgstreamer-1.0.so.0" ]; then libdir="$d"; break; fi
    done
    [ -n "$libdir" ] || { echo "FAIL: no libgstreamer-1.0.so.0 under $GST_PREFIX/lib*" >&2; return 2; }
    export GST_PLUGIN_SYSTEM_PATH_1_0="$libdir/gstreamer-1.0" GST_PLUGIN_PATH= LD_LIBRARY_PATH="$libdir"
    export PATH="$GST_PREFIX/bin:$PATH"
    # Own registry per prefix: never share/overwrite another prefix's cache.
    export GST_REGISTRY_1_0="$RE_OUT/registry-$(echo "$GST_PREFIX" | md5sum | cut -c1-8).bin"
    mkdir -p "$RE_OUT"
    # Tests never make sound.
    export PULSE_SINK="${PULSE_SINK:-gcs_null}"
    case "$1" in
        display) return 0 ;;
    esac
    unset DISPLAY WAYLAND_DISPLAY
    export GST_GL_WINDOW=surfaceless GST_GL_PLATFORM=egl GST_GL_API=opengl3
    unset __EGL_VENDOR_LIBRARY_FILENAMES LIBGL_ALWAYS_SOFTWARE
    case "$1" in
        gpu-nvidia)
            local j=/usr/share/glvnd/egl_vendor.d/10_nvidia.json
            [ -e "$j" ] || { echo "SKIP: no NVIDIA EGL vendor ($j)" >&2; return 3; }
            export __EGL_VENDOR_LIBRARY_FILENAMES="$j" ;;
        gpu-mesa)
            local j=/usr/share/glvnd/egl_vendor.d/50_mesa.json
            [ -e "$j" ] || { echo "SKIP: no Mesa EGL vendor ($j)" >&2; return 3; }
            export __EGL_VENDOR_LIBRARY_FILENAMES="$j" ;;
        llvmpipe)
            export __EGL_VENDOR_LIBRARY_FILENAMES=/usr/share/glvnd/egl_vendor.d/50_mesa.json LIBGL_ALWAYS_SOFTWARE=1 ;;
        *) echo "unknown backend $1 (gpu-nvidia|gpu-mesa|llvmpipe|display)" >&2; return 2 ;;
    esac
}
