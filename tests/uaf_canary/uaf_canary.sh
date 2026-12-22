#!/bin/bash
# GES use-after-free canary: is the GESSource keep-alive in TimelineEngine
# still needed with the GStreamer/GES we run against?
#
# It runs the app WITHOUT the workaround (GCS_RETAIN_SOURCES=0) and hammers it
# with paused seek + delete/split edits - the pattern that crashed 7 of 8 runs
# in libges _pad_added_cb / _no_more_pads_cb on GStreamer/GES 1.28.8. See the
# "TODO(remove-when-fixed-upstream)" note in src/core/TimelineEngine.h.
#
# Run it after every GStreamer upgrade (scripts/build-gstreamer.sh reminds you).
#
# Usage: tests/uaf_canary/uaf_canary.sh [--runs N] [--ops N] [--with-workaround]
#   --runs N            app runs (default 3; stops at the first GES crash)
#   --ops N             edit operations per run (default 300)
#   --with-workaround   control run: keep the workaround ON (must never crash)
#
# Exit status:
#   0   GES crash reproduced -> the GES bug is still there, KEEP the workaround
#       (with --with-workaround: no crash, the workaround works)
#   10  no crash in any run  -> the bug looks fixed upstream; the workaround is
#       a removal candidate (re-run with more --runs before deleting it)
#   1   with --with-workaround: it crashed anyway
#   2   inconclusive: harness error, or a crash outside libges
#
# Isolation: own Xvfb display + openbox, PulseAudio null sink (silent media
# anyway), throwaway XDG_CONFIG_HOME (your crash.log and recent projects are
# not touched), no core dumps (GCS_CRASH_NO_CORE=1). It only runs the existing build, it never
# builds. Needs: Xvfb, openbox, ffmpeg (libx264), pactl, python3.
#
# Environment: GCS_BUILD_DIR, GCS_GST_PREFIX (as run_new_gstreamer.sh),
#              GCS_CANARY_DISPLAY (default :97), GCS_CANARY_KEEP=1 keeps the
#              work directory (logs, project) for inspection.

set -u

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"

RUNS=3
OPS=300
WORKAROUND=0
while [ $# -gt 0 ]; do
    case "$1" in
        --runs) RUNS="$2"; shift 2 ;;
        --ops) OPS="$2"; shift 2 ;;
        --with-workaround) WORKAROUND=1; shift ;;
        -h|--help) sed -n '2,/^$/p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
        *) echo "unknown option: $1 (see --help)" >&2; exit 2 ;;
    esac
done

DISPLAY_NUM="${GCS_CANARY_DISPLAY:-:97}"
if [ -e "/tmp/.X11-unix/X${DISPLAY_NUM#:}" ]; then
    echo "FAIL: display $DISPLAY_NUM is already in use (another test run?)." >&2
    echo "      Set GCS_CANARY_DISPLAY to a free one, e.g. :96." >&2
    exit 2
fi

WORK="$(mktemp -d "${TMPDIR:-/tmp}/gcs-uaf-canary.XXXXXX")"
XEPHYR_PID=""
OPENBOX_PID=""
APP_PID=""
cleanup() {
    [ -n "$APP_PID" ] && kill -9 "$APP_PID" 2>/dev/null
    [ -n "$OPENBOX_PID" ] && kill "$OPENBOX_PID" 2>/dev/null
    [ -n "$XEPHYR_PID" ] && kill "$XEPHYR_PID" 2>/dev/null
    if [ "${GCS_CANARY_KEEP:-0}" = 1 ]; then echo "work dir kept: $WORK"; else rm -rf "$WORK"; fi
}
trap cleanup EXIT

echo "=== Generating test media and project in $WORK ==="
python3 "$SCRIPT_DIR/uaf_canary.py" mkproj "$WORK/proj" || { echo "FAIL: mkproj" >&2; exit 2; }

Xvfb "$DISPLAY_NUM" -screen 0 1600x900x24 -nolisten tcp >"$WORK/xvfb.log" 2>&1 &
XEPHYR_PID=$!
sleep 1
DISPLAY="$DISPLAY_NUM" openbox >"$WORK/openbox.log" 2>&1 &
OPENBOX_PID=$!
sleep 1

if [ -z "${PULSE_SINK:-}" ]; then
    if ! pactl list short sinks 2>/dev/null | grep -q $'\tgcs_null\t'; then
        pactl load-module module-null-sink sink_name=gcs_null \
            sink_properties=device.description=gcs_null >/dev/null 2>&1
    fi
    export PULSE_SINK=gcs_null
fi

mkdir -p "$WORK/cfg/gpu-cine-studio"
# No autosave: the driver reloads the project every 50 ops, and a fresh
# .autosave would stop that load at the modal recovery prompt.
printf '[autosave]\nenabled=false\n' > "$WORK/cfg/gpu-cine-studio/gpu-cine-studio.conf"
export XDG_CONFIG_HOME="$WORK/cfg"
# AI control (MCP server) is on by default: keep its socket/discovery file
# out of the real $XDG_RUNTIME_DIR, away from your own windows' AI clients.
export GCS_MCP_RUNTIME_DIR="$WORK/mcp"
export GCS_TEST_API=1
export MALLOC_PERTURB_=85          # makes a use-after-free fail loudly
if [ "$WORKAROUND" = 1 ]; then unset GCS_RETAIN_SOURCES; else export GCS_RETAIN_SOURCES=0; fi
ulimit -c 0
export GCS_CRASH_NO_CORE=1         # systemd-coredump ignores ulimit -c 0

ges_crashes=0
other_crashes=0
harness_errors=0
for r in $(seq 1 "$RUNS"); do
    LOG="$WORK/app_$r.log"
    # A run killed mid-edit leaves <project>.autosave behind; the next load
    # would stop at the modal "Unsaved changes found" recovery prompt.
    find "$WORK/proj" -name '*.autosave*' -delete 2>/dev/null
    export GCS_TEST_API_SOCKET="$WORK/api_$r.sock"
    echo "=== Run $r/$RUNS (workaround $([ "$WORKAROUND" = 1 ] && echo ON || echo OFF), $OPS ops) ==="
    DISPLAY="$DISPLAY_NUM" "$REPO_ROOT/run_new_gstreamer.sh" >"$LOG" 2>&1 &
    APP_PID=$!
    sleep 5
    if [ "$r" = 1 ]; then grep -m1 "Running against GStreamer" "$LOG"; fi

    timeout 1500 python3 "$SCRIPT_DIR/uaf_canary.py" drive "$WORK/proj" "$OPS"
    drv=$?
    sleep 2
    if kill -0 "$APP_PID" 2>/dev/null; then
        kill "$APP_PID"; sleep 2; kill -9 "$APP_PID" 2>/dev/null
    fi
    wait "$APP_PID" 2>/dev/null
    APP_PID=""

    verdict="$(python3 "$SCRIPT_DIR/uaf_canary.py" classify "$LOG")"
    echo "$verdict"
    case "$verdict" in
        CRASH-GES*) ges_crashes=$((ges_crashes + 1)) ;;
        CRASH-OTHER*) other_crashes=$((other_crashes + 1)) ;;
        *) [ "$drv" = 0 ] || harness_errors=$((harness_errors + 1)) ;;
    esac
    if [ "$WORKAROUND" = 0 ] && [ "$ges_crashes" -gt 0 ]; then break; fi
done

echo
echo "=== Summary: GES crashes $ges_crashes, other crashes $other_crashes, harness errors $harness_errors ==="
if [ "$WORKAROUND" = 1 ]; then
    if [ "$ges_crashes" -gt 0 ] || [ "$other_crashes" -gt 0 ]; then
        echo "FAIL: crashed WITH the workaround on - investigate."; exit 1
    fi
    [ "$harness_errors" -gt 0 ] && { echo "INCONCLUSIVE: harness errors."; exit 2; }
    echo "OK: no crash with the workaround on."; exit 0
fi
if [ "$ges_crashes" -gt 0 ]; then
    echo "GES BUG STILL PRESENT: keep the GESSource keep-alive workaround."; exit 0
fi
if [ "$other_crashes" -gt 0 ] || [ "$harness_errors" -gt 0 ]; then
    echo "INCONCLUSIVE: crash outside libges or harness error - look at the logs (GCS_CANARY_KEEP=1)."; exit 2
fi
echo "NOT REPRODUCED in $RUNS runs: the GES bug may be fixed. Confirm with --runs 10,"
echo "then remove the keep-alive (see TODO(remove-when-fixed-upstream) in TimelineEngine.h)."
exit 10
