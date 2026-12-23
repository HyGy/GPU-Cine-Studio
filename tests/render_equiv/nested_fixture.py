"""Project with one rich timeline ("Inner", tl1: dissolve, wipe, grade, keyframed
picture in picture, title, two audio tracks with volume and pan) and one simple
one ("Plain", tl2). Used by test_app_nested.py."""
import json
import os
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.append(os.path.join(HERE, "..", "ui"))
sys.path.insert(0, HERE)
from gcs_api import GcsApi, settle  # noqa: E402
import test_app_render as R  # noqa: E402
import test_app_timelines as T  # noqa: E402

E, P, S = R.E, R.P, "root.timelineStoreRef"
FPS, LEN = 25, 175      # frames of "Inner"


def fx(t, **params):
    return [{"id": "fx_" + t, "type": t, "name": t, "enabled": True, "params": params}]


GRADE = [{"id": "grade", "type": "grade", "enabled": True, "nodes": [
    {"id": "n1", "type": "corrector", "enabled": True, "label": "", "params": {"saturation": 0.3}}]}]
PIP = fx("transform", fposx={"kf": [{"t": 0, "v": 0}, {"t": 2, "v": 200}]}, fposy=40, fwidth=320, fheight=180)
TITLE = json.dumps({"text": "Nested title", "font-desc": "Sans Bold 40", "color": 4294967295, "foreground-color": 0})


def tone(name, freq, seconds=6):
    f = os.path.join(R.WORK, name)
    if not os.path.exists(f):       # quiet, and only ever played into the null sink
        subprocess.run(["ffmpeg", "-v", "error", "-y", "-f", "lavfi", "-i", f"sine=f={freq}:r=48000:d={seconds}",
                        "-af", "volume=0.2", "-ac", "2", "-c:a", "pcm_s16le", f], check=True)
    return f


def inner_clips():
    def j(e):
        return json.dumps(e) if e else ""

    def v(cid, trk, name, start, dur, effects="", trans=0, ttype="", to="", to_start=0.0, **kw):
        return T.clip(cid, trk, name, start, dur, effects=j(effects), hasTransition=trans > 0, transitionDuration=trans,
                      transitionType=ttype, transitionCutOffset=trans / 2, transitionOriginalBId=to,
                      transitionOriginalStartB=to_start, **kw)
    a1, a2 = tone("tone440.mov", 440), tone("tone1000.mov", 1000)
    return [v("a", "V1", "pic.mp4", 0, 3, trans=1, ttype="dissolve", to="b", to_start=2.0),
            v("b", "V1", "bars.mp4", 2, 3, trans=1, ttype="clock-cw12", to="c", to_start=4.0),
            v("c", "V1", "full.mp4", 4, 3, GRADE),
            v("k", "V2", "small.mp4", 1, 3, PIP),
            T.clip("t", "V3", "", 4.4, 2, clipKind="title", titleParams=TITLE, itemPath="", sourceItemId=""),
            T.clip("au", "A1", "tone440.mov", 0, 4, vid=False, itemPath="file://" + a1),
            T.clip("av", "A2", "tone1000.mov", 2, 4, vid=False, itemPath="file://" + a2)]


def track(tid, **kw):
    return dict(T.tr(tid, "video" if tid[0] == "V" else "audio"), **kw)


def load(api, sub="nested"):
    """Opens the project with "Inner" active."""
    path, _n1, n2 = T.make_project(os.path.join(R.WORK, sub))
    with open(path) as f:
        proj = json.load(f)
    items = proj["timelines"]["items"]
    clips = inner_clips()
    items[0].update(name="Inner")
    items[0]["view"]["playhead_s"] = 0
    items[0]["state"].update(clips=clips, tracks=[track("V3"), track("V2"), track("V1"), track("A1"),
                                                  track("A2", volume=0.5, pan=-0.6)])
    items[1].update(name="Plain")
    with open(path, "w") as f:
        json.dump(proj, f, indent=2)
    api.exec(f"root.loadProject({json.dumps(path)}); return true;")
    R.wait_until(lambda: api.eval(f"!!(root.isProjectOpen && {P} && !loadingDialog.visible"
                                  f" && Backend.getSetting('project/location','') === {json.dumps(os.path.dirname(path))}"
                                  f" && {S}.order.length === 2 && {P}.clipsModel.count === {len(clips)})") is True, 90, "load")
    api.exec('root.currentWorkspace = "Editing"; root.autosaveEnabled = false; return true;')
    R.wait_until(lambda: api.eval(f"{E}.canvasWidth") == R.W, 60, "timeline built")
    settle(f"{E}.previewSettled()", 15)
    return len(clips), n2


def connect():
    api, t_end = None, time.time() + 90
    while api is None:
        try:
            api = GcsApi(timeout=90)
        except (FileNotFoundError, ConnectionRefusedError):
            if time.time() > t_end:
                raise
            time.sleep(0.3)
    R.wait_until(lambda: api.eval(f"!!(editingWorkspaceLoader.item && {P})") is True, 60, "workspace")
    return api


def sound(path):
    import numpy as np
    raw = subprocess.run(["ffmpeg", "-v", "error", "-i", path, "-vn", "-ac", "2", "-ar", "48000", "-f", "f32le", "-"],
                         capture_output=True).stdout
    return np.frombuffer(raw, np.float32).reshape(-1, 2)
