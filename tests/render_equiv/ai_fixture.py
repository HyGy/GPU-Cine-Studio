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
    shape[, element type: 1 = f32, 6 = i32, 9 = bool]), nodes: (op, inputs, output[, attributes]), constants: (name, shape, f32 bytes)."""
    def port(name, shape, kind=1):
        dims = b"".join(_f(1, _f(1, d) if isinstance(d, int) else _f(2, d)) for d in shape)
        return _f(1, name) + _f(2, _f(1, _f(1, kind) + _f(2, dims)))

    def attribute(name, v):                     # a whole number or a list of them
        return _f(1, name) + (_f(3, v) + _f(20, 2) if isinstance(v, int) else b"".join(_f(8, i) for i in v) + _f(20, 7))

    def node(op, ins, output, attributes=None):
        return b"".join(_f(1, i) for i in ins) + _f(2, output) + _f(3, op + output) + _f(4, op) \
            + b"".join(_f(5, attribute(*a)) for a in (attributes or {}).items())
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


def tracking_model(srv, id, runtimes, **kw):
    """All four networks of SAM 2.1, as small ones that look at the picture: the object is whatever is
    bright in it. Of the three answers to a click the last one is only the left half (a part)."""
    import numpy as np
    z = lambda *s: bytes(4 * int(np.prod(s)))  # noqa: E731
    one = lambda *s: np.ones(s, "<f4").tobytes()  # noqa: E731
    feats = [("feats0", [1, 32, 256, 256]), ("feats1", [1, 64, 128, 128]), ("feats2", [1, 256, 64, 64])]
    rest = feats[1:] + [("pos2", [1, 256, 64, 64])]
    encoder = _onnx([("pixel_values", [1, 3, 1024, 1024])],
                    [("AveragePool", ["pixel_values"], "small", {"kernel_shape": [4, 4], "strides": [4, 4]}),
                     ("ReduceMean", ["small"], "bright", {"axes": [1], "keepdims": 1}), ("Mul", ["bright", "wide"], "feats0"),
                     ("ReduceMax", ["pixel_values"], "most")] + [("Mul", ["most", "c" + n], n) for n, _ in rest], feats + rest[2:],
                    [("wide", [1, 32, 1, 1], one(1, 32, 1, 1))] + [("c" + n, s, z(*s)) for n, s in rest])
    half = np.tile(np.where(np.arange(256) < 128, 20, -20).astype("<f4"), (256, 1))
    decoder = _onnx(feats + [("input_points", [1, 1, "p", 2]), ("input_labels", [1, 1, "p"], 6)],
                    [("ReduceMean", ["feats0"], "bright", {"axes": [1], "keepdims": 1}), ("Sub", ["bright", "limit"], "over"), ("Mul", ["over", "ten"], "sure"),
                     ("Min", ["sure", "half"], "part"), ("Concat", ["sure", "sure", "part"], "/Where_output_0", {"axis": 1}),
                     ("ConvTranspose", ["sure", "each"], "high_res_masks", {"strides": [4, 4]}),
                     ("ReduceMax", ["sure"], "object_score_logits", {"axes": [2, 3], "keepdims": 0}),
                     ("Identity", ["scores"], "iou_scores"), ("Identity", ["pointer"], "object_pointer")],
                    [("high_res_masks", [1, 1, 1024, 1024]), ("iou_scores", [1, 1, 3]), ("object_pointer", [1, 1, 256]), ("object_score_logits", [1, 1])],
                    [("limit", [1], np.array([0.5], "<f4").tobytes()), ("ten", [1], np.array([10], "<f4").tobytes()), ("half", [1, 1, 256, 256], half.tobytes()),
                     ("each", [1, 1, 4, 4], one(1, 1, 4, 4)), ("scores", [1, 1, 3], np.array([0.9, 0.8, 0.7], "<f4").tobytes()), ("pointer", [1, 1, 256], z(1, 1, 256))])
    remember = _onnx([("vision_features", [1, 256, 64, 64]), ("pred_masks_high_res", [1, 1, 1024, 1024]), ("object_score_logits", [1, 1]), ("is_mask_from_pts", [1], 9)],
                     [("Identity", ["none"], "memory_tokens"), ("Identity", ["none"], "memory_pos_enc")],
                     [("memory_tokens", [4096, 1, 64]), ("memory_pos_enc", [4096, 1, 64])], [("none", [4096, 1, 64], z(4096, 1, 64))])
    many = lambda n, m: [(n, [m, 1, 64]), (n + "_position_embeddings", [m, 1, 64])]  # noqa: E731
    recall = _onnx([("current_vision_features", [4096, 1, 256]), ("current_vision_position_embeddings", [4096, 1, 256])] + many("spatial_memory", "s") + many("pointer_memory", "p"),
                   [("Identity", ["current_vision_features"], "conditioned_features")], [("conditioned_features", [4096, 1, 256])])
    return entry(srv, id, task="object-mask", summary="A test model.", attribution="", trainingData="None.", runtimes=runtimes,
                 files=[srv.file("vision_encoder.onnx", encoder), srv.file("mask_decoder.onnx", decoder), srv.file("memory_encoder.onnx", remember),
                        srv.file("memory_attention.onnx", recall), srv.file("memory.bin", z(1216)), srv.file("pointer_times.bin", z(16448))], **kw)


def parts_model(srv, id, runtimes, **kw):
    """The ports of the models that say what is where (150 classes); always answers: sky above,
    below road on the left and a car on the right."""
    import numpy as np
    scores = np.zeros((1, 150, 8, 8), "<f4")
    scores[0, 2, :4], scores[0, 6, 4:, :4], scores[0, 20, 4:, 4:] = 9, 9, 9
    return entry(srv, id, task="picture-parts", summary="A test model.", attribution="", trainingData="None.", runtimes=runtimes, files=[srv.file(id + ".onnx", _onnx(
        [("pixel_values", [1, 3, 512, 512])], [("Identity", ["scores"], "logits")], [("logits", [1, 150, 8, 8])], [("scores", [1, 150, 8, 8], scores.tobytes())]))], **kw)


def depth_model(srv, id, runtimes, **kw):
    """Distances: near on the left, far on the right."""
    import numpy as np
    d = np.tile(np.linspace(9, 1, 28, dtype="<f4"), (28, 1))
    return entry(srv, id, task="depth", summary="A test model.", attribution="", trainingData="None.", runtimes=runtimes, files=[srv.file(id + ".onnx", _onnx(
        [("pixel_values", [1, 3, 518, 518])], [("Identity", ["d"], "predicted_depth")], [("predicted_depth", [1, 28, 28])], [("d", [1, 28, 28], d.tobytes())]))], **kw)


def motion_model(srv, id, runtimes, **kw):
    """In place of SEA-RAFT: nothing moves, whatever the pictures are."""
    import numpy as np
    d = np.zeros((1, 2, 720, 960), "<f4")
    return entry(srv, id, task="motion", summary="A test model.", attribution="", trainingData="None.", runtimes=runtimes, files=[srv.file(id + ".onnx", _onnx(
        [("first", [1, 3, 720, 960]), ("second", [1, 3, 720, 960])], [("Identity", ["d"], "flow")], [("flow", [1, 2, 720, 960])], [("d", [1, 2, 720, 960], d.tobytes())]))], **kw)


def edge_model(srv, id, runtimes, **kw):
    """In place of ViTMatte: near the edge what is bright belongs to the object. Its sizes are open, as ViTMatte's are."""
    import numpy as np
    dims = ["batch_size", "num_channels", "height", "width"]
    net = _onnx([("pixel_values", dims)], [("Conv", ["pixel_values", "weights", "bias"], "sure"), ("Sigmoid", ["sure"], "alphas")], [("alphas", dims)],
                [("weights", [1, 4, 1, 1], np.array([9, 9, 9, 0], "<f4").tobytes()), ("bias", [1], np.array([0], "<f4").tobytes())])
    return entry(srv, id, task="mask-edges", summary="A test model.", attribution="", trainingData="None.", runtimes=runtimes,
                 fixed={"batch_size": 1, "num_channels": 4, "height": 512, "width": 512}, files=[srv.file("edges.onnx", net)], **kw)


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
