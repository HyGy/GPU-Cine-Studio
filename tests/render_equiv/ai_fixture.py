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
        start, m = 0, re.match(r"bytes=(\d+)-(\d*)$", h.headers.get("Range", ""))
        whole = len(body)
        if m and m.group(2):
            body = body[:int(m.group(2)) + 1]
        if m and how.get("ranges", True):
            start = int(m.group(1))
            h.send_response(206)
            h.send_header("Content-Range", f"bytes {start}-{len(body) - 1}/{whole}")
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


def set_list(api, runtimes, models, **more):
    """Hands the list to the app (AiModels.setForTests)."""
    error = api.eval("AiModels.setForTests(%s)" % json.dumps(json.dumps({"schema": 1, "runtimes": runtimes, "models": models, **more})))
    if error:
        raise RuntimeError("list refused: " + error)


def _varint(n):
    out = b""
    while True:
        n, low = n >> 7, n & 127
        out += bytes([low | (128 if n else 0)])
        if not n:
            return out


def _f(number, value):
    """One protobuf field."""
    if isinstance(value, int):
        return _varint(number << 3) + _varint(value)
    value = value.encode() if isinstance(value, str) else value
    return _varint(number << 3 | 2) + _varint(len(value)) + value


def _onnx(inputs, nodes, outputs, constants=()):
    """An ONNX file, its bytes written by hand. inputs / outputs: (name,
    shape[, element type: 1 = f32, 6 = i32]), nodes: (op, inputs, output), constants: (name, shape, f32 bytes)."""
    def port(name, shape, kind=1):
        dims = b"".join(_f(1, _f(1, d) if isinstance(d, int) else _f(2, d)) for d in shape)
        return _f(1, name) + _f(2, _f(1, _f(1, kind) + _f(2, dims)))

    def node(op, ins, output):
        return b"".join(_f(1, i) for i in ins) + _f(2, output) + _f(3, op + output) + _f(4, op)
    graph = b"".join(_f(1, node(*n)) for n in nodes) + _f(2, "made") \
        + b"".join(_f(5, b"".join(_f(1, d) for d in shape) + _f(2, 1) + _f(8, name) + _f(9, raw)) for name, shape, raw in constants) \
        + b"".join(_f(11, port(*i)) for i in inputs) + b"".join(_f(12, port(*o)) for o in outputs)
    return _f(1, 8) + _f(7, graph) + _f(8, _f(1, "") + _f(2, 13))


def tiny_model():
    """x [1,4,n,n], s [1,2] (f32) -> y = x*x (matrices) + x, t = s + s."""
    return _onnx([("x", [1, 4, "n", "n"]), ("s", [1, 2])],
                 [("MatMul", ["x", "x"], "m"), ("Add", ["m", "x"], "y"), ("Add", ["s", "s"], "t")],
                 [("y", [1, 4, "n", "n"]), ("t", [1, 2])])


def swap_model():
    """The ports of AutoLUT; always answers: red and blue change places."""
    import numpy as np
    n = 33
    at = np.linspace(0, 1, n, dtype="<f4")
    b, g, r = np.meshgrid(at, at, at, indexing="ij")
    return _onnx([("rgba_224", [1, 4, 224, 224]), ("stats_762", [1, 762])],
                 [("Identity", ["one"], "lut_1d"), ("Identity", ["three"], "lut_3d")],
                 [("lut_1d", [1, 3, 256]), ("lut_3d", [1, 3, n, n, n])],
                 [("one", [1, 3, 256], np.tile(np.linspace(0, 1, 256, dtype="<f4"), 3).tobytes()),
                  ("three", [1, 3, n, n, n], np.stack([b, g, r]).tobytes())])


def square_model():
    """The ports of DeepLPF; answers image * image (darker)."""
    return _onnx([("image", [1, 3, 512, 960])], [("Mul", ["image", "image"], "result")], [("result", [1, 3, 512, 960])])


def sam_model(srv, id, runtimes, **kw):
    """The two networks a click needs, with the ports of SAM 2.1; they always answer:
    a disc in the middle of what they are shown (three sizes, inside the second one). Its table is a part of a bigger file."""
    import numpy as np
    feats = [("feats0", [1, 32, 256, 256]), ("feats1", [1, 64, 128, 128]), ("feats2", [1, 256, 64, 64])]
    encoder = _onnx([("pixel_values", [1, 3, 1024, 1024])], [("ReduceMax", ["pixel_values"], "most")] + [("Mul", ["most", "c" + n], n) for n, _ in feats], feats,
                    [("c" + n, s, bytes(4 * int(np.prod(s)))) for n, s in feats])
    y, x = np.mgrid[0:256, 0:256]
    disc = np.stack([np.where((x - 127.5) ** 2 + (y - 127.5) ** 2 < r ** 2, 9, -9) for r in (50, 20, 8)]).astype("<f4")
    decoder = _onnx(feats + [("input_points", [1, 1, "p", 2]), ("input_labels", [1, 1, "p"], 6)],
                    [("Identity", ["disc"], "/Where_output_0"), ("ReduceMax", ["/Where_output_0"], "high_res_masks"),
                     ("Identity", ["sure"], "iou_scores")],
                    [("high_res_masks", [1, 1, 1, 1]), ("iou_scores", [1, 1, 3])],
                    [("disc", [1, 3, 256, 256], disc.tobytes()), ("sure", [1, 1, 3], np.array([0.9, 0.8, 0.1], "<f4").tobytes())])
    table = np.arange(1216, dtype="<f4").tobytes()
    srv.files["weights.bin"] = b"\1" * 1000 + table + b"\2" * 5000
    part = {"name": "memory.bin", "url": srv.url + "weights.bin", "offset": 1000, "size": len(table), "sha256": hashlib.sha256(table).hexdigest()}
    return entry(srv, id, task="object-mask", summary="A test model.", attribution="", trainingData="None.", runtimes=runtimes,
                 files=[srv.file("vision_encoder.onnx", encoder), srv.file("mask_decoder.onnx", decoder), part], **kw)


def real_runtimes(srv, libs):
    """The entries of the built-in list, served from `libs`."""
    runtimes = json.load(open(os.path.join(ROOT, "src", "core", "ml", "models.json")))["runtimes"]
    for r in runtimes:
        for f in r["files"]:
            srv.files[f["name"]] = open(os.path.join(libs, f["name"]), "rb").read()
            f["url"] = srv.url + f["name"]
    return runtimes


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
