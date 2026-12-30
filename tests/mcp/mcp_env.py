#!/usr/bin/env python3
"""Test environment helpers for tests/mcp (run through run_mcp_test.sh).

The runner (tests/ui/run_ui_test.sh with GCS_TEST_MCP=1 GCS_TEST_NO_APP=1)
provides an isolated XDG_RUNTIME_DIR, XDG_CONFIG_HOME, the own display and
GCS_APP_BIN / GCS_APP_PID_FILE / GCS_RUN_DIR. This module starts and quits
app instances with that environment, writes every PID it starts into
GCS_APP_PID_FILE (the runner kills them on exit; nothing else is ever
killed), waits for <pid>.sock and activates windows with xdotool on the
test display only.
"""
import json
import os
import signal
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
UI_DIR = os.path.join(os.path.dirname(HERE), "ui")
# Appended, not prepended: tests/ui/inspect.py would shadow the stdlib module.
if UI_DIR not in sys.path:
    sys.path.append(UI_DIR)

from gcs_api import GcsApi, GcsApiError  # noqa: E402

# One JSON file per tool, plus get_status (built into the server).
TOOL_COUNT = 1 + len([f for f in os.listdir(os.path.join(HERE, "..", "..", "src", "core", "ai", "schemas"))
                      if f.endswith(".json")])
# the ones that only look (get_status is one of them)
READ_ONLY_COUNT = 1 + sum('"readOnlyHint": true' in open(os.path.join(HERE, "..", "..", "src", "core", "ai", "schemas", f)).read()
                          for f in os.listdir(os.path.join(HERE, "..", "..", "src", "core", "ai", "schemas")) if f.endswith(".json"))


def need(var):
    v = os.environ.get(var)
    if not v:
        raise SystemExit(f"FAIL: {var} is not set - run this through tests/mcp/run_mcp_test.sh")
    return v


APP_BIN = need("GCS_APP_BIN")
PID_FILE = need("GCS_APP_PID_FILE")
RUN_DIR = need("GCS_RUN_DIR")
OUT_DIR = os.environ.get("GCS_TEST_OUT_DIR", "/tmp")
DISPLAY = need("DISPLAY")
RT_DIR = os.path.join(need("XDG_RUNTIME_DIR"), "gpu-cine-studio")

if DISPLAY in (":0", ":0.0"):
    raise SystemExit("FAIL: refusing to run on display :0")
if os.environ.get("GCS_MCP_RUNTIME_DIR"):
    raise SystemExit("FAIL: GCS_MCP_RUNTIME_DIR is set - the MCP tests need the XDG_RUNTIME_DIR layout")


def log(*a):
    print(*a, flush=True)


def base_env():
    env = dict(os.environ)
    for k in ("GCS_API_SOCKET", "GCS_TEST_API_SOCKET", "QT_ACCESSIBILITY",
              "QT_LINUX_ACCESSIBILITY_ALWAYS_ON", "GCS_MCP_SERVER"):
        env.pop(k, None)
    env["GCS_CRASH_NO_CORE"] = "1"
    # No connection-approval prompt unless a test asks for it
    # (Instance(..., env={"GCS_MCP_ASK": "1"})).
    env["GCS_MCP_ASK"] = "0"
    # ... and no "introduce" before the first tool ({"GCS_MCP_INTRODUCE": "1"}: test_mcp_settings.py)
    env["GCS_MCP_INTRODUCE"] = "0"
    env.setdefault("PULSE_SINK", "gcs_null")
    return env


def sock_path(pid):
    return os.path.join(RT_DIR, f"{pid}.sock")


def json_path(pid):
    return os.path.join(RT_DIR, f"{pid}.json")


def read_json(pid):
    try:
        with open(json_path(pid)) as f:
            return json.load(f)
    except (OSError, ValueError):
        return None


def wait_until(pred, timeout, what, poll=0.1):
    deadline = time.monotonic() + timeout
    last = None
    while time.monotonic() < deadline:
        last = pred()
        if last:
            return last
        time.sleep(poll)
    raise AssertionError(f"timed out after {timeout}s waiting for {what} (last: {last!r})")


_counter = [0]


class Instance:
    """One app instance with the test API on a per-instance socket."""

    def __init__(self, name, args=(), env=None):
        _counter[0] += 1
        self.name = name
        self.tag = f"{name}{_counter[0]}"
        self.args = list(args)
        self.extra_env = env or {}
        self.proc = None
        self.api = None
        self.api_sock = os.path.join(RUN_DIR, f"api-{self.tag}.sock")
        self.log_path = os.path.join(OUT_DIR, f"mcp_app_{self.tag}.log")

    @property
    def pid(self):
        return self.proc.pid

    def start(self, timeout=90):
        env = base_env()
        env.update({"GCS_TEST_API": "1", "GCS_TEST_API_SOCKET": self.api_sock})
        env.update(self.extra_env)
        logf = open(self.log_path, "wb")
        self.proc = subprocess.Popen([APP_BIN, *self.args], env=env, stdout=logf,
                                     stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL)
        logf.close()
        with open(PID_FILE, "a") as f:
            f.write(f"{self.proc.pid}\n")
        log(f"  started {self.name} pid {self.proc.pid} (log {self.log_path})")

        def api_up():
            if self.proc.poll() is not None:
                raise AssertionError(f"{self.name} exited early (rc {self.proc.returncode}), see {self.log_path}")
            if not os.path.exists(self.api_sock):
                return None
            try:
                a = GcsApi(self.api_sock, timeout=10)
                a.call("ping")
                return a
            except (OSError, GcsApiError):
                return None
        self.api = wait_until(api_up, timeout, f"{self.name} test API")
        return self

    def wait_mcp(self, timeout=30):
        wait_until(lambda: os.path.exists(sock_path(self.pid)) and read_json(self.pid), timeout,
                   f"{self.name} MCP socket + discovery file")
        return self

    def eval(self, expr):
        return self.api.eval(expr)

    def exec(self, src):
        return self.api.exec(src)

    def window_id(self, timeout=30):
        xenv = {**os.environ, "DISPLAY": DISPLAY}

        def find():
            # --pid only: combined with --name, xdotool matches ANY criterion.
            r = subprocess.run(["xdotool", "search", "--onlyvisible", "--pid", str(self.pid)],
                               capture_output=True, text=True, env=xenv)
            for w in r.stdout.split():
                name = subprocess.run(["xdotool", "getwindowname", w], capture_output=True,
                                      text=True, env=xenv).stdout
                if "GPU Cine Studio" in name:
                    return w
            return None
        return wait_until(find, timeout, f"{self.name} window")

    def activate(self, timeout=15):
        """xdotool windowactivate on the TEST display; waits until the app
        recorded the activation in its discovery file."""
        xenv = {**os.environ, "DISPLAY": DISPLAY}
        before = (read_json(self.pid) or {}).get("lastActiveMs", 0)
        wid = self.window_id()
        active = subprocess.run(["xdotool", "getactivewindow"], env=xenv, capture_output=True,
                                text=True).stdout.strip()
        if active == wid:
            return   # already active: its activation is already recorded
        t0 = time.time() * 1000
        subprocess.run(["xdotool", "windowactivate", "--sync", wid], env=xenv,
                       capture_output=True, timeout=10)
        wait_until(lambda: (read_json(self.pid) or {}).get("lastActiveMs", 0) > max(before, t0 - 1),
                   timeout, f"{self.name} activation in its discovery file")

    def settle(self, quiet="", timeout=3.0):
        """After an action, instead of time.sleep(): input handled, delayed
        steps run, nothing drawn any more (GcsApi.settle)."""
        return self.api.settle(quiet, timeout=timeout, delayed=True)

    def quit(self, timeout=60):
        """Clean quit through the test API (main() then removes the socket +
        discovery file); SIGKILL only if it hangs."""
        if self.proc.poll() is None:
            try:
                self.api.exec("root.quitConfirmed = true; return true;")   # no "save the changes?" question
                self.api.quit()
            except (OSError, GcsApiError):
                pass
            try:
                self.proc.wait(timeout)
            except subprocess.TimeoutExpired:
                log(f"  {self.name} did not quit within {timeout}s - SIGKILL")
                os.kill(self.proc.pid, signal.SIGKILL)
                self.proc.wait()
        if self.api:
            self.api.close()
        log(f"  {self.name} pid {self.proc.pid} exited rc {self.proc.returncode}")
        return self.proc.returncode

    def kill(self):
        os.kill(self.proc.pid, signal.SIGKILL)
        self.proc.wait()
        if self.api:
            self.api.close()

    def load_project(self, path, clip_count, timeout=60):
        P = "root.timelinePanelRef"
        wait_until(lambda: self.eval(f"!!(editingWorkspaceLoader.item && {P})") is True, timeout,
                   f"{self.name} editing workspace")
        self.exec(f"root.loadProject({json.dumps(path)}); return true;")
        wait_until(lambda: self.eval(
            f"!!(root.isProjectOpen && editingWorkspaceLoader.item && {P} && !loadingDialog.visible"
            f" && {P}.clipsModel.count === {clip_count} && {P}.undoCount === 0)") is True,
            timeout, f"{self.name} project load")
        self.exec("root.autosaveEnabled = false; return true;")


def relay_cmd(*extra):
    return [APP_BIN, "--mcp", *extra]


def relay_env():
    env = base_env()
    env.pop("DISPLAY", None)       # the relay needs no display
    return env


def remove_autosaves(d):
    for root, _dirs, files in os.walk(d):
        for f in files:
            if ".autosave" in f:
                os.remove(os.path.join(root, f))
