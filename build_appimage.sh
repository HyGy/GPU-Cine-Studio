#!/bin/bash
# Build a self-contained AppImage for GPU Cine Studio.
#
# Usage: ./build_appimage.sh [VERSION]
# Example: ./build_appimage.sh 20261024
#
# Environment:
#   GCS_GST_PREFIX          GStreamer prefix to bundle (default: ./gstreamer/install,
#                           built by scripts/build-gstreamer.sh). It must contain the
#                           patched GES - the system GStreamer is never bundled.
#   GCS_APPIMAGE_BUILD_DIR  build directory (default: ./build-appimage)
#   GCS_APPIMAGE_TOOLS_DIR  where linuxdeploy/appimagetool are downloaded and cached
#                           (default: the build directory)
#   CLEAN_APPDIR=1          wipe and redeploy the AppDir from scratch
#
# What gets bundled: the app, Qt 6 (incl. the QML modules the app imports), the
# whole GStreamer prefix (libraries incl. the patched libges, plugins,
# gst-plugin-scanner) and their non-system dependencies - minus the
# patent-encumbered software codec plugins (libav, x264, x265, openh264,
# fdk-aac, faad, lame, ...). AppRun points GStreamer at the bundled plugins
# plus a small WHITELIST of the host's codec plugin files (symlinked into a
# private directory, see the AppRun below), never at the whole host plugin
# directory, and uses its own registry file.
#
# GPU acceleration note: the AppImage must NOT bundle the host's own
# libGL/libEGL/libvulkan/libnvidia-*/libcuda*/libva* - those always have to
# come from the host's driver at runtime (they're tied to the exact installed
# kernel driver version). Bundling a copy would make the AppImage either
# ignore the GPU or crash on a driver mismatch on another machine. The scrub
# step below runs AFTER linuxdeploy's own dependency walk (which can still
# pull some of these in despite its built-in exclude-list) and deletes
# anything GPU-driver-specific before the image gets packaged.

set -euo pipefail

cd "$(dirname "$0")"
PROJECT_ROOT="$(pwd)"

VERSION=${1:-}
CMAKE_VERSION_ARG=()
if [ -n "$VERSION" ]; then
    CMAKE_VERSION_ARG=("-DBUILD_VERSION=$VERSION")
    echo "=== Building GPU Cine Studio AppImage (version: $VERSION) ==="
else
    # Same auto-date logic as CMakeLists.txt's own fallback (UTC YYYYMMDD) -
    # computed here too so the AppImage's filename carries the same version.
    VERSION="$(date -u +%Y%m%d)"
    echo "=== Building GPU Cine Studio AppImage (auto-generated version: $VERSION) ==="
fi

GST_PREFIX="${GCS_GST_PREFIX:-$PROJECT_ROOT/gstreamer/install}"
BUILD_DIR="${GCS_APPIMAGE_BUILD_DIR:-$PROJECT_ROOT/build-appimage}"
TOOLS_DIR="${GCS_APPIMAGE_TOOLS_DIR:-$BUILD_DIR}"

if [ ! -d "$GST_PREFIX" ]; then
    echo "FAIL: GStreamer prefix $GST_PREFIX not found - run scripts/build-gstreamer.sh first." >&2
    exit 1
fi
GST_PREFIX="$(cd "$GST_PREFIX" && pwd)"
GST_LIBDIR=""
for d in "$GST_PREFIX"/lib/*-linux-gnu "$GST_PREFIX/lib64" "$GST_PREFIX/lib"; do
    if [ -e "$d/libgstreamer-1.0.so.0" ]; then GST_LIBDIR="$d"; break; fi
done
[ -n "$GST_LIBDIR" ] || { echo "FAIL: no libgstreamer-1.0.so.0 under $GST_PREFIX/lib*" >&2; exit 1; }
GST_SCANNER="$(ls "$GST_PREFIX"/libexec/gstreamer-1.0/gst-plugin-scanner "$GST_LIBDIR"/gstreamer-1.0/gst-plugin-scanner 2>/dev/null | head -1 || true)"
[ -n "$GST_SCANNER" ] || { echo "FAIL: gst-plugin-scanner not found in $GST_PREFIX" >&2; exit 1; }
if ! LC_ALL=C grep -aq GES_GL_MODE "$GST_LIBDIR"/libges-1.0.so.0; then
    echo "FAIL: $GST_LIBDIR/libges-1.0.so.0 lacks the GL-mode patch (patches/ges-gl-mode.patch)." >&2
    exit 1
fi
echo "GStreamer prefix: $GST_PREFIX ($("$GST_PREFIX/bin/gst-launch-1.0" --version 2>/dev/null | sed -n 2p || echo '?'))"

echo "Step 1/7: Building application..."
cmake -S "$PROJECT_ROOT" -B "$BUILD_DIR" -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr \
    -DGCS_GST_PREFIX="$GST_PREFIX" -DCMAKE_CXX_FLAGS_RELEASE="-O3 -DNDEBUG -g1" -DCMAKE_C_FLAGS_RELEASE="-O3 -DNDEBUG -g1" "${CMAKE_VERSION_ARG[@]}"
cmake --build "$BUILD_DIR" -j"$(nproc)"

# What turns the addresses in a crash report into source lines stays here, one
# folder per build (scripts/read-crash-report.sh). Keep it for every release.
BUILD_ID="$(readelf -n "$BUILD_DIR/gpu-cine-studio" | sed -n 's/.*Build ID: //p' | head -1)"
[ -n "$BUILD_ID" ] || { echo "FAIL: the program has no build id" >&2; exit 1; }
DEBUG_DIR="$BUILD_DIR/debug/$BUILD_ID"
mkdir -p "$DEBUG_DIR"
objcopy --only-keep-debug --compress-debug-sections "$BUILD_DIR/gpu-cine-studio" "$DEBUG_DIR/gpu-cine-studio.debug"
git -C "$PROJECT_ROOT" rev-parse HEAD > "$DEBUG_DIR/commit" 2>/dev/null || true
echo "Debug data: $DEBUG_DIR"

echo "Step 2/7: Creating AppDir..."
APPDIR="$BUILD_DIR/AppDir"
# Kept between runs: "make install" overwrites whatever changed, and the slow
# Qt/GStreamer deployment below is skipped when it was already done for the
# same GStreamer prefix. CLEAN_APPDIR=1 forces a full wipe-and-redeploy (e.g.
# after adding a linked library).
STAMP="$APPDIR/.gcs-deployed-from"
if [ -n "${CLEAN_APPDIR:-}" ] || [ ! -d "$APPDIR" ] || [ "$(cat "$STAMP" 2>/dev/null)" != "$GST_PREFIX" ]; then
    rm -rf "$APPDIR"
fi
DESTDIR="$APPDIR" cmake --install "$BUILD_DIR"

echo "Step 3/7: Fetching deployment tools (cached in $TOOLS_DIR)..."
mkdir -p "$TOOLS_DIR"
fetch_tool() {
    local file="$1" url="$2"
    if [ ! -f "$TOOLS_DIR/$file" ]; then
        wget -q --show-progress -O "$TOOLS_DIR/$file.part" "$url"
        mv "$TOOLS_DIR/$file.part" "$TOOLS_DIR/$file"
        chmod +x "$TOOLS_DIR/$file"
    fi
}
fetch_tool linuxdeploy-x86_64.AppImage \
    "https://github.com/linuxdeploy/linuxdeploy/releases/download/continuous/linuxdeploy-x86_64.AppImage"
fetch_tool linuxdeploy-plugin-qt-x86_64.AppImage \
    "https://github.com/linuxdeploy/linuxdeploy-plugin-qt/releases/download/continuous/linuxdeploy-plugin-qt-x86_64.AppImage"
fetch_tool appimagetool-x86_64.AppImage \
    "https://github.com/AppImage/appimagetool/releases/download/continuous/appimagetool-x86_64.AppImage"

if [ ! -f "$STAMP" ]; then
    echo "Step 4/7: Copying the GStreamer prefix into the AppDir..."
    mkdir -p "$APPDIR/usr/lib/gstreamer-1.0" "$APPDIR/usr/libexec/gstreamer-1.0"
    # All shared libraries of the prefix (GStreamer, the patched GES, and the
    # meson subproject libraries next to them such as libvpx/opus/orc).
    find "$GST_LIBDIR" -maxdepth 1 -name 'lib*.so*' \( -type f -o -type l \) -exec cp -a {} "$APPDIR/usr/lib/" \;
    cp -a "$GST_LIBDIR"/gstreamer-1.0/*.so "$APPDIR/usr/lib/gstreamer-1.0/"
    cp -a "$GST_SCANNER" "$APPDIR/usr/libexec/gstreamer-1.0/"
    # Development-only leftovers.
    # (and copies of earlier builds that somebody kept next to a library)
    find "$APPDIR/usr/lib" -maxdepth 2 \( -name '*.so*.pre-*' -o -name '*.so*.old' -o -name '*.so*.before-*' \) -delete
    find "$APPDIR/usr/lib" -maxdepth 1 \( -name '*.a' -o -name 'lib*-test-*' -o -name 'libgstcheck-*' \) -delete

    # Software H.264/H.265/AAC codec plugins are patent-encumbered (MPEG-LA/
    # Via Licensing/HEVC Advance etc.) - WE would be the one distributing them
    # if bundled into the AppImage we hand out. scripts/build-gstreamer.sh
    # does not build them by default; this is the backstop for a prefix built
    # with --enable-patented. GPU-vendor plugins (nvcodec/va) are kept: the
    # codec work is done by the GPU and its driver.
    EXCLUDED_CODEC_PLUGINS=(
        "libgstx264.so"       # H.264 software encoder (x264)
        "libgstx265.so"       # H.265 software encoder (x265)
        "libgstlibav.so"      # FFmpeg-wrapped decoders/encoders incl. H.264/H.265/AAC
        "libgstde265.so"      # H.265 software decoder (libde265)
        "libgstopenh264.so"   # H.264 (self-built OpenH264 is not covered by Cisco's patent license)
        "libgstfdkaac.so"     # AAC software encoder/decoder (fdk-aac)
        "libgstvoaacenc.so"   # AAC software encoder
        "libgstfaad.so"       # AAC software decoder
        "libgstsvthevcenc.so" # H.265 software encoder
        "libgstlame.so"       # MP3 encoder - not needed by the app; excluded so the
                              # host's copy (see AppRun) never clashes with ours
    )
    for plugin in "${EXCLUDED_CODEC_PLUGINS[@]}"; do
        if [ -f "$APPDIR/usr/lib/gstreamer-1.0/$plugin" ]; then
            rm -f "$APPDIR/usr/lib/gstreamer-1.0/$plugin"
            echo "  Excluded $plugin (patent-encumbered software codec)"
        fi
    done
    # ...and the codec libraries those plugins would have pulled in.
    find "$APPDIR/usr/lib" -maxdepth 1 \( -name 'libx264.so*' -o -name 'libx265.so*' -o -name 'libopenh264.so*' \
        -o -name 'libfdk-aac.so*' -o -name 'libavcodec.so*' -o -name 'libavformat.so*' -o -name 'libavutil.so*' \
        -o -name 'libavfilter.so*' -o -name 'libswscale.so*' -o -name 'libswresample.so*' -o -name 'libpostproc.so*' \) -delete
    echo "  Plugins bundled: $(ls -1 "$APPDIR/usr/lib/gstreamer-1.0"/*.so | wc -l)"

    echo "Step 5/7: Deploying Qt + shared-library dependencies into the AppDir..."
    # The prefix's libraries must win over any system GStreamer while
    # linuxdeploy resolves dependencies.
    export LD_LIBRARY_PATH="$GST_LIBDIR${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
    # linuxdeploy-plugin-qt shells out to a bare "qmake" - on Ubuntu that can
    # resolve (via qtchooser) to a Qt5 wrapper, so point it at Qt6's qmake6.
    export QMAKE="${QMAKE:-$(command -v qmake6 || command -v qmake)}"
    # Skips a slow per-library `dpkg -S` lookup for copyright files.
    export DISABLE_COPYRIGHT_FILES_DEPLOYMENT=1
    # QML is compiled into the binary via .qrc, so point the Qt plugin at the
    # source tree to scan the imports (QtQuick, QtQuick.Controls, ...).
    export QML_SOURCES_PATHS="$PROJECT_ROOT/src"
    # Native Wayland (GCS_NATIVE_WAYLAND=1): linuxdeploy-plugin-qt only deploys
    # the Wayland QPA plugin(s) it finds referenced; ask for the EGL and generic
    # compositor backends explicitly (their shell/graphics integration plugins
    # are pulled in with them).
    export EXTRA_PLATFORM_PLUGINS="libqwayland-egl.so;libqwayland-generic.so"
    # whisper.cpp is opened by its path at run time and its parts find each other
    # there; linuxdeploy would look for them among the system's libraries and stop.
    WHISPER_DIR="$APPDIR/usr/lib/gpu-cine-studio/whisper"
    rm -rf "$BUILD_DIR/whisper-aside"
    [ ! -d "$WHISPER_DIR" ] || mv "$WHISPER_DIR" "$BUILD_DIR/whisper-aside"
    "$TOOLS_DIR/linuxdeploy-x86_64.AppImage" --appdir="$APPDIR" \
        --executable="$APPDIR/usr/bin/gpu-cine-studio" \
        --deploy-deps-only="$APPDIR/usr/lib" \
        --deploy-deps-only="$APPDIR/usr/lib/gstreamer-1.0" \
        --deploy-deps-only="$APPDIR/usr/libexec/gstreamer-1.0/gst-plugin-scanner" \
        --plugin qt

    # libges' optional Python formatter discovery can pull in libpython3*.
    # NEVER bundle it: a second libpython copy at a different path than the
    # host's own gets loaded as a SEPARATE interpreter instance, which
    # segfaults inside CPython's own locking code.
    find "$APPDIR/usr/lib" -maxdepth 1 -iname "libpython3*" -delete 2>/dev/null || true

    # The app forces the xcb platform on Wayland sessions (src/main.cpp), so the
    # xcb plugin (+ its GL integration) must be in the bundle; linuxdeploy-plugin-qt
    # normally deploys it, fail loudly if it ever does not. The libxcb-* libraries
    # themselves come from the host (they are on linuxdeploy's excludelist).
    for f in platforms/libqxcb.so xcbglintegrations/libqxcb-glx-integration.so; do
        [ -e "$APPDIR/usr/plugins/$f" ] || { echo "FAIL: $f missing from the AppDir (needed for the XWayland default)." >&2; exit 1; }
    done

    # Native Wayland support: qml6glsink links libQt6WaylandClient.so.6 (even when
    # running on X11), and the Wayland QPA plugin + integrations are needed for
    # GCS_NATIVE_WAYLAND=1.
    # linuxdeploy-plugin-qt deploys the Wayland shell/decoration plugins but not
    # wayland-graphics-integration-client (the EGL buffer integration Qt's wayland
    # platform needs for OpenGL/qml6glsink) - add it, and its dependencies, here.
    QT_PLUGIN_DIR="$("$QMAKE" -query QT_INSTALL_PLUGINS)"
    if [ ! -d "$APPDIR/usr/plugins/wayland-graphics-integration-client" ] && [ -d "$QT_PLUGIN_DIR/wayland-graphics-integration-client" ]; then
        mkdir -p "$APPDIR/usr/plugins/wayland-graphics-integration-client"
        cp -a "$QT_PLUGIN_DIR/wayland-graphics-integration-client"/libqt-plugin-wayland-egl.so \
              "$APPDIR/usr/plugins/wayland-graphics-integration-client/" 2>/dev/null || true
        if [ -n "$(ls -A "$APPDIR/usr/plugins/wayland-graphics-integration-client")" ]; then
            "$TOOLS_DIR/linuxdeploy-x86_64.AppImage" --appdir="$APPDIR" \
                --deploy-deps-only="$APPDIR/usr/plugins/wayland-graphics-integration-client"
        else
            rmdir "$APPDIR/usr/plugins/wayland-graphics-integration-client"
        fi
    fi
    [ -e "$APPDIR/usr/lib/libQt6WaylandClient.so.6" ] || { echo "FAIL: libQt6WaylandClient.so.6 missing from the AppDir (libgstqml6.so needs it; install qt6-wayland)." >&2; exit 1; }
    for f in platforms/libqwayland-egl.so wayland-shell-integration wayland-graphics-integration-client; do
        [ -e "$APPDIR/usr/plugins/$f" ] || { echo "FAIL: $f missing from the AppDir (needed for native Wayland; install qt6-wayland)." >&2; exit 1; }
    done

    # The desktop's own file dialogs, through its portal (src/main.cpp): Ubuntu has
    # the plugin in a package of its own, which need not be installed for this.
    PORTAL_PLUGIN="$QT_PLUGIN_DIR/platformthemes/libqxdgdesktopportal.so"
    if [ ! -e "$PORTAL_PLUGIN" ]; then
        mkdir -p "$BUILD_DIR/portal-plugin"
        (cd "$BUILD_DIR/portal-plugin" && rm -f ./*.deb && apt-get download qt6-xdgdesktopportal-platformtheme && dpkg-deb -x ./*.deb x)
        PORTAL_PLUGIN="$(find "$BUILD_DIR/portal-plugin/x" -name libqxdgdesktopportal.so)"
    fi
    [ -n "$PORTAL_PLUGIN" ] || { echo "FAIL: Qt's plugin for the desktop portal is missing" >&2; exit 1; }
    mkdir -p "$APPDIR/usr/plugins/platformthemes"
    cp "$PORTAL_PLUGIN" "$APPDIR/usr/plugins/platformthemes/"

    [ ! -d "$BUILD_DIR/whisper-aside" ] || mv "$BUILD_DIR/whisper-aside" "$WHISPER_DIR"
    echo "$GST_PREFIX" > "$STAMP"
else
    echo "Steps 4-5/7: GStreamer + Qt already deployed from $GST_PREFIX, skipping (CLEAN_APPDIR=1 to force a redo)"
fi

# Real (versioned) file names of the bundled libraries, e.g.
# "libmpg123.so.0 libmpg123.so.0.48.2": linuxdeploy copies them under their
# soname only. The AppRun compares these against the host's copies.
echo "Writing the bundled library version manifest..."
: > "$APPDIR/usr/lib/.gcs-lib-versions"
for lib in "$APPDIR"/usr/lib/lib*.so*; do
    name="${lib##*/}"
    src=""
    if [ -e "$GST_LIBDIR/$name" ]; then
        src="$GST_LIBDIR/$name"
    else
        src="$(/sbin/ldconfig -p 2>/dev/null | awk -v n="$name" '$1 == n && /x86-64/ && !f { print $NF; f = 1 }')"
    fi
    real="$name"
    [ -n "$src" ] && real="$(basename "$(readlink -f "$src")")"
    echo "$name $real" >> "$APPDIR/usr/lib/.gcs-lib-versions"
done

echo "Step 6/7: Scrubbing GPU-driver-specific libs from the AppDir..."
# These must come from the host at runtime, never from the bundle.
DRIVER_LIB_PATTERNS=(
    "libGL.so*" "libGLX.so*" "libGLdispatch.so*" "libEGL.so*"
    "libOpenGL.so*" "libGLESv1*" "libGLESv2*"
    "libvulkan.so*" "libnvidia-*" "libcuda.so*" "libcudart.so*"
    "libva.so*" "libva-drm.so*" "libva-glx.so*" "libva-x11.so*" "libva-wayland.so*"
    "libdrm.so*" "libgbm.so*"
)
REMOVED=0
for pattern in "${DRIVER_LIB_PATTERNS[@]}"; do
    while IFS= read -r -d '' f; do
        rm -f "$f"
        REMOVED=$((REMOVED + 1))
    done < <(find "$APPDIR/usr/lib" -maxdepth 2 -iname "$pattern" -print0 2>/dev/null)
done
echo "  Removed $REMOVED host-only driver lib(s) from the bundle."
# libGLESv2.so.2 is only a thin distributor to the driver, but the preview (libgstqml6)
# is linked to it and not every host has it: kept aside, AppRun uses it when it must.
GLES="$(/sbin/ldconfig -p | awk '$1 == "libGLESv2.so.2" && /x86-64/ && !f { print $NF; f = 1 }')"
[ -n "$GLES" ] || { echo "FAIL: libGLESv2.so.2 not found here (package libgles2)" >&2; exit 1; }
mkdir -p "$APPDIR/usr/lib/if-missing"
cp -L "$GLES" "$APPDIR/usr/lib/if-missing/libGLESv2.so.2"

# Backstop: nothing of the host-provided codec set may end up in the bundle
# (it would also shadow the host's copy - same plugin name / soname).
# libmp3lame itself is not on this list: it is a regular dependency of
# libsndfile (via the bundled pulseaudio client) and MP3 is patent-free.
LEAKED="$(find "$APPDIR/usr/lib" -maxdepth 2 \( -name 'libgstlibav.so' -o -name 'libgstx264.so' -o -name 'libgstx265.so' \
    -o -name 'libgstopenh264.so' -o -name 'libgstfdkaac.so' -o -name 'libgstfaad.so' -o -name 'libgstlame.so' \
    -o -name 'libavcodec.so*' -o -name 'libavformat.so*' -o -name 'libavutil.so*' -o -name 'libx264.so*' -o -name 'libx265.so*' \
    -o -name 'libopenh264.so*' -o -name 'libfdk-aac.so*' -o -name 'libfaad.so*' \) -print)"
if [ -n "$LEAKED" ]; then
    echo "FAIL: host-provided codec files ended up in the AppDir:" >&2
    echo "$LEAKED" >&2
    exit 1
fi

echo "Writing custom AppRun (GStreamer/Qt search paths)..."
# linuxdeploy leaves AppRun as a SYMLINK to usr/bin/gpu-cine-studio - "cat >
# AppRun" would follow it and overwrite the real binary, so unlink it first.
rm -f "$APPDIR/AppRun"
# (one file for the AppImage and the .deb)
cp "$PROJECT_ROOT/packaging/AppRun" "$APPDIR/AppRun"
chmod +x "$APPDIR/AppRun"

# Speech recognition (Transcript tab): scripts/build-whisper.sh puts it where
# "make install" takes it from. Its own needs must be in the bundle or on every host.
if [ -e "$APPDIR/usr/lib/gpu-cine-studio/whisper/libwhisper.so.1" ]; then
    MISSING="$(LD_LIBRARY_PATH="$APPDIR/usr/lib/gpu-cine-studio/whisper:$APPDIR/usr/lib" ldd "$APPDIR"/usr/lib/gpu-cine-studio/whisper/*.so* | grep 'not found' | sort -u || true)"
    [ -z "$MISSING" ] || { echo "FAIL: speech recognition lacks: $MISSING" >&2; exit 1; }
    [ -e "$APPDIR/usr/lib/gpu-cine-studio/tinyasr/libtinyasr.so" ] || { echo "FAIL: TinyASR is missing in the bundle - run scripts/build-tinyasr.sh." >&2; exit 1; }
elif [ "${GCS_WITHOUT_SPEECH:-0}" != "1" ]; then
    echo "FAIL: no speech recognition in the bundle - run scripts/build-whisper.sh, or set GCS_WITHOUT_SPEECH=1." >&2
    exit 1
fi
[ -e "$APPDIR/usr/lib/gstreamer-1.0/libgstsoundtouch.so" ] || { echo "FAIL: libgstsoundtouch.so missing (the sound of clips with another speed)." >&2; exit 1; }

echo "Step 7/7: Packaging the AppImage..."
OUTPUT="$BUILD_DIR/gpu-cine-studio-${VERSION}-x86_64.AppImage"
rm -f "$OUTPUT"
# What file managers show for the AppImage file (a PNG; the menu entry's icon is the SVG).
rm -f "$APPDIR/.DirIcon"; cp packaging/gpu-cine-studio.png "$APPDIR/.DirIcon"
ARCH=x86_64 "$TOOLS_DIR/appimagetool-x86_64.AppImage" "$APPDIR" "$OUTPUT"

echo ""
echo "=== Done ==="
echo "AppImage: $OUTPUT ($(du -h "$OUTPUT" | cut -f1))"
