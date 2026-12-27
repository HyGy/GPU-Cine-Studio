#!/bin/bash
# Installs the .deb and starts the AppImage, each in a fresh Ubuntu 24.04 container
# (Docker) without a graphics card: does it start, open a project, play, render?
# Usage: tests/packages/try_packages.sh OUT_DIR [IMAGE]
set -u
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"; B="$ROOT/build-appimage"
OUT="$(mkdir -p "$1" && cd "$1" && pwd)"; IMAGE="${2:-ubuntu:24.04}"
"$ROOT/tests/render_equiv/mkmedia.sh" "$OUT/media" > /dev/null || exit 2
one() {
    local k="$1" d="$OUT/$1"
    rm -rf "$d"; mkdir -p "$d/pkg"; chmod 777 "$d"
    [ "$k" = deb ] && cp "$(ls -t "$B"/*.deb | head -1)" "$d/pkg/" || cp "$(ls -t "$B"/gpu-cine-studio-*.AppImage | head -1)" "$d/pkg/"
    timeout 900 docker run --rm --name "gcs-try-$k-$$" -v "$d/pkg:/pkg:ro" -v "$d:/out" -v "$OUT/media:$OUT/media:ro" -v "$ROOT/tests/packages:/t:ro" "$IMAGE" /t/in_container.sh "$k" > "$d/container.txt" 2>&1 &
    RE_MEDIA="$OUT/media" python3 "$ROOT/tests/packages/drive.py" "$k" "$d" "gcs-try-$k-$$" > "$d/drive.txt" 2>&1; echo "$k: $(tail -1 "$d/drive.txt")"
    touch "$d/$k.done"; wait
}
one deb & one appimage & wait
