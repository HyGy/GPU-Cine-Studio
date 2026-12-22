#!/bin/bash
# Runs one MCP test (tests/mcp/test_mcp_*.py) through tests/ui/run_ui_test.sh
# with the MCP isolation on:
#   GCS_TEST_MCP=1     isolated XDG_RUNTIME_DIR (PulseAudio/D-Bus pinned to the
#                      real ones) - the test's sockets never land next to your
#                      own windows, and the relay under test never sees them
#   GCS_TEST_NO_APP=1  the test starts/quits its own instances
#   GCS_TEST_NO_ATSPI=1, own virtual display (GCS_TEST_DISPLAY, default :96)
#
# Usage: tests/mcp/run_mcp_test.sh [test_mcp_transport.py] [args...]
# Environment: GCS_BUILD_DIR, GCS_TEST_DISPLAY, GCS_TEST_OUT_DIR (logs), as
# for run_ui_test.sh.
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
TEST="${1:-test_mcp_transport.py}"
[ $# -gt 0 ] && shift
case "$TEST" in */*) ;; *) TEST="$HERE/$TEST" ;; esac

export GCS_TEST_MCP=1
export GCS_TEST_NO_APP=1
export GCS_TEST_NO_ATSPI=1
export GCS_TEST_DISPLAY="${GCS_TEST_DISPLAY:-:96}"
export GCS_TEST_SCREEN="${GCS_TEST_SCREEN:-1920x1080}"   # on 900 lines the audio tracks are below the screen
exec "$HERE/../ui/run_ui_test.sh" --virtual "$TEST" "$@"
