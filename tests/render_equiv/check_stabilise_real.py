#!/usr/bin/env python3
"""By hand, not in the test list: stabilises a part of a real recording with the real models.

GCS_PARTS_MODELS as for check_picture_parts_real.py; GCS_STAB_MOVIE, GCS_STAB_FROM, GCS_STAB_TO (s), GCS_STAB_FULL=1:
in full size too; GCS_STAB_CAMERA = an id of Cameras ("-" = calculated, else what the file says); GCS_STAB_WISH = more
values as JSON; GCS_STAB_DIR = an empty folder for the versions. Run through tests/render_equiv/run_app.sh (RE_TEST_SCRIPT).
"""
import json
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ai_fixture as F  # noqa: E402
from check_picture_parts_real import LW, MODELS, PN  # noqa: E402
from clip_common import GcsApi, R, T, settle, snap  # noqa: E402

J, E = json.dumps, os.environ


def main():
    api = GcsApi(timeout=120)
    api.wait_for(f"!!(editingWorkspaceLoader.item && {R.P})", 60)
    T.load_fixture(api, "stab-real", lambda text: text)
    cat = json.load(open(os.path.join(F.ROOT, "src/core/ml/models.json")))
    os.makedirs(os.path.join(F.DATA, "models"), exist_ok=True)
    os.symlink(os.path.expanduser("~" + E["USER"] + "/.local/share/gpu-cine-studio/runtimes"), os.path.join(F.DATA, "runtimes"))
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
    movie, a, b = E["GCS_STAB_MOVIE"], float(E["GCS_STAB_FROM"]), float(E["GCS_STAB_TO"])
    api.exec(f'Stabiliser.openProject({J(E["GCS_STAB_DIR"])}); root.currentWorkspace = "Logging"; return true;')
    R.wait_until(lambda: api.eval(f"!!{LW}") is True, 30, "Logging"); settle()
    api.exec(f"Backend.projectBinModel.addFile({J(movie)}); return true;")
    R.wait_until(lambda: api.eval(f"Backend.projectBinModel.itemIdForPath({J(movie)})") != "", 30, "import")
    item = api.eval(f"Backend.projectBinModel.itemIdForPath({J(movie)})")
    R.wait_until(lambda: any(c in "123456789" for c in str(api.eval(f"Backend.projectBinModel.getItemMetadata({J(item)}).frameRate"))), 60, "metadata")
    api.exec(f"{LW}.openItem({J(item)}, 3, {a}); return true;")
    R.wait_until(lambda: api.eval(f"{PN}.file") == movie and api.eval(f"{PN}.pictureWidth") > 0 and api.eval(f"{PN}.seconds") > 1, 30, "the film")
    settle()
    camera = {"-": "", None: api.eval(f"{PN}.camera")}.get(E.get("GCS_STAB_CAMERA"), E.get("GCS_STAB_CAMERA"))
    print("camera", api.eval(f"Cameras.camera({J(camera)})"), "note", api.eval(f"{PN}.note"), flush=True)
    wish = dict(api.eval(f"({{media: {PN}.file, fps: {PN}.fps, width: {PN}.pictureWidth, height: {PN}.pictureHeight, flow: {PN}.flowModel.modelId, depth: {PN}.depthId}})"),
                camera=camera, smoothing=.8, zoom=1.4, bounce=.5, aspect="16:9", **{"from": a, "to": b})
    wish.update(json.loads(E.get("GCS_STAB_WISH", "{}")))

    def finish(what, started):
        t0, told, err = time.time(), "", started
        while not err and api.eval("Stabiliser.busy"):
            s = api.eval("Stabiliser.step + '  ' + Math.round(Stabiliser.progress * 100) + ' %'")
            if s != told and int(time.time() - t0) % 5 == 0:
                print(f"{time.time() - t0:5.0f} s  {s}", flush=True)
                told = s
                if "shot" not in finish.__dict__:
                    finish.shot = snap("stab_working.png")
            time.sleep(.5)
        print(what, f"{time.time() - t0:.1f} s", err or api.eval("Stabiliser.error"), flush=True)
        if err or api.eval("Stabiliser.error"):
            raise SystemExit(1)
    finish("the version", api.eval(f"Stabiliser.start({J(wish)})"))
    v = api.eval(f"Stabiliser.versions({J(movie)})")[-1]
    print(v, flush=True)
    R.wait_until(lambda: api.eval(f"{PN}.version.id") == v["id"], 20, "the version in the monitor"); settle(timeout=2)
    snap("stab_shown.png")
    if E.get("GCS_STAB_FULL"):
        finish("full size", api.eval(f"Stabiliser.makeFull({J(v['id'])})"))
        settle(timeout=2)
        snap("stab_full.png")
    return 0


if __name__ == "__main__":
    sys.exit(main())
