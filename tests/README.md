# Tests

One command runs them and shows a table (which passed, which failed, how long
each took):

```
tests/run_tests.sh
```

It builds what it needs into `build-tests/` (never `build/`), makes its own
silent test media (and keeps its own shader cache there), and runs on invisible virtual displays with the sound going
to a null sink and a throwaway settings folder. You can keep working while it
runs; your settings, projects and videos are not used.

## Choosing what to run

```
tests/run_tests.sh --list                        all groups and tests
tests/run_tests.sh                               the main tests
tests/run_tests.sh colour                        one group
tests/run_tests.sh colour-tab                    all parts of the Colour tab test
tests/run_tests.sh colour-scopes                 one part of it
tests/run_tests.sh unit windows                  several groups
tests/run_tests.sh esc-windows                   one test
tests/run_tests.sh colour-nodes:cpu              one test, CPU timeline only
tests/run_tests.sh --mode gl                     everything, GL timeline only
tests/run_tests.sh grade-graph-match/compat      one sub-test
tests/run_tests.sh edit-operations/effects       one edit scenario
tests/run_tests.sh unit-time-format/<function>   one QtTest function
tests/run_tests.sh --all                         also the long ones
```

Tests that matter in both timeline modes run twice, as `name:gl` and
`name:cpu`. Other options: `-j N` (tests at once, default 3), `--repeat N`
(for a test that fails only sometimes), `--no-build`, `--help`.

## Watching a test

```
tests/run_tests.sh --watch esc-windows       (same as --show)
```

The app appears in a window on your desktop while the test works in it. It is
still a separate display with its own mouse and keyboard, and sound stays off.
**Do not move the mouse over that window or click in it** - that can make
checks fail. Tests run one at a time and every check is printed as it happens
(`-v` prints the checks without the window). Needs `xserver-xephyr`. Unit and
GPU-comparison tests have no window.

Ctrl+C stops the run, ends what it started and still prints the table.

## Results

Every run gets its own folder, `test_results/<date>_<time>/` (not in git,
never deleted automatically):

- `summary.txt` (the table) and `summary.json`
- `<test>.log` - the full output; for a failure the error summary is at the top
- `<test>/` - the app's own log and screenshots of that test
- `build-*.log` - build output

Results: `PASS`, `FAIL`, `TIMEOUT`, `SKIP` (something is missing on this
computer; the reason says what to install), `STOPPED` / `NOT RUN` (Ctrl+C).
The exit code is 0 only when nothing failed.
`ai-worker` needs ONNX Runtime once: `scripts/fetch-onnxruntime.sh`.

## One-time setup

```
sudo apt install xvfb openbox xdotool imagemagick ffmpeg pulseaudio-utils \
    python3-pyatspi python3-numpy dbus
```

GStreamer must be built in `gstreamer/install/` (`scripts/build-gstreamer.sh`);
the system GStreamer is never used. A git worktree without its own copy uses the
main checkout's.

## Adding a test

Add one entry to `tests/manifest.py` (its header explains the fields). The
scripts themselves stay where they are:

| Folder | What is in it |
|---|---|
| `unit/` | QtTest programs |
| `ui/` | tests that drive the app (test API and AT-SPI), golden files |
| `render_equiv/` | tests run inside the app; preview against render |
| `mcp/` | the AI control (MCP) tests |
| `gpu_equiv/`, `wipe_equiv/` | GPU against CPU, pixel by pixel |
| `uaf_canary/` | checks whether a GStreamer crash workaround is still needed |
| `runner/` | the runner itself |

## Running one script by hand

`tests/ui/run_ui_test.sh <script>` still runs a single UI script against
`build/`; `--real` shows it on your own screen, `GCS_TEST_XSERVER=Xephyr` in a
window. The header of the script lists its environment variables.

### Recording a UI test

Instead of writing a script, you can record yourself:

```
tests/ui/run_ui_test.sh --real record.py <name>      # Ctrl+Alt+R stops
tests/ui/run_ui_test.sh --real replay.py <name> --dry-run
tests/ui/run_ui_test.sh --real replay.py <name>
```

Clicks, double clicks, drags, typing and paste are stored by the widget's
accessible name (not by pixel position) in `tests/ui/recordings/<name>.json`.
If the recorder warns that a click did not hit a widget, click again; replay
refuses such points unless given `--allow-raw-points`. Widgets need
`Accessible.name` / `Accessible.role` in the QML to be found. Recordings are not
part of `tests/run_tests.sh`.
