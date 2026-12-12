#!/bin/bash
# Runs the gccwipe-vs-smptealpha harness headless (surfaceless EGL).
#   tests/wipe_equiv/run.sh BACKEND [wipe_equiv args...]
#   BACKEND: gpu-nvidia | gpu-mesa | llvmpipe   (tests/render_equiv/env.sh)
# Env: GCS_GST_PREFIX, GCS_WIPE_OUT (where build.sh put the binary),
# GCS_RENDER_EQUIV_OUT (registry cache dir).
set -e
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"
BIN="${GCS_WIPE_OUT:-$REPO_ROOT/build-wipe-equiv}/wipe_equiv"
[ -x "$BIN" ] || { echo "FAIL: $BIN not built (tests/wipe_equiv/build.sh)" >&2; exit 2; }
. "$REPO_ROOT/tests/render_equiv/env.sh"
BACKEND="${1:?usage: run.sh BACKEND [args]}"; shift
render_equiv_env "$BACKEND"
exec "$BIN" "$@"
