#!/usr/bin/env bash
# Builds whisper.cpp (speech recognition for the Transcript tab, MIT) for the
# processor and for any GPU with Vulkan: NVIDIA, AMD, Intel. The authors' own
# Linux package has no GPU part. Without this the editor works, only
# "Transcribe" says that it is missing.
#
# Usage: scripts/build-whisper.sh [--prefix DIR] [--jobs N]
#   --prefix DIR   where it goes (env GCS_WHISPER_DIR, default ./external_libs/whisper)
#
# Needs: git, cmake, a C++ compiler, glslc and the Vulkan headers
#        (Debian/Ubuntu: glslc libvulkan-dev).
# Result: DIR/lib*.so* + LICENSE, and DIR/gpu/libggml-vulkan.so - apart, so
# that CPU mode never opens it.
set -euo pipefail

VERSION=v1.9.6
COMMIT=96ec4d9823e9d0211944172da35f9f29134af990
SPIRV_TAG=vulkan-sdk-1.4.309.0
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
PREFIX="${GCS_WHISPER_DIR:-$ROOT/external_libs/whisper}"
JOBS="$(nproc)"
while [ $# -gt 0 ]; do
    case "$1" in
        --prefix) PREFIX="$2"; shift 2;;
        --jobs) JOBS="$2"; shift 2;;
        *) sed -n '2,15p' "$0"; exit 1;;
    esac
done
for tool in git cmake glslc; do
    command -v "$tool" >/dev/null || { echo "FAIL: $tool is not installed." >&2; exit 1; }
done

WORK="$ROOT/external_libs/whisper-build"
mkdir -p "$WORK"
if [ ! -d "$WORK/src" ]; then
    git clone -q --depth 1 --branch "$VERSION" https://github.com/ggml-org/whisper.cpp "$WORK/src.new"
    mv "$WORK/src.new" "$WORK/src"
fi
if [ "$(git -C "$WORK/src" rev-parse HEAD)" != "$COMMIT" ]; then
    echo "FAIL: $WORK/src is not whisper.cpp $VERSION - remove that folder and run again." >&2; exit 1
fi
# our changes (patches/whisper), once
for p in "$ROOT"/patches/whisper/*.patch; do
    git -C "$WORK/src" apply --reverse --check "$p" 2>/dev/null || git -C "$WORK/src" apply "$p"
done
if [ ! -d "$WORK/spirv-install" ]; then
    [ -d "$WORK/spirv" ] || git clone -q --depth 1 --branch "$SPIRV_TAG" https://github.com/KhronosGroup/SPIRV-Headers "$WORK/spirv"
    cmake -S "$WORK/spirv" -B "$WORK/spirv-build" -DCMAKE_INSTALL_PREFIX="$WORK/spirv-install" >/dev/null
    cmake --install "$WORK/spirv-build" >/dev/null
fi

cmake -S "$WORK/src" -B "$WORK/build" -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=ON \
    -DCMAKE_PREFIX_PATH="$WORK/spirv-install" -DCMAKE_CXX_FLAGS="-I$WORK/spirv-install/include" \
    -DGGML_BACKEND_DL=ON -DGGML_CPU_ALL_VARIANTS=ON -DGGML_NATIVE=OFF -DGGML_VULKAN=ON -DGGML_OPENMP=OFF \
    -DWHISPER_BUILD_TESTS=OFF -DWHISPER_BUILD_SERVER=OFF -DWHISPER_BUILD_EXAMPLES=OFF \
    -DCMAKE_BUILD_RPATH_USE_ORIGIN=ON -DCMAKE_BUILD_RPATH='$ORIGIN' >/dev/null
cmake --build "$WORK/build" -j "$JOBS"

mkdir -p "$PREFIX/gpu"
find "$WORK/build" \( -name 'libwhisper.so*' -o -name 'libggml*.so*' \) ! -name 'libggml-vulkan*' -exec cp -Pf {} "$PREFIX/" \;
cp -f "$(find "$WORK/build" -name libggml-vulkan.so | head -1)" "$PREFIX/gpu/"
cp -f "$WORK/src/LICENSE" "$PREFIX/"
command -v patchelf >/dev/null && patchelf --set-rpath '$ORIGIN/..' "$PREFIX/gpu/libggml-vulkan.so"
strip --strip-unneeded "$PREFIX"/lib*.so.*.* "$PREFIX"/libggml-cpu-*.so "$PREFIX/gpu/libggml-vulkan.so"
echo "=== whisper.cpp $VERSION: $PREFIX ($(du -sh "$PREFIX" | cut -f1)) ==="
