#!/bin/bash
# Runs a single AT-SPI based UI regression test against a freshly built app.
# By default it uses an isolated virtual display (Xephyr) so it doesn't
# touch your real desktop/mouse. Prints PASS/FAIL and exits 0 on success,
# non-zero otherwise.
#
# Usage: tests/ui/run_ui_test.sh [--real|--virtual] [test_script.py [args...]]
#   --virtual (default): spin up a throwaway Xephyr + openbox display.
#   --real:              reuse your existing $DISPLAY (your actual X11
#                        session) instead of a virtual one.
#   test_script.py defaults to test_transition_unlink_drag.py. Any further
#   arguments are passed through to it as-is - e.g. for record.py/replay.py,
#   which take a recording name: run_ui_test.sh --real record.py my-flow
#
# If invoked from tests/run_tests.sh (which runs the whole suite), this
# script detects UI_TEST_SHARED_DISPLAY=1 in the environment and reuses the
# display the orchestrator already set up instead of starting/stopping its
# own Xephyr+openbox for every single test.
#
# Requires (one-time setup): xvfb-or-xserver-xephyr, openbox, xdotool,
# python3-pyatspi, imagemagick (for debug screenshots on failure).
#
# Isolation (every run): a throwaway XDG_CONFIG_HOME (your settings, recent
# projects, crash.log and operation_log.txt are never read or written), a
# per-run test-API socket (exported as GCS_TEST_API_SOCKET and
# GCS_API_SOCKET, so gcs_api.py talks to THIS instance even if another one
# is running), no core dumps (GCS_CRASH_NO_CORE=1, ulimit -c 0), PulseAudio
# null sink.
#
# Environment (all optional):
#   GCS_BUILD_DIR         build dir holding gpu-cine-studio (default ./build)
#   GCS_TEST_DISPLAY      virtual display number (default :97); refuses to
#                         start if it is already in use
#   GCS_TEST_OUT_DIR      where the app log, Xephyr/openbox logs and the
#                         failure screenshot go (default /tmp; the app log is
#                         $GCS_TEST_OUT_DIR/ui_test_app.log, exported to the
#                         test as GCS_APP_LOG)
#   GCS_TEST_CONFIG_SEED  directory copied into the throwaway
#                         XDG_CONFIG_HOME/gpu-cine-studio before launch
#                         (default: nothing - the app starts with defaults)
#   GCS_TEST_KEEP=1       keep the per-run directory (config, socket)
#   GCS_TEST_NO_ATSPI=1   API-only test: skips the "another instance is
#                         running" refusal (that only matters for AT-SPI,
#                         whose lookups are not display-scoped)

set -u

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"
BUILD_DIR="${GCS_BUILD_DIR:-$REPO_ROOT/build}"
OUT_DIR="${GCS_TEST_OUT_DIR:-/tmp}"
mkdir -p "$OUT_DIR"
APP_LOG="$OUT_DIR/ui_test_app.log"

MODE="virtual"
TEST_SCRIPT=""
EXTRA_ARGS=()
for arg in "$@"; do
    case "$arg" in
        --real) MODE="real" ;;
        --virtual) MODE="virtual" ;;
        *)
            if [ -z "$TEST_SCRIPT" ]; then
                TEST_SCRIPT="$arg"
            else
                EXTRA_ARGS+=("$arg")
            fi
            ;;
    esac
done
TEST_SCRIPT="${TEST_SCRIPT:-test_transition_unlink_drag.py}"

SHARED_DISPLAY="${UI_TEST_SHARED_DISPLAY:-0}"

DISPLAY_NUM="${GCS_TEST_DISPLAY:-:97}"
RUN_DIR=""
XEPHYR_PID=""
OPENBOX_PID=""
APP_PID=""

cleanup() {
    [ -n "$APP_PID" ] && kill -9 "$APP_PID" 2>/dev/null
    # Only tear down what WE started here - a shared or real display
    # belongs to the caller (tests/run_tests.sh, or you), never to us.
    [ -n "$OPENBOX_PID" ] && kill "$OPENBOX_PID" 2>/dev/null
    [ -n "$XEPHYR_PID" ] && kill "$XEPHYR_PID" 2>/dev/null
    if [ -n "$RUN_DIR" ]; then
        if [ "${GCS_TEST_KEEP:-0}" = 1 ]; then echo "Run directory kept: $RUN_DIR"; else rm -rf "$RUN_DIR"; fi
    fi
}
trap cleanup EXIT

if [ ! -x "$BUILD_DIR/gpu-cine-studio" ]; then
    echo "FAIL: $BUILD_DIR/gpu-cine-studio not found - build the project first." >&2
    exit 1
fi

# AT-SPI's desktop tree is not scoped to a single X display: if another
# gpu-cine-studio instance is already running anywhere (your own manual
# testing session, a leftover from a previous run, ...) the test could end
# up querying/clicking the WRONG instance instead of the one we just
# launched. Only one instance may run during the test.
# API-only tests (GCS_TEST_NO_ATSPI=1) talk to their own per-run socket and
# are not affected, so they may run next to another instance.
EXISTING_PIDS=$(pgrep -f '/gpu-cine-studio$' || true)
if [ -n "$EXISTING_PIDS" ] && [ "${GCS_TEST_NO_ATSPI:-0}" != 1 ]; then
    echo "FAIL: another gpu-cine-studio instance is already running (PID(s): $EXISTING_PIDS)." >&2
    echo "      Close it first - AT-SPI lookups are not display-scoped and would be ambiguous." >&2
    echo "      (API-only tests can run anyway with GCS_TEST_NO_ATSPI=1.)" >&2
    exit 1
fi

if [ "$SHARED_DISPLAY" = "1" ]; then
    DISPLAY_NUM="${DISPLAY:?UI_TEST_SHARED_DISPLAY=1 but \$DISPLAY is not set}"
    echo "=== Reusing shared display $DISPLAY_NUM ==="
elif [ "$MODE" = "real" ]; then
    DISPLAY_NUM="${DISPLAY:?--real requires an existing \$DISPLAY (run this from inside your X11 session)}"
    echo "=== Using your real X11 display $DISPLAY_NUM ==="
else
    if [ -e "/tmp/.X11-unix/X${DISPLAY_NUM#:}" ]; then
        echo "FAIL: display $DISPLAY_NUM is already in use - set GCS_TEST_DISPLAY to a free one, e.g. :96." >&2
        exit 1
    fi
    echo "=== Starting virtual display $DISPLAY_NUM ==="
    Xephyr "$DISPLAY_NUM" -screen 1600x900 >"$OUT_DIR/ui_test_xephyr.log" 2>&1 &
    XEPHYR_PID=$!
    sleep 1

    echo "=== Starting window manager ==="
    DISPLAY="$DISPLAY_NUM" openbox >"$OUT_DIR/ui_test_openbox.log" 2>&1 &
    OPENBOX_PID=$!
    sleep 1
fi

# Project-local GStreamer (same prefix run_new_gstreamer.sh uses): the system
# GStreamer is the wrong version and the app may not even load against it.
GST_PREFIX="${GCS_GST_PREFIX:-$REPO_ROOT/gstreamer/install}"
for d in "$GST_PREFIX"/lib/*-linux-gnu "$GST_PREFIX/lib64" "$GST_PREFIX/lib"; do
    if [ -e "$d/libgstreamer-1.0.so.0" ]; then
        export GST_PLUGIN_SYSTEM_PATH_1_0="$d/gstreamer-1.0"
        export GST_PLUGIN_PATH=
        export LD_LIBRARY_PATH="$d"
        break
    fi
done

# Never let test audio reach the real speakers: use a null sink (created on
# demand, e.g. after a reboot) unless the caller already chose a PULSE_SINK.
if [ -z "${PULSE_SINK:-}" ]; then
    if ! pactl list short sinks 2>/dev/null | grep -q $'\tgcs_null\t'; then
        pactl load-module module-null-sink sink_name=gcs_null \
            sink_properties=device.description=gcs_null >/dev/null 2>&1
    fi
    export PULSE_SINK=gcs_null
fi

# Throwaway per-run state: config dir and test-API socket.
RUN_DIR="$(mktemp -d "${TMPDIR:-/tmp}/gcs-ui-test.XXXXXX")"
mkdir -p "$RUN_DIR/config/gpu-cine-studio"
if [ -n "${GCS_TEST_CONFIG_SEED:-}" ]; then
    cp -r "$GCS_TEST_CONFIG_SEED"/. "$RUN_DIR/config/gpu-cine-studio/"
fi
export XDG_CONFIG_HOME="$RUN_DIR/config"

# Opt-in local control socket used by the *_api.py tests (harmless otherwise).
export GCS_TEST_API=1
export GCS_TEST_API_SOCKET="$RUN_DIR/api.sock"
export GCS_API_SOCKET="$GCS_TEST_API_SOCKET"
export GCS_APP_LOG="$APP_LOG"

# Never leave core dumps behind (systemd-coredump ignores ulimit -c 0).
ulimit -c 0
export GCS_CRASH_NO_CORE=1

echo "=== Launching app with accessibility enabled ==="
DISPLAY="$DISPLAY_NUM" \
QT_ACCESSIBILITY=1 \
QT_LINUX_ACCESSIBILITY_ALWAYS_ON=1 \
"$BUILD_DIR/gpu-cine-studio" >"$APP_LOG" 2>&1 &
APP_PID=$!
sleep 4

if ! kill -0 "$APP_PID" 2>/dev/null; then
    echo "FAIL: app did not start - see $APP_LOG" >&2
    exit 1
fi

echo "=== Running $TEST_SCRIPT ${EXTRA_ARGS[*]:-} ==="
cd "$SCRIPT_DIR"
DISPLAY="$DISPLAY_NUM" python3 "$TEST_SCRIPT" "${EXTRA_ARGS[@]}"
RESULT=$?

# Give you a moment to actually look at the app before cleanup closes it -
# otherwise the window vanishes the instant the script finishes.
sleep 3

if [ $RESULT -ne 0 ]; then
    # Capture unconditionally - even if the app already quit/crashed, the
    # screen state at failure time (what WAS on top, stray dialogs, focus)
    # is exactly what's needed to diagnose why.
    echo "=== Saving failure screenshot ==="
    DISPLAY="$DISPLAY_NUM" import -window root "$OUT_DIR/ui_test_failure.png" 2>/dev/null
    echo "Screenshot: $OUT_DIR/ui_test_failure.png"
fi

if [ $RESULT -eq 0 ]; then
    echo ""
    echo "RESULT: PASS"
else
    echo ""
    echo "RESULT: FAIL (exit $RESULT)"
fi

exit $RESULT
