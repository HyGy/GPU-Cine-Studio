#!/bin/bash
# Headless GL-render matrix on every GL backend present (GES level, no app).
#   tests/render_equiv/run_ges.sh [gpu-nvidia|gpu-mesa|llvmpipe ...]
# Default: all three; a backend whose EGL vendor is missing is skipped.
# Needs tests/render_equiv/build.sh first. Env: GCS_GST_PREFIX,
# GCS_RENDER_EQUIV_OUT (work dir).
set -u
. "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/env.sh"
[ -x "$RE_OUT/ges_render" ] || { echo "FAIL: $RE_OUT/ges_render not built (build.sh)" >&2; exit 2; }
ulimit -c 0
BACKENDS=("$@"); [ ${#BACKENDS[@]} -gt 0 ] || BACKENDS=(gpu-nvidia gpu-mesa llvmpipe)
"$RE_DIR/mkmedia.sh" "$RE_OUT/media" >/dev/null || exit 2
rc=0
for b in "${BACKENDS[@]}"; do
    (
        render_equiv_env "$b"; e=$?
        [ $e -eq 3 ] && exit 3
        [ $e -eq 0 ] || exit 2
        renderer=$(GST_DEBUG=glcontext:4 gst-launch-1.0 -q videotestsrc num-buffers=1 ! glupload ! fakesink 2>&1 \
                   | grep -o 'GL_RENDERER: .*' | head -1)
        echo "=== backend $b: ${renderer:-no GL context}"
        export RE_WORK="$RE_OUT/work-$b" RE_BIN="$RE_OUT/ges_render" RE_MEDIA="$RE_OUT/media"
        rm -rf "$RE_WORK"; mkdir -p "$RE_WORK"
        python3 "$RE_DIR/ges_matrix.py"
    )
    r=$?
    [ $r -eq 3 ] && { echo "=== backend $b: SKIPPED"; continue; }
    [ $r -ne 0 ] && rc=1
done
exit $rc
