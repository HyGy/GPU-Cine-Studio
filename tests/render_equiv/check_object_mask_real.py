#!/usr/bin/env python3
"""By hand, not in the test list: the Object Mask with the real SAM networks.

GCS_MASK_EVAL = a folder with models/sam21_tiny, models/sam3 (the files of
src/core/ml/models.json) and frames/<scene>/0001.jpg; compared with
masks/<scene>/sam3/0000.png. The runtimes come from the user's data folder (read only).
Run through tests/render_equiv/run_app.sh (RE_TEST_SCRIPT).
"""
import json
import os
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
sys.path.append(os.environ.get("GCS_MASK_SITE", ""))        # where OpenCV is (the runner hides the user's packages)
import cv2  # noqa: E402
import numpy as np  # noqa: E402
import ai_fixture as F  # noqa: E402
from gcs_api import GcsApi  # noqa: E402

EVAL = os.environ["GCS_MASK_EVAL"]
OUT = os.environ.get("GCS_MASK_OUT", os.path.join(EVAL, "out", "app"))
SCENES = {"person": [(1200, 430), (1190, 700)], "rider": [(1142, 365), (1138, 395)], "indoor": [(960, 300), (1150, 800)],
          "cross": [(772, 450), (772, 610)], "chase": [(982, 300), (1008, 430), (970, 200)]}
if os.environ.get("GCS_MASK_SCENES"):            # {"name": [[x, y] or [x, y, 0] = minus, ...]}
    SCENES = json.loads(os.environ["GCS_MASK_SCENES"])
MODELS = os.environ.get("GCS_MASK_MODELS", "sam21-tiny,sam3").split(",")


def install():
    cat = json.load(open(os.path.join(F.ROOT, "src/core/ml/models.json")))
    os.makedirs(os.path.join(F.DATA, "models"), exist_ok=True)
    real = os.path.expanduser(os.environ.get("GCS_MASK_RUNTIMES", "~/.local/share/gpu-cine-studio/runtimes"))
    if not os.path.exists(os.path.join(F.DATA, "runtimes")):
        os.symlink(real, os.path.join(F.DATA, "runtimes"))
    for m in cat["models"]:
        if m["id"] not in MODELS:
            continue
        d = os.path.join(F.DATA, "models", m["id"], m["version"])
        os.makedirs(d)
        for f in m["files"]:
            os.symlink(os.path.join(EVAL, "models", m["id"].replace("-", "_"), f["name"]), os.path.join(d, f["name"]))
        json.dump({"id": m["id"], "version": m["version"], "files": [{k: f[k] for k in ("name", "size", "sha256")} for f in m["files"]]},
                  open(os.path.join(d, "installed.json"), "w"))
    return cat


def main():
    api = GcsApi(timeout=60)
    api.wait_for("!!editingWorkspaceLoader.item", 60)
    cat = install()
    F.set_list(api, cat["runtimes"], cat["models"])
    if os.environ.get("GCS_MASK_TRACK"):
        return track(api, cat)
    if os.environ.get("GCS_MASK_HALF") == "1":
        for m in MODELS:
            t0 = time.time()
            api.exec(f"AiModels.makeHalf({json.dumps(m)}); return true;")
            print(m, "faster version:", F.wait_state(api, m, "ready", "damaged"), F.item(api, m, "error"), f"{time.time() - t0:.1f} s", F.item(api, m, "half"), flush=True)
    api.exec("""var p = Qt.createQmlObject('import QtQuick; import VideoEditor 1.0; Item { id: pr; property var r: []; property alias img: im; property bool saved: false; '
        + 'width: 1280; height: 720; Image { id: im; anchors.fill: parent; cache: false } '
        + 'Connections { target: ObjectMask; function onResult(x) { pr.r = pr.r.concat([x]) } } }', root.contentItem)
        p.objectName = "maskProbe"; return true;""")
    P = "(function(){var c=root.contentItem.children; for (var i=0;i<c.length;i++) if (c[i].objectName==='maskProbe') return c[i]})()"
    os.makedirs(OUT, exist_ok=True)
    for backend in os.environ.get("GCS_MASK_BACKENDS", "nvidia").split(","):
        if backend != "cpu":
            api.exec(f"Backend.preferredDecoder = {json.dumps(backend)}; return true;")
        for model in MODELS:
            if backend == "cpu":
                api.exec(f"AiModels.setDevice({json.dumps(model)}, 'cpu'); return true;")
            rows = []
            for sc, clicks in SCENES.items():
                path = os.path.join(EVAL, "frames", sc, "0001.jpg")
                im = cv2.imread(path)
                h, w = im.shape[:2]
                ref = cv2.imread(os.path.join(EVAL, "masks", sc, "sam3", "0000.png"), 0) > 127
                line, tiles, pts = [], [], []
                for x, y, *no in clicks:            # (x, y, 0) = minus
                    pts.append({"x": x / w, "y": y / h, "add": not no})
                    api.exec(f"{P}.r = []; ObjectMask.find('{sc}', {json.dumps(model)}, {json.dumps(path)}, 0, {json.dumps(pts)}); return true;")
                    t0 = time.time()
                    api.wait_for(f"{P}.r.some(function(x) {{ return x.last || x.error }})", 300)
                    r = api.eval(f"{P}.r")
                    if r[-1].get("error"):
                        print("ERROR", r[-1]["error"], flush=True)
                        return 1
                    png = os.path.join(OUT, "tmp.png")
                    api.exec(f"var p = {P}; p.saved = false; p.img.source = 'image://objectmask/{r[-1]['id']}/0/0/0'; "
                             f"p.img.grabToImage(function(g) {{ g.saveToFile({json.dumps(png)}); p.saved = true }}, Qt.size(1280, 720)); return true;")
                    api.wait_for(f"{P}.saved", 20)
                    o = cv2.resize(cv2.imread(png, -1), (w, h))
                    m = o[:, :, 3] > 57
                    iou = (m & ref).sum() / (m | ref).sum()
                    line.append(f"{iou:.3f} ({r[-1]['ms']} ms{', first look ' + str(r[0]['ms']) if len(r) > 1 else ''}{', ' + r[-1]['note'] if r[-1]['note'] else ''})")
                    a = o[:, :, 3:].astype(float) / 255
                    pic = (im * (1 - a) + o[:, :, :3] * a).clip(0, 255).astype(np.uint8)
                    for q in clicks[:len(pts)]:
                        cv2.circle(pic, q[:2], 4, (60, 60, 230) if q[2:] else (60, 200, 60), -1)
                    tiles.append(cv2.resize(pic, (640, 360), interpolation=cv2.INTER_AREA))
                print(f"{backend:7} {model:11} {sc:7} " + "  ".join(line), flush=True)
                rows.append(np.hstack([tiles[0], tiles[-1]]))
            cv2.imwrite(os.path.join(OUT, f"{model}_{backend}.jpg"), np.vstack(rows))
            print("   video memory", subprocess.run(["nvidia-smi", "--query-gpu=memory.used", "--format=csv,noheader"], capture_output=True, text=True).stdout.strip(), flush=True)
    print("PASS", flush=True)
    return 0


def track(api, cat):
    """GCS_MASK_TRACK=<frames>: the object is clicked in the first frame of each scene and tracked
    forward; compared with masks/<scene>/sam3 (made for every other frame)."""
    n = int(os.environ["GCS_MASK_TRACK"])
    api.exec("""var p = Qt.createQmlObject('import QtQuick; import VideoEditor 1.0; Item { id: pr; property var r: []; property var e: []; property alias img: im; property bool saved: false; '
        + 'width: 1280; height: 720; Image { id: im; anchors.fill: parent; cache: false } Connections { target: ObjectMask; function onResult(x) { pr.r = pr.r.concat([x]) } } '
        + 'Connections { target: MaskTracker; function onFinished(x) { pr.e = [x] } } }', root.contentItem); p.objectName = "maskProbe"; return true;""")
    P = "(function(){var c=root.contentItem.children; for (var i=0;i<c.length;i++) if (c[i].objectName==='maskProbe') return c[i]})()"
    os.makedirs(OUT, exist_ok=True)
    api.exec(f"Backend.preferredDecoder = {json.dumps(os.environ.get('GCS_MASK_BACKENDS', 'nvidia'))}; return true;")
    for sc, clicks in SCENES.items():
        movie = os.path.join(OUT, sc + ".mp4")
        subprocess.run(["ffmpeg", "-v", "error", "-y", "-framerate", "25", "-i", os.path.join(EVAL, "frames", sc, "%04d.jpg"), "-frames:v", str(n),
                        "-c:v", "libx264", "-crf", "10", "-pix_fmt", "yuv420p", "-g", "50", movie], check=True)
        h, w = cv2.imread(os.path.join(EVAL, "frames", sc, "0001.jpg")).shape[:2]
        for model in MODELS:
            pts = [{"x": x / w, "y": y / h, "add": not no} for x, y, *no in clicks]
            api.exec(f"{P}.r = []; {P}.e = []; ObjectMask.find('{sc}', {json.dumps(model)}, {json.dumps(movie)}, 0, {json.dumps(pts)}); return true;")
            api.wait_for(f"{P}.r.some(function(x) {{ return x.last || x.error }})", 100)
            job = {"model": model, "path": movie, "from": 0, "to": n / 25, "at": 0, "mask": str(api.eval(f"{P}.r")[-1].get("id")), "direction": "forward"}
            print(sc, model, "start", repr(api.eval(f"MaskTracker.start({json.dumps(job)})")), flush=True)
            api.wait_for(f"{P}.e.length > 0", 300)
            r = api.eval(f"{P}.e")[0]
            found, tiles = [], []
            for f in range(0, n, 2):
                png = os.path.join(OUT, "tmp.png")
                name = api.eval(f"MaskTracker.maskAt({r['track']}, {f / 25})")
                api.exec(f"var p = {P}; p.saved = false; p.img.source = 'image://objectmask/{name}/0/0/0'; "
                         f"p.img.grabToImage(function(g) {{ g.saveToFile({json.dumps(png)}); p.saved = true }}, Qt.size(1280, 720)); return true;")
                api.wait_for(f"{P}.saved", 20)
                m = cv2.resize(cv2.imread(png, -1), (w, h))[:, :, 3] > 57
                ref = cv2.imread(os.path.join(EVAL, "masks", sc, "sam3", f"{f // 2:04d}.png"), 0) > 127
                found.append((m & ref).sum() / max(1, (m | ref).sum()))
            print(f"{sc:7} {model:11} {r['frames']} frames, IoU mean {np.mean(found):.3f} min {min(found):.3f}", "lost", r["lost"], r["error"], r["note"], flush=True)
    print("PASS", flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
