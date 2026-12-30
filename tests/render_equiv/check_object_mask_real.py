#!/usr/bin/env python3
"""By hand, not in the test list: the Object Mask with the real networks, as it is used: clicks on
the first frame, tracking, fine edges, over the AI tools, on a clip of the timeline.

GCS_MASK_EVAL = a folder with models/<id with _> (the files of src/core/ml/models.json) and
frames/<scene>/%04d.jpg; compared with masks/<scene>/sam3 (made for every other frame). The
runtimes come from the user's data folder (read only). GCS_MASK_MODELS, GCS_MASK_BACKENDS
(nvidia | intel | cpu, one), GCS_MASK_TRACK = how many frames, GCS_MASK_SCENES = names.
Run through tests/render_equiv/run_app.sh (RE_TEST_SCRIPT).
"""
import json
import os
import subprocess
import sys
import threading
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
sys.path.append(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "gpu_equiv"))
sys.path.append(os.environ.get("GCS_MASK_SITE", ""))        # where OpenCV is (the runner hides the user's packages)
import cv2  # noqa: E402
import numpy as np  # noqa: E402
import ai_fixture as F  # noqa: E402
import maskfile as M  # noqa: E402
import test_app_mask_track as B  # noqa: E402
from clip_common import GcsApi, T  # noqa: E402
from test_app_grade_keyframes import ready  # noqa: E402

P, S = B.P, "root.objectTask"
EVAL = os.environ["GCS_MASK_EVAL"]
OUT = os.environ.get("GCS_MASK_OUT", os.path.join(EVAL, "out", "app"))
SCENES = {"person": [(1200, 430), (1190, 700)], "rider": [(1142, 365), (1138, 395)], "indoor": [(960, 300), (1150, 800)],
          "cross": [(772, 450), (772, 610)], "chase": [(982, 300), (1008, 430), (970, 200)]}
MODELS = os.environ.get("GCS_MASK_MODELS", "sam21-tiny").split(",")
BACKEND = os.environ.get("GCS_MASK_BACKENDS", "nvidia")
N = int(os.environ.get("GCS_MASK_TRACK", "24"))


def install():
    cat = json.load(open(os.path.join(F.ROOT, "src/core/ml/models.json")))
    os.makedirs(os.path.join(F.DATA, "models"), exist_ok=True)
    if not os.path.exists(os.path.join(F.DATA, "runtimes")):
        os.symlink(os.path.expanduser(os.environ.get("GCS_MASK_RUNTIMES", "~/.local/share/gpu-cine-studio/runtimes")), os.path.join(F.DATA, "runtimes"))
    for m in cat["models"]:
        if m["id"] not in MODELS + ["vitmatte-small"]:
            continue
        d = os.path.join(F.DATA, "models", m["id"], m["version"])
        os.makedirs(d)
        for f in m["files"]:
            os.symlink(os.path.join(EVAL, "models", m["id"].replace("-", "_"), f["name"]), os.path.join(d, f["name"]))
        json.dump({"id": m["id"], "version": m["version"], "files": [{k: f[k] for k in ("name", "size", "sha256")} for f in m["files"]]},
                  open(os.path.join(d, "installed.json"), "w"))
    return cat


def whole(entry, w, h):
    """a frame of a mask file over the whole picture, 0..1"""
    _, (x, y, cw, ch), mw, mh, raw, _ = entry
    k = np.float32([[cw / mw, 0, x + cw / mw / 2 - 0.5], [0, ch / mh, y + ch / mh / 2 - 0.5]])
    return cv2.warpAffine(np.frombuffer(raw, np.uint8).reshape(mh, mw).astype(np.float32) / 255, k, (w, h), flags=cv2.INTER_LINEAR)


def main():
    api = GcsApi(timeout=120)
    api.wait_for(f"!!(editingWorkspaceLoader.item && {P})", 60)
    cat = install()
    F.set_list(api, cat["runtimes"], cat["models"])
    os.makedirs(OUT, exist_ok=True)
    most = [0]

    def watch():
        while True:
            r = subprocess.run(["nvidia-smi", "--query-gpu=memory.used", "--format=csv,noheader,nounits"], capture_output=True, text=True).stdout
            most[0] = max(most[0], int(r or 0))
            time.sleep(0.2)
    threading.Thread(target=watch, daemon=True).start()

    def tool(name, **a):
        r = api.tool(name, a, source="ai", client="check")
        assert r["ok"], r
        return r

    def wait(t0, frames):
        r = {"working": True}
        while r.get("working"):
            r = tool("track_object", action="status", wait_s=20)
        return r, f"{(time.time() - t0) / frames:.2f} s/frame"
    ok = True
    for sc in os.environ.get("GCS_MASK_SCENES", "rider").split(","):
        B.MOVIE = os.path.join(OUT, sc + ".mp4")
        pictures = os.path.join(EVAL, "frames", sc, "%04d.jpg")
        subprocess.run(["ffmpeg", "-v", "error", "-y", "-framerate", "25", "-i", pictures, "-frames:v", str(N), "-c:v", "libx264", "-crf", "10",
                        "-pix_fmt", "yuv420p", "-g", "50", B.MOVIE], check=True)
        h, w = cv2.imread(pictures % 1).shape[:2]
        B.OFF, B.LONG = 0.0, N / 25
        home = os.path.dirname(T.load_fixture(api, "real_" + sc, B.edit)[0])
        ready(api)
        if BACKEND != "cpu":
            api.exec(f"Backend.preferredDecoder = {json.dumps(BACKEND)}; return true;")
        for model in MODELS:
            if BACKEND == "cpu":
                api.exec(f"AiModels.setDevice({json.dumps(model)}, 'cpu'); AiModels.setDevice('vitmatte-small', 'cpu'); return true;")
            api.exec(f"{S}.wanted = {json.dumps(model)}; return true;"); ready(api)
            api.exec(f"Backend.projectBinModel.addFile({json.dumps(B.MOVIE)}); return true;"); time.sleep(3)
            item, oid = api.eval(f"Backend.projectBinModel.itemIdForPath({json.dumps(B.MOVIE)})"), None
            t0 = time.time()
            for x, y in SCENES[sc]:
                r = tool("add_object_point", x=x / w, y=y / h, time_s=0, **({"objectId": oid} if oid else {"itemId": item}))
                oid = r["objectId"]
            print(f"{sc:7} {model:11} {BACKEND}: clicks {time.time() - t0:.1f} s", r["found"], r.get("note", ""), flush=True)
            t0 = time.time()
            tool("track_object", objectId=oid, wait_s=0)
            r, each = wait(t0, N)
            print(f"   tracked {r['frames']} frames, {each}", r.get("note", ""), "video memory at most", most[0], "MB", flush=True)
            t0 = time.time()
            tool("change_object", objectId=oid, fine=True)
            r, each = wait(t0, N)
            print(f"   fine edges, {each}", r.get("note", ""), "missing" if r.get("edgesMissing") else "", "video memory at most", most[0], "MB", flush=True)
            layer = [x for x in api.eval(f"{S}.mask({json.dumps(B.MOVIE)}, {json.dumps(oid)})")["layers"] if "t" not in x][-1]
            a, b = (M.read(os.path.join(home, layer[k]))["frames"] for k in ("file", "fine"))
            iou = {"file": [], "fine": []}
            for f in range(0, min(N, len(a)), 2):
                ref = cv2.imread(os.path.join(EVAL, "masks", sc, "sam3", f"{f // 2:04d}.png"), 0) > 127
                for k, e in (("file", a[f]), ("fine", b[f])):
                    m = whole(e, w, h) > 0.5
                    iou[k].append((m & ref).sum() / max(1, (m | ref).sum()))
            print(f"   IoU with the reference: tracked mean {np.mean(iou['file']):.3f} min {min(iou['file']):.3f}, fine mean {np.mean(iou['fine']):.3f} min {min(iou['fine']):.3f};",
                  "sizes", os.path.getsize(os.path.join(home, layer["file"])) // 1024, os.path.getsize(os.path.join(home, layer["fine"])) // 1024, "kB", flush=True)
            ok = ok and len(a) == len(b) and np.mean(iou["file"]) > 0.85 and np.mean(iou["fine"]) > 0.85
            # the upper part of the object: the picture, both masks over green
            f = len(a) - 1
            im = cv2.imread(pictures % (f + 1)).astype(np.float32)
            m = whole(b[f], w, h)
            ys, xs = np.nonzero(m > 0.5)
            y0, x0 = max(0, ys.min() - 30), int(np.clip(xs[ys < ys.min() + 40].mean() - 180, 0, w - 360))
            cut = np.s_[y0:y0 + 270, x0:x0 + 360]
            tiles = [im[cut]] + [im[cut] * k[cut][..., None] + np.float32([60, 200, 80]) * (1 - k[cut][..., None]) for k in (whole(a[f], w, h), m)]
            cv2.imwrite(os.path.join(OUT, f"edges_{sc}_{model}_{BACKEND}.png"), cv2.resize(np.hstack(tiles).clip(0, 255).astype(np.uint8), None, fx=1.6, fy=1.6, interpolation=cv2.INTER_NEAREST))
    print("PASS" if ok else "FAIL", flush=True)
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
