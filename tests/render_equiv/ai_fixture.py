"""Shared by the AI model tests: a file server of our own on 127.0.0.1, model
lists that point to it, a tiny ONNX model, a second window of the app."""
import hashlib
import http.server
import json
import os
import re
import subprocess
import sys
import threading

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import test_app_clip_monitor as C  # noqa: E402
from gcs_api import GcsApi, settle  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(HERE))
DATA = os.path.join(os.environ["XDG_DATA_HOME"], "gpu-cine-studio")


class Files:
    """Serves files[path] = bytes. how[path] = a dict that changes the answer:
    status, ranges=False, hold=<bytes before it waits for `release`>,
    cut=<bytes before the connection breaks>."""

    def __init__(self):
        self.files, self.how, self.asked = {}, {}, []
        self.release = threading.Event()
        me = self

        class Handler(http.server.BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.1"

            def do_GET(self):
                me.answer(self)

            def log_message(self, *a):
                pass
        self.server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self.server.daemon_threads = True
        threading.Thread(target=self.server.serve_forever, daemon=True).start()
        self.url = f"http://127.0.0.1:{self.server.server_port}/"

    def answer(self, h):
        path = h.path.lstrip("/")
        how = self.how.get(path, {})
        self.asked.append((path, {k.lower(): v for k, v in h.headers.items()}))
        body = self.files.get(path)
        h.close_connection = True
        status = how.get("status", 200 if body is not None else 404)
        if status != 200:
            h.send_response(status)
            h.send_header("Content-Length", "5")
            h.end_headers()
            h.wfile.write(b"error")
            return
        start, m = 0, re.match(r"bytes=(\d+)-$", h.headers.get("Range", ""))
        if m and how.get("ranges", True):
            start = int(m.group(1))
            h.send_response(206)
            h.send_header("Content-Range", f"bytes {start}-{len(body) - 1}/{len(body)}")
        else:
            h.send_response(200)
        h.send_header("Content-Length", str(len(body) - start))
        h.end_headers()
        try:
            stop = how.get("hold", how.get("cut"))
            if stop is not None and stop > start:
                h.wfile.write(body[start:stop])
                h.wfile.flush()
                if "cut" in how:
                    return
                self.release.wait(60)
                start = stop
            h.wfile.write(body[start:])
        except OSError:
            pass    # the app hung up (cancel)

    def file(self, name, body):
        """Puts it on the server; -> its entry for the list."""
        self.files[name] = body
        return {"name": name, "url": self.url + name, "size": len(body), "sha256": hashlib.sha256(body).hexdigest()}


def entry(srv, id, **kw):
    e = {"id": id, "name": id.capitalize() + " model", "version": "1.0", "author": "Nobody", "homepage": srv.url,
         "licence": {"name": "Free", "url": srv.url}, "devices": ["gpu", "cpu"]}
    e.update(kw)
    return e


def model(srv, id, body, runtimes, **kw):
    return entry(srv, id, task="test", summary="A test model.", attribution="", trainingData="None.",
                 runtimes=runtimes, files=[srv.file(id + ".onnx", body)], **kw)


def set_list(api, runtimes, models):
    """Hands the list to the app (AiModels.setForTests)."""
    error = api.eval("AiModels.setForTests(%s)" % json.dumps(json.dumps({"schema": 1, "runtimes": runtimes, "models": models})))
    if error:
        raise RuntimeError("list refused: " + error)


def tiny_model():
    """x [1,4,n,n], s [1,2] (f32) -> y = x*x (matrices) + x, t = s + s; the
    protobuf bytes written by hand."""
    def varint(n):
        out = b""
        while True:
            n, low = n >> 7, n & 127
            out += bytes([low | (128 if n else 0)])
            if not n:
                return out

    def f(number, value):
        if isinstance(value, int):
            return varint(number << 3) + varint(value)
        value = value.encode() if isinstance(value, str) else value
        return varint(number << 3 | 2) + varint(len(value)) + value

    def port(name, shape):
        dims = b"".join(f(1, f(1, d) if isinstance(d, int) else f(2, d)) for d in shape)
        return f(1, name) + f(2, f(1, f(1, 1) + f(2, dims)))

    def node(op, inputs, output):
        return b"".join(f(1, i) for i in inputs) + f(2, output) + f(3, op + output) + f(4, op)
    graph = f(1, node("MatMul", ["x", "x"], "m")) + f(1, node("Add", ["m", "x"], "y")) + f(1, node("Add", ["s", "s"], "t")) \
        + f(2, "tiny") + f(11, port("x", [1, 4, "n", "n"])) + f(11, port("s", [1, 2])) \
        + f(12, port("y", [1, 4, "n", "n"])) + f(12, port("t", [1, 2]))
    return f(1, 8) + f(7, graph) + f(8, f(1, "") + f(2, 13))


class Window:
    """A second window of the program with the same data folder."""

    def __init__(self, name):
        socket = os.path.join(os.environ["GCS_RUN_DIR"], name + ".sock")
        env = dict(os.environ, GCS_TEST_API_SOCKET=socket, GCS_MCP_RUNTIME_DIR=os.path.join(os.environ["GCS_RUN_DIR"], name))
        self.log = open(os.path.join(os.path.dirname(os.environ["GCS_APP_LOG"]), name + "_app.log"), "w")
        self.proc = subprocess.Popen([os.environ["GCS_APP_BIN"]], env=env, stdout=self.log, stderr=self.log)
        with open(os.environ["GCS_APP_PID_FILE"], "a") as f:
            f.write(f"{self.proc.pid}\n")
        first = GcsApi.last
        self.api = GcsApi(socket_path=socket, timeout=60)
        GcsApi.last = first     # settle() stays with the first window
        self.api.wait_for("!!editingWorkspaceLoader.item", 60)

    def close(self):
        """As the user closes it."""
        self.api.exec("Qt.callLater(root.close); return true;")
        self.proc.wait(30)


def item(api, id, prop):
    return api.eval(f"AiModels.item({json.dumps(id)}).{prop}")


def wait_state(api, id, *states, timeout=60):
    api.wait_for(f"{json.dumps(list(states))}.indexOf(AiModels.item({json.dumps(id)}).state) >= 0", timeout)
    return item(api, id, "state")


def click(api, name):
    """A real click on the named item of the settings window."""
    settle()
    r = C.rect(api, "settingsWindow.contentItem", name)
    if not r or not r[4]:
        raise RuntimeError(f"{name} is not there: {r}")
    C.click(api, r[0] + r[2] / 2, r[1] + r[3] / 2)


def text(api, name):
    return C.find(api, "settingsWindow.contentItem", name, "o.visible ? o.text : ''")
