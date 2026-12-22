#!/bin/bash
# THE entry point for the tests: runs them on virtual displays with sound off
# and prints a table. See tests/run_tests.sh --help and tests/README.md.
exec python3 -B "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/runner/runner.py" "$@"
