#!/usr/bin/env python3
"""Stabilising on the Stabilisation tab of Logging: versions made, shown, named, made in full size, deleted.

A made-up motion model (ai_fixture.py: nothing ever moves), run by the real ONNX Runtime;
without it the test is skipped. The arithmetic itself: tst_stabmath. By hand on real recordings: check_stabilise_real.py.
"""
import json
import os
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ai_fixture as F  # noqa: E402
from clip_common import GcsApi, R, T, settle, snap  # noqa: E402
from test_app_grade_keyframes import click, inside, xdo  # noqa: E402
from test_app_mask_track import FPS, MOVIE, edit, movie  # noqa: E402

check, wait_until, P, J = R.check, R.wait_until, R.P, json.dumps
LIBS = os.path.join(F.ROOT, "external_libs", "onnxruntime")
LW = "loggingWorkspaceLoader.item"
PN = inside(LW, "loggingStabilisePanel")
FILM = os.path.join(os.path.dirname(MOVIE), "ride.mp4")
FRAMES = 40


def probe(path):
    o = json.loads(subprocess.run(["ffprobe", "-v", "error", "-count_frames", "-show_entries", "stream=codec_type,width,height,nb_read_frames,r_frame_rate,duration", "-of", "json", path], capture_output=True, text=True).stdout)
    return {s["codec_type"]: s for s in o["streams"]}


def main():
    need = [f["name"] for r in json.load(open(os.path.join(F.ROOT, "src/core/ml/models.json")))["runtimes"] for f in r["files"]]
    if any(not os.path.exists(os.path.join(LIBS, n)) for n in need):
        print("SKIP: ONNX Runtime is missing in external_libs/onnxruntime, run scripts/fetch-onnxruntime.sh", flush=True)
        return 3
    movie()
    # 4:3 with sound
    subprocess.run(["ffmpeg", "-v", "error", "-y", "-f", "lavfi", "-i", f"testsrc2=s=1600x1200:r={FPS}:d=3", "-f", "lavfi", "-i", "sine=440:d=3,volume=0.05", "-pix_fmt", "yuv420p", "-c:v", "libx264", "-preset", "ultrafast", FILM], check=True)
    api = GcsApi(timeout=90)
    wait_until(lambda: api.eval(f"!!(editingWorkspaceLoader.item && {P})") is True, 60, "workspace")
    T.load_fixture(api, "stabiliser", edit)
    project = os.path.join(R.WORK, "stab-project")
    subprocess.run(["rm", "-rf", project], check=True)
    os.makedirs(project)
    api.exec(f"Stabiliser.openProject({J(project)}); Backend.projectBinModel.addFile({J(FILM)}); return true;")
    wait_until(lambda: api.eval(f"Backend.projectBinModel.itemIdForPath({J(FILM)})") != "", 30, "import")
    item = api.eval(f"Backend.projectBinModel.itemIdForPath({J(FILM)})")
    wait_until(lambda: str(int(FPS)) in str(api.eval(f"Backend.projectBinModel.getItemMetadata({J(item)}).frameRate")), 60, "metadata")
    srv = F.Files()
    runtimes = F.real_runtimes(srv, LIBS)
    ids = [r["id"] for r in runtimes]
    F.set_list(api, runtimes, [F.motion_model(srv, "moves", ids), F.depth_model(srv, "far", ids)])
    for id in ("moves", "far"):
        api.exec(f"AiModels.download({J(id)}); return true;")
        check("downloaded: " + id, F.wait_state(api, id, "ready", "failed") == "ready", {"error": F.item(api, id, "error")})
    api.exec('root.currentWorkspace = "Logging"; return true;')
    wait_until(lambda: api.eval(f"!!{LW}") is True, 30, "Logging")
    settle()
    api.exec(f"{LW}.openItem({J(item)}, 3, 1); return true;")
    wait_until(lambda: api.eval(f"{PN}.file") == FILM and api.eval(f"{PN}.pictureWidth") == 1600 and api.eval(f"{PN}.seconds") > 2, 30, "the film in the monitor")
    settle()
    p = lambda what: api.eval(f"{PN}.{what}")  # noqa: E731
    at = lambda n, what: api.eval(f"{inside(PN, n)}.{what}")  # noqa: E731
    bar = inside(LW, "loggingSeekBar")
    versions = lambda: api.eval(f"Stabiliser.versions({J(FILM)})")  # noqa: E731

    def over(what, seconds=150):
        wait_until(lambda: api.eval("Stabiliser.busy") is False, seconds, what)
        return api.eval("Stabiliser.error")

    # -- stopped on the way: nothing is left in the list
    click(api, inside(PN, "stabStart"))
    wait_until(lambda: api.eval("Stabiliser.busy") is True, 10, "the start")
    wait_until(lambda: at("stabStep", "text") not in ("", "Starting..."), 60, "the first step")
    seen = at("stabWorking", "visible"), at("stabStart", "enabled")
    snap("stabiliser_working.png")
    click(api, inside(PN, "stabCancel"))
    check("Cancel: no version, no error", over("the end of it", 30) == "" and versions() == [] and seen == (True, False), {"seen": seen, "note": p("note")})
    check("... and no half video", not any(f.endswith((".part", ".mp4")) for _, _, l in os.walk(project) for f in l), {})

    # -- a part of it
    wish = api.eval(f"({{media: {PN}.file, fps: {PN}.fps, width: 1600, height: 1200, flow: 'moves', depth: 'far', camera: '', smoothing: 0.8, zoom: 1.4, bounce: 0.5, aspect: '16:9'}})")
    bad = api.eval(f"Stabiliser.start({J(dict(wish, **{'from': 1, 'to': 1.1}))})"), api.eval(f"Stabiliser.start({J(dict(wish, flow='none', **{'from': 0, 'to': 2}))})")
    check("too short, or no model: it says so", "too short" in bad[0] and "Download" in bad[1], {"bad": bad})
    said = api.eval(f"Stabiliser.start({J(dict(wish, **{'from': 10 / FPS, 'to': (10 + FRAMES) / FPS}))})")
    check("made without an error", said == "" and over("the version") == "", {"said": said, "error": api.eval("Stabiliser.error")})
    v = versions()[0]
    s = probe(v["small"])
    check("a small 16:9 video of exactly that part, with its sound", (s["video"]["width"], s["video"]["height"]) == (1280, 720) and int(s["video"]["nb_read_frames"]) == FRAMES
          and "audio" in s and abs(float(s["audio"]["duration"]) - FRAMES / FPS) < 0.05, {"streams": s, "version": v})
    check("a camera that stands still: no edge, nothing tight", v["pictures"] == FRAMES and v["empty"] == 0 and v["tight"] == 0, {})
    wait_until(lambda: p("version.id") == v["id"], 20, "the new version in the monitor")
    settle()
    where = p("milliseconds")
    check("shown at the place where the recording stood, and the tab still belongs to the recording", p("file") == FILM and abs(where - 1000) < 2 * 1000 / FPS and p("pictureWidth") == 1600 and p("found.id") is None,
          {"ms": where, "monitor": p("monitorFile")})
    snap("stabiliser_version.png")
    click(api, inside(PN, "stabOriginal"))
    wait_until(lambda: p("monitorFile") == FILM and not p("version.id"), 20, "the recording again")
    wait_until(lambda: abs(p("milliseconds") - where) < 1.5 * 1000 / FPS, 20, "the same place")
    check("Original: the recording at the same place", True, {})

    # -- other values: the movement is not looked at again
    t0 = time.time()
    motions = {f: os.stat(os.path.join(d, f)).st_mtime_ns for d, _, l in os.walk(project) for f in l if f.endswith(".motion")}
    api.exec(f"{PN}.set('zoom', 1.2); {PN}.wide = false; return true;")
    api.eval(f"Stabiliser.start({J(dict(wish, zoom=1.2, aspect='', **{'from': 10 / FPS, 'to': (10 + FRAMES) / FPS}))})")
    err = over("the second version")
    l = versions()
    check("a second version from the same movement, in the recording's shape", err == "" and len(l) == 2 and l[1]["motion"] == l[0]["motion"] and len(motions) == 1 and l[1]["smallSize"] == [1280, 960]
          and motions == {f: os.stat(os.path.join(d, f)).st_mtime_ns for d, _, x in os.walk(project) for f in x if f.endswith(".motion")}, {"s": round(time.time() - t0, 1), "versions": l})
    wait_until(lambda: p("version.id") == l[1]["id"], 20, "the second in the monitor"); settle()

    # -- a name of its own
    r = inside(PN, "stabVersion_2")
    x = api.eval(f"(function(){{var i={r}, q=i.mapToItem(null, i.width * 0.3, 10), w=i.Window.window; return [w.x+q.x, w.y+q.y]}})()")
    xdo("mousemove", str(int(x[0])), str(int(x[1])), "click", "--repeat", "2", "--delay", "60", "1"); settle(timeout=0.6)
    xdo("type", "calm one"); xdo("key", "Return"); settle()
    check("a double click: another name", versions()[1]["name"] == "calm one", {"names": [i["name"] for i in versions()]})

    # -- full size without the models
    api.exec("AiModels.remove('moves'); AiModels.remove('far'); return true;"); settle()
    click(api, inside(PN, "stabFull_2"))
    wait_until(lambda: api.eval("Stabiliser.busy") is True or versions()[1]["full"] != "", 10, "the start")
    err = over("full size")
    f = probe(versions()[1]["full"])["video"]
    check("full size from the same movement, the models are not needed", err == "" and (f["width"], f["height"], int(f["nb_read_frames"])) == (1600, 1200, FRAMES), {"error": err, "video": f})
    wait_until(lambda: p("monitorFile") == versions()[1]["full"], 20, "the full one in the monitor"); settle()

    # -- into the bin, then it cannot be deleted
    click(api, inside(PN, "stabToBin_2")); settle()
    wait_until(lambda: api.eval(f"Backend.projectBinModel.itemIdForPath({J(versions()[1]['full'])})") != "", 20, "in the bin")
    click(api, inside(PN, "stabDelete_2")); settle()
    check("what is in the Project Bin is not deleted", len(versions()) == 2 and "Project Bin" in p("note"), {"note": p("note")})
    snap("stabiliser_full.png")
    click(api, inside(PN, "stabVersion_1")); wait_until(lambda: p("version.id") == l[0]["id"], 20, "the first"); settle()
    click(api, inside(PN, "stabDelete_1")); settle()
    once = len(versions())
    click(api, inside(PN, "stabDelete_1")); settle()
    wait_until(lambda: p("monitorFile") == FILM, 20, "the recording instead of the deleted one")
    check("Delete asks once more, then its video is gone and the shared movement stays", once == 2 and len(versions()) == 1 and not os.path.exists(l[0]["small"]) and os.path.exists(os.path.join(project, "stabilised", l[1]["motion"])), {})
    api.exec(f"Stabiliser.openProject(''); Stabiliser.openProject({J(project)}); return true;"); settle()
    check("the list is in the project's folder", [i["name"] for i in versions()] == ["calm one"], {})
    usage = api.eval(f"SharedStorage.projectUsage({J(project)}).filter(function(u){{return u.kind === 'stabilised'}})")
    check("Project Settings > Cache lists it with its size", len(usage) == 1 and usage[0]["bytes"] > 10000, {"usage": usage})
    srv.close() if hasattr(srv, "close") else None
    print("\nRESULT:", "PASS" if not R.fails else "FAIL " + ", ".join(R.fails))
    return 1 if R.fails else 0


if __name__ == "__main__":
    sys.exit(main())
