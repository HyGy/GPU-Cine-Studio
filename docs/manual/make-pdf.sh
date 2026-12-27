#!/bin/bash
# The manual as a PDF, made by headless Chrome or Chromium.
#   docs/manual/make-pdf.sh [OUTPUT.pdf]      default: docs/manual/build/gpu-cine-studio-manual.pdf
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
out="$(realpath -m "${1:-$here/build/gpu-cine-studio-manual.pdf}")"
chrome=""
for c in google-chrome google-chrome-stable chromium chromium-browser; do
    if command -v "$c" > /dev/null; then chrome="$c"; break; fi
done
[ -n "$chrome" ] || { echo "Chrome or Chromium is needed" >&2; exit 1; }
profile="$(mktemp -d)"
trap 'rm -rf "$profile"' EXIT
mkdir -p "$(dirname "$out")"
rm -f "$out"
"$chrome" --headless --disable-gpu --no-first-run --user-data-dir="$profile" \
    --no-pdf-header-footer --print-to-pdf="$out" "file://$here/index.html" 2> "$profile/log" || { cat "$profile/log" >&2; exit 1; }
[ -s "$out" ] || { cat "$profile/log" >&2; exit 1; }
echo "$out"
