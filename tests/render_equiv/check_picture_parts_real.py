#!/usr/bin/env python3
"""By hand, not in the test list: the parts of the picture on the Stabilisation tab with the real models.

GCS_PARTS_MODELS = a folder with <id>/<the files of src/core/ml/models.json> (on the same disk),
GCS_PARTS_MOVIES = films, with commas; a picture is looked at in the middle of every second.
GCS_PARTS_TRY = ids to run the "Test" of the model manager with instead. GCS_PARTS_OUT = where pictures go.
GCS_PARTS_DEVICE = an id of AiModels.devices (cpu, vaapi-0...). Run through tests/render_equiv/run_app.sh (RE_TEST_SCRIPT).
"""
import json
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ai_fixture as F  # noqa: E402
from clip_common import GcsApi, R, T, settle, snap  # noqa: E402
from test_app_grade_keyframes import click, inside, ready  # noqa: E402

J, P = json.dumps, R.P
MODELS = os.environ["GCS_PARTS_MODELS"]
LW = "loggingWorkspaceLoader.item"
PN, MON = inside(LW, "loggingStabilisePanel"), inside(LW, "loggingStabiliseMonitor")


def main():
    api = GcsApi(timeout=120)
    api.wait_for(f"!!(editingWorkspaceLoader.item && {P})", 60)
    T.load_fixture(api, "parts-real", lambda text: text)
    cat = json.load(open(os.path.join(F.ROOT, "src/core/ml/models.json")))
    os.makedirs(os.path.join(F.DATA, "models"), exist_ok=True)
    if not os.path.exists(os.path.join(F.DATA, "runtimes")):
        os.symlink(os.path.expanduser("~" + os.environ["USER"] + "/.local/share/gpu-cine-studio/runtimes"), os.path.join(F.DATA, "runtimes"))
    for m in cat["models"]:
        src = os.path.join(MODELS, m["id"])
        if not os.path.isdir(src):
            continue
        d = os.path.join(F.DATA, "models", m["id"], m["version"])
        os.makedirs(d)
        for f in m["files"]:
            os.link(os.path.join(src, f["name"]), os.path.join(d, f["name"]))
        json.dump({"id": m["id"], "version": m["version"], "files": [{k: f[k] for k in ("name", "size", "sha256")} for f in m["files"]]}, open(os.path.join(d, "installed.json"), "w"))
    F.set_list(api, cat["runtimes"], cat["models"])
    print("device:", api.eval("AiWorker.deviceName"), "ready:", api.eval("AiModels.models.filter(function(m){return m.state==='ready'}).map(function(m){return m.modelId})"), flush=True)
    if os.environ.get("GCS_PARTS_DEVICE"):
        for m in cat["models"]:
            api.exec(f"AiModels.setDevice({J(m['id'])}, {J(os.environ['GCS_PARTS_DEVICE'])}); return true;")
    if os.environ.get("GCS_PARTS_TRY"):
        for id in os.environ["GCS_PARTS_TRY"].split(","):
            api.exec(f"AiWorker.test({J(id)}); return true;")
            R.wait_until(lambda: api.eval(f"AiModels.item({J(id)}).testState") in ("ok", "failed", "done", "error", "passed", "note"), 200, "the test of " + id)
            print(id, api.eval(f"AiModels.item({J(id)}).testState"), "|", api.eval(f"AiModels.item({J(id)}).testText"), flush=True)
        return 0
    api.exec('root.currentWorkspace = "Logging"; return true;')
    R.wait_until(lambda: api.eval(f"!!{LW}") is True, 30, "Logging"); settle()
    for movie in os.environ["GCS_PARTS_MOVIES"].split(","):
        api.exec(f"Backend.projectBinModel.addFile({J(movie)}); return true;")
        R.wait_until(lambda: api.eval(f"Backend.projectBinModel.itemIdForPath({J(movie)})") != "", 30, "import")
        item = api.eval(f"Backend.projectBinModel.itemIdForPath({J(movie)})")
        R.wait_until(lambda: any(c in "123456789" for c in str(api.eval(f"Backend.projectBinModel.getItemMetadata({J(item)}).frameRate"))), 60, "metadata")
        api.exec(f"{LW}.openItem({J(item)}, 3, 0); return true;")
        R.wait_until(lambda: api.eval(f"{PN}.file") == movie and api.eval(f"{PN}.seconds") > 0.5, 30, "the film")
        for s in range(int(round(api.eval(f"{PN}.seconds")))):
            t0 = time.time()
            api.exec(f"{PN}.seekRequested({s + 0.5}); return true;")
            try:
                R.wait_until(lambda: abs(api.eval(f"{PN}.position") - s - 0.5) < 0.06 and (api.eval(f"{PN}.found.depth") is True or api.eval(f"{PN}.found.error")), 40, "the parts")
            except TimeoutError:
                print("nothing found:", api.eval(f"[{PN}.position, {PN}.playing, {PN}.partsId, {PN}.depthId, {PN}.shownParts, {PN}.look, {PN}.partsNote, PictureParts.busy]"), flush=True)
                raise
            took = time.time() - t0
            R.wait_until(lambda: "pictureparts" in api.eval(f"{MON}.painted"), 20, "drawn"); settle()
            print(os.path.basename(movie), s, f"{took:.2f} s", api.eval(f"{PN}.found"), flush=True)
            snap(f"parts_{os.path.basename(movie)[:-4]}_{s}.png")
        api.exec(f"{PN}.showGrid(true); return true;"); settle(timeout=1)
        snap(f"parts_{os.path.basename(movie)[:-4]}_grid.png")
        api.exec(f"{PN}.showColours(false); return true;"); settle(timeout=1)
        snap(f"parts_{os.path.basename(movie)[:-4]}_only_grid.png")
        api.exec(f"{PN}.showColours(true); return true;")
        api.exec(f"{PN}.showGrid(false); return true;")
        if os.environ.get("GCS_PARTS_CLICK"):
            x, y, part = (float(v) for v in os.environ["GCS_PARTS_CLICK"].split(":"))
            api.exec(f"{PN}.clickPart = {int(part)}; return true;"); settle()
            print("listed:", api.eval(f"{PN}.kinds.map(function(k){{return k.name}})"), flush=True)
            click(api, MON, 1, x, y)
            R.wait_until(lambda: api.eval(f"{PN}.corrections.length") == 1 and api.eval(f"{PN}.correcting") is False and api.eval("ObjectMask.asked.length") == 0 or api.eval(f"{PN}.clickNote"), 120, "the correction"); settle(timeout=2)
            print("click:", api.eval(f"{PN}.corrections"), api.eval(f"{PN}.clickNote"), flush=True)
            snap(f"parts_{os.path.basename(movie)[:-4]}_click.png")
    return 0


if __name__ == "__main__":
    sys.exit(main())
