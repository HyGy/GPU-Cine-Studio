#!/bin/bash
# Makes a .deb for the distribution it is built on (Ubuntu 24.04, Linux Mint 22 and
# others with the same Qt) from what build_appimage.sh put together: run that first.
#
#   ./build_deb.sh [VERSION]
#
# The program, our GStreamer (with the patched GES) and speech recognition go to
# /usr/lib/gpu-cine-studio, away from the system's GStreamer. Qt and everything else
# come from the distribution, as dependencies. Like the AppImage it contains no
# patent-encumbered codecs; it uses the ones of the distribution.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")" && pwd)"
BUILD="${GCS_APPIMAGE_BUILD_DIR:-$ROOT/build-appimage}"
APPDIR="$BUILD/AppDir"
[ -f "$APPDIR/.gcs-deployed-from" ] || { echo "FAIL: run ./build_appimage.sh first" >&2; exit 1; }
PREFIX="$(cat "$APPDIR/.gcs-deployed-from")"
VERSION="${1:-$(ls -t "$BUILD"/gpu-cine-studio-*-x86_64.AppImage | head -1 | sed 's/.*gpu-cine-studio-//;s/-x86_64.*//')}"
PKG="$BUILD/deb"; IN="$PKG/usr/lib/gpu-cine-studio"
rm -rf "$PKG"; mkdir -p "$IN/usr/lib" "$PKG/usr/bin" "$PKG/usr/share" "$PKG/DEBIAN" "$PKG/debian"

cp -a "$APPDIR/AppRun" "$IN/"
cp -a "$APPDIR/usr/bin" "$APPDIR/usr/libexec" "$IN/usr/"
rm "$IN/usr/bin/qt.conf"            # (says where the AppImage has its Qt)
cp -a "$APPDIR/usr/lib/gstreamer-1.0" "$APPDIR/usr/lib/gpu-cine-studio" "$APPDIR/usr/lib/.gcs-lib-versions" "$IN/usr/lib/"
# Only the libraries of our GStreamer: the others in the AppDir are the distribution's.
LIBS="$(dirname "$(find "$PREFIX/lib" -name libgstreamer-1.0.so.0 | head -1)")"
for f in "$APPDIR"/usr/lib/lib*.so*; do [ ! -e "$LIBS/${f##*/}" ] || cp -a "$f" "$IN/usr/lib/"; done
ln -s ../lib/gpu-cine-studio/AppRun "$PKG/usr/bin/gpu-cine-studio"
cp -a "$APPDIR/usr/share/applications" "$APPDIR/usr/share/icons" "$PKG/usr/share/"
mkdir -p "$PKG/usr/share/doc/gpu-cine-studio"
cp "$ROOT/LICENSE" "$PKG/usr/share/doc/gpu-cine-studio/copyright"

# What it needs, read from the libraries the files are linked to.
printf 'Source: gpu-cine-studio\nPackage: gpu-cine-studio\nArchitecture: amd64\n' > "$PKG/debian/control"
mapfile -t ELF < <(find "$IN" -type f \( -name '*.so*' -o -perm -u+x \) -exec sh -c 'head -c4 "$1" | grep -q ELF && echo "$1"' _ {} \;)
DEPENDS="$(cd "$PKG" && LD_LIBRARY_PATH="$IN/usr/lib:$IN/usr/lib/gpu-cine-studio/whisper" dpkg-shlibdeps -O --ignore-missing-info -l"$IN/usr/lib" -l"$IN/usr/lib/gpu-cine-studio/whisper" "${ELF[@]}" 2> "$BUILD/deb-shlibdeps.log" | sed 's/^shlibs:Depends=//')"
[ -n "$DEPENDS" ] || { cat "$BUILD/deb-shlibdeps.log" >&2; exit 1; }
rm -r "$PKG/debian"
# QML modules are found at run time; so are the platform plugins and file dialogs.
QML="qml6-module-qtquick, qml6-module-qtquick-controls, qml6-module-qtquick-dialogs, qml6-module-qtquick-layouts, qml6-module-qtquick-window, qml6-module-qtquick-shapes, qml6-module-qtquick-templates, qml6-module-qtqml, qml6-module-qtqml-models, qml6-module-qtqml-workerscript, qml6-module-qtcore, qml6-module-qt-labs-folderlistmodel, qml6-module-qt-labs-platform"
cat > "$PKG/DEBIAN/control" <<C
Package: gpu-cine-studio
Version: $VERSION
Architecture: amd64
Maintainer: GPU Cine Studio <https://github.com/HyGy/GPU-Cine-Studio/issues>
Installed-Size: $(du -sk "$PKG/usr" | cut -f1)
Depends: $DEPENDS, $QML, qt6-qpa-plugins, qt6-wayland, qt6-xdgdesktopportal-platformtheme, libqt6svg6, fontconfig
Recommends: gstreamer1.0-libav, gstreamer1.0-plugins-ugly, xdg-desktop-portal, xdg-desktop-portal-gtk | xdg-desktop-portal-backend, libvulkan1, mesa-vulkan-drivers | nvidia-vulkan-icd
Suggests: frei0r-plugins, intel-media-va-driver
Section: video
Priority: optional
Homepage: https://github.com/HyGy/GPU-Cine-Studio
Description: video editor that works on the graphics card (alpha)
 Cut, grade, mix and render video on several tracks. The preview, the effects and
 the encoding use the graphics card where they can. Built on GStreamer; its own
 copy of it is used only by this program.
C
OUTPUT="$BUILD/gpu-cine-studio_${VERSION}_amd64.deb"
dpkg-deb --root-owner-group -Zxz --build "$PKG" "$OUTPUT" > /dev/null
echo "Package: $OUTPUT ($(du -h "$OUTPUT" | cut -f1))"
