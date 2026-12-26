#!/bin/bash
# App-level render == preview tests (tests/render_equiv/test_app_render.py)
# through tests/ui/run_ui_test.sh: own Xephyr display (GCS_TEST_DISPLAY,
# default :95), throwaway config with autosave off, own API socket, null
# audio sink, no core dumps. The app's GL runs on the Xephyr display
# (llvmpipe); encoders are the machine's real ones.
#
#   tests/render_equiv/run_app.sh equiv [--encoders nvh264enc,vah264enc,...]
#   tests/render_equiv/run_app.sh stress [--runs 3]
#   GCS_GL_TIMELINE=0 tests/render_equiv/run_app.sh equiv   # CPU timeline mode
#
# Env: GCS_BUILD_DIR, GCS_GST_PREFIX, GCS_TEST_DISPLAY, GCS_RENDER_EQUIV_OUT.
set -u
. "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/env.sh"
render_equiv_env display || exit 2
"$RE_DIR/mkmedia.sh" "$RE_OUT/media" >/dev/null || exit 2
export RE_MEDIA="$RE_OUT/media"
export RE_APP_WORK="$RE_OUT/app-${1:-all}-gl${GCS_GL_TIMELINE:-default}"
rm -rf "$RE_APP_WORK"; mkdir -p "$RE_APP_WORK/seed"
printf '[autosave]\nenabled=false\n' > "$RE_APP_WORK/seed/gpu-cine-studio.conf"
case "${RE_TEST_SCRIPT:-}" in *test_app_saved_settings.py)
    printf '[colour]\npaletteHeight=310\nmiddlePalette=key\n[proxy]\ndefaultEnabled=false\n[playback]\npictureBufferMb=0\n' >> "$RE_APP_WORK/seed/gpu-cine-studio.conf" ;;
esac
export GCS_TEST_CONFIG_SEED="$RE_APP_WORK/seed"
export GCS_TEST_DISPLAY="${GCS_TEST_DISPLAY:-:95}" GCS_TEST_NO_ATSPI=1 GCS_TEST_OUT_DIR="$RE_APP_WORK"
# The wipe tests look at frames inside their transition (frames 60..99 of a 160 frame project).
case "${RE_TEST_SCRIPT:-}" in *test_app_wipe.py) : "${GCS_RENDER_TAP_FRAMES:=62,70,80,90,98}" ;; esac
export GCS_RENDER_TAP="$RE_APP_WORK/tap" GCS_RENDER_TAP_FRAMES="${GCS_RENDER_TAP_FRAMES:-12,112,212,312}"
"$RE_ROOT/tests/ui/run_ui_test.sh" "${RE_TEST_SCRIPT:-$RE_DIR/test_app_render.py}" "$@"
