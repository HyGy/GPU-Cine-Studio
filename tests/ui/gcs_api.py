#!/usr/bin/env python3
"""Client for GPU Cine Studio's opt-in local automation API (TestApiServer).

The app only opens this socket when started with GCS_TEST_API=1 (or
--test-api) - see src/core/TestApiServer.{h,cpp} and src/main.cpp. Unix
domain socket only, newline-delimited JSON, one request per line.

Usage as a library:
    from gcs_api import GcsApi
    api = GcsApi()
    api.eval("root.currentWorkspace")
    api.wait_for("root.isProjectOpen === true")

Usage as a CLI:
    python3 gcs_api.py ping
    python3 gcs_api.py eval 'root.currentWorkspace'
    python3 gcs_api.py exec 'root.loadProject("/path/to/project.gpucs"); return true;'
"""
import glob
import json
import os
import socket
import sys
import time


class GcsApiError(Exception):
    pass


def _default_socket_path():
    # run_ui_test.sh starts the app with a per-run socket and exports it -
    # prefer that over "newest socket anywhere", which could be another
    # (e.g. your own) running instance.
    for var in ("GCS_API_SOCKET", "GCS_TEST_API_SOCKET"):
        if os.environ.get(var):
            return os.environ[var]
    runtime_dir = os.environ.get("XDG_RUNTIME_DIR") or "/tmp"
    candidates = sorted(
        glob.glob(os.path.join(runtime_dir, "gpu-cine-studio-*.sock")),
        key=os.path.getmtime,
        reverse=True,
    )
    if not candidates:
        raise GcsApiError(
            f"no gpu-cine-studio-*.sock found under {runtime_dir} - "
            "is the app running with GCS_TEST_API=1?"
        )
    return candidates[0]


class GcsApi:
    last = None          # the last opened connection, for settle()

    def __init__(self, socket_path=None, timeout=10.0):
        GcsApi.last = self
        self.socket_path = socket_path or _default_socket_path()
        # The app opens the socket late in its start-up (after the decoder
        # detection), which takes longer on a loaded machine: wait for it.
        deadline = time.monotonic() + 60
        while True:
            self._sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            self._sock.settimeout(timeout)
            try:
                self._sock.connect(self.socket_path)
                break
            except (FileNotFoundError, ConnectionRefusedError):
                self._sock.close()
                if time.monotonic() > deadline:
                    raise
                time.sleep(0.25)
        self._buf = b""
        self._next_id = 1

    def close(self):
        self._sock.close()

    def _recv_line(self):
        while b"\n" not in self._buf:
            chunk = self._sock.recv(65536)
            if not chunk:
                raise GcsApiError("connection closed by server")
            self._buf += chunk
        line, self._buf = self._buf.split(b"\n", 1)
        return line

    def call(self, cmd, **kwargs):
        req_id = self._next_id
        self._next_id += 1
        req = {"id": req_id, "cmd": cmd}
        req.update(kwargs)
        self._sock.sendall((json.dumps(req) + "\n").encode("utf-8"))
        line = self._recv_line()
        resp = json.loads(line.decode("utf-8"))
        if not resp.get("ok"):
            raise GcsApiError(f"{cmd} failed: {resp.get('error')}")
        return resp.get("result")

    def eval(self, expr):
        return self.call("eval", expr=expr)

    def exec(self, src):
        return self.call("exec", src=src)

    def touchpad(self, x, y, dy=0, dx=0, n=1, ctrl=False):
        """Two fingers at a screen point: n amounts of dy / dx (a mouse notch is 120)."""
        return self.call("touchpad", x=x, y=y, dx=dx, dy=dy, n=n, ctrl=ctrl)

    def state(self):
        return self.call("state")

    def screenshot(self, path):
        return self.call("screenshot", path=path)

    def tool(self, name, arguments=None, source=None, client=None):
        """Calls one edit tool (ToolRegistry -> EditCommands) and returns its
        JSON result: {"ok": true, "applied", "revision", "undoLabel"?, ...}
        or {"ok": false, "error": {"code", "message", ...}}. source="ai"
        makes the undo step "AI: <label>" as an MCP call would."""
        kwargs = {"name": name, "arguments": arguments or {}}
        if source:
            kwargs["source"] = source
        if client:
            kwargs["client"] = client
        return self.call("tool", **kwargs)

    def tools(self):
        return self.call("tools")

    def quit(self):
        return self.call("quit")

    def _long(self, timeout, cmd, **kwargs):
        old = self._sock.gettimeout()
        self._sock.settimeout(max(old or 0, timeout + 10))
        try:
            return self.call(cmd, timeoutMs=int(timeout * 1000), **kwargs)
        finally:
            self._sock.settimeout(old)

    def wait_for(self, expr, timeout=30.0, poll=None):
        """Returns expr's value as soon as it is true. The app checks it after
        every event it handles and answers at once - nothing is polled here."""
        return self._long(timeout, "waitFor", expr=expr)

    def settle(self, quiet="", rest=0.034, timeout=3.0, delayed=False):
        """Waits until the app has handled all the input sent so far (xdotool),
        `quiet` (an expression) is true and no window draws new frames.
        delayed=True: also until the app's own delayed steps ran (one-shot QML
        Timers: a debounced save, node pictures, the end of a wheel burst).
        -> {"ms", "rest", "busy"}; rest False = still busy at the timeout.
        Use this after an action instead of time.sleep(); for a result that
        is made in the background wait for that result with wait_for()."""
        return self._long(timeout, "settle", expr=quiet, restMs=int(rest * 1000), delayed=delayed)


def settle(quiet="", timeout=3.0):
    """GcsApi.settle() on the last opened connection, the app's own delayed
    steps included: the replacement of a time.sleep() after an action."""
    r = GcsApi.last.settle(quiet, timeout=timeout, delayed=True)
    if not r.get("rest"):       # not a failure, but this is what makes a test slow
        print(f"  (still busy after {timeout:g} s: {r.get('busy')}, line {sys._getframe(1).f_lineno})", flush=True)
    return r


def _main(argv):
    if len(argv) < 2:
        print(__doc__)
        return 1
    cmd = argv[1]
    api = GcsApi()
    try:
        if cmd == "eval":
            result = api.eval(argv[2])
        elif cmd == "exec":
            result = api.exec(argv[2])
        elif cmd == "screenshot":
            result = api.screenshot(argv[2])
        else:
            result = api.call(cmd)
        print(json.dumps(result, indent=2))
    finally:
        api.close()
    return 0


if __name__ == "__main__":
    sys.exit(_main(sys.argv))
