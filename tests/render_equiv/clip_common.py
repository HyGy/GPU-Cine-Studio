"""Shared set-up of the track lock / clipboard / Push app tests."""
import json
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.append(os.path.join(HERE, "..", "ui"))
sys.path.insert(0, HERE)
from gcs_api import GcsApi, settle  # noqa: E402
import test_app_render as R  # noqa: E402
import test_app_timelines as T  # noqa: E402

P, E, S = R.P, R.E, "root.timelineStoreRef"
check, wait_until = R.check, R.wait_until
J = json.dumps
DISP = os.environ.get("GCS_TEST_DISPLAY", os.environ.get("DISPLAY", ":98"))

BRIGHT = J([{"id": "fx_b", "type": "brightness", "name": "brightness", "enabled": True,
             "params": {"brightness": {"kf": [{"t": 0.5, "v": 0.1}, {"t": 2.0, "v": 0.3}]}}}])
TITLE = J({"text": "Hello"})


def clips():
    """V1: a1 ->(transition) a2, then the linked pair c3/c4 (grade on c3);
    V2: title t1, k1 (keyframed effect); A2: music m1."""
    c = T.clip
    return [
        c("a1", "V1", "pic.mp4", 0.0, 4.0, hasTransition=True, transitionDuration=1.0,
          transitionType="crossfade", transitionCutOffset=0.5, transitionOriginalBId="a2",
          transitionOriginalStartB=3.5),
        c("a2", "V1", "bars.mp4", 3.0, 3.0, off=0.5),
        c("c3", "V1", "pic_a.mp4", 7.0, 3.0, link="c4", group="g1", effects=T.GRADE, hasA=True),
        c("c4", "A1", "pic_a.mp4", 7.0, 3.0, link="c3", group="g1", hasA=True, vid=False),
        c("t1", "V2", "pic.mp4", 1.0, 2.0, itemPath="", clipKind="title", titleParams=TITLE),
        c("k1", "V2", "full.mp4", 8.0, 3.0, effects=BRIGHT),
        c("m1", "A2", "pic_a.mp4", 0.0, 4.0, vid=False, hasA=True),
    ]


def make_project(d, clip_list=None, second=(320, 180)):
    """A 2-timeline project: tl1 (clips()), tl2 "Short" (second size, empty)."""
    path, _, _ = T.make_project(d)
    with open(path) as f:
        proj = json.load(f)
    tracks = [T.tr("V2", "video"), T.tr("V1", "video"), T.tr("A1", "audio"), T.tr("A2", "audio")]
    tl1, tl2 = proj["timelines"]["items"]
    tl1["state"]["clips"] = clips() if clip_list is None else clip_list
    tl1["state"]["tracks"] = tracks
    tl2["state"]["clips"] = []
    tl2["state"]["tracks"] = tracks
    tl2["settings"] = dict(tl2["settings"], width=second[0], height=second[1])
    tl1["view"]["playhead_s"] = 0.0
    with open(path, "w") as f:
        json.dump(proj, f, indent=1)
    return path


def connect():
    import time
    api, t_end = None, time.time() + 90
    while api is None:
        try:
            api = GcsApi(timeout=90)
        except (FileNotFoundError, ConnectionRefusedError):
            if time.time() > t_end:
                raise
            time.sleep(0.5)
    wait_until(lambda: api.eval(f"!!(editingWorkspaceLoader.item && {P})") is True, 60, "workspace")
    return api


def load(api, sub, clip_list=None):
    path = make_project(os.path.join(R.WORK, sub), clip_list)
    n = len(clips() if clip_list is None else clip_list)
    api.exec(f"root.loadProject({J(path)}); return true;")
    wait_until(lambda: api.eval(f"!!(root.isProjectOpen && {P} && !loadingDialog.visible"
                                f" && Backend.getSetting('project/location','') === {J(os.path.dirname(path))}"
                                f" && {S}.order.length === 2 && {P}.clipsModel.count === {n})") is True, 90, sub + " load")
    api.exec('root.currentWorkspace = "Editing"; root.autosaveEnabled = false; return true;')
    idle(api)
    return path


def idle(api):
    settle()
    wait_until(lambda: api.eval(f"{E}.previewSettled()") is True, 60, "engine idle")


def state(api):
    return api.eval(f"{P}.serializeTimelineState()")


def clip(api, cid):
    return api.eval(f"(function(){{var r={P}.findClipRowById({J(cid)}); return r<0 ? null : {P}.clipRecord({P}.clipsModel.get(r))}})()")


def all_clips(api):
    return api.eval(f"{P}.clipsArray()")


def layout(api):
    """{clipId: [track, start, duration]} rounded to ms."""
    return {c["clipId"]: [c["trackId"], round(c["startTime"], 3), round(c["durationSeconds"], 3)] for c in all_clips(api)}


def undo_count(api):
    return api.eval(f"{P}.undoCount")


def undo_label(api):
    return api.eval(f"{P}.undoHistory.undoLabel")


def notice(api):
    return api.eval(f"{P}.lastNotice")


def clear_notice(api):
    api.exec(f"{P}.lastNotice = ''; return true;")


def call(api, expr):
    r = api.exec(f"return {P}.{expr};")
    settle()
    return r


def seek(api, seconds):
    api.exec(f"{E}.seek({int(round(seconds * 1000))}); return true;")
    api.wait_for(f"Math.abs({E}.position - {int(round(seconds * 1000))}) < 60")
    idle(api)


def undo_all(api, to_count):
    while undo_count(api) > to_count:
        call(api, "undo()")
    idle(api)


def xdo(*args):
    subprocess.run(["xdotool", *map(str, args)], env=dict(os.environ, DISPLAY=DISP), check=True)


def clip_point(api, cid, fx=0.5, fy=0.5):
    """Screen position inside a clip's box."""
    return api.eval(f"(function(){{var it={P}.clipItemsById.get({J(cid)}); var p=it.mapToGlobal(it.width*{fx}, it.height*{fy});"
                    " return [Math.round(p.x), Math.round(p.y)]})()")


def drag(a, b):
    xdo("mousemove", "--sync", a[0], a[1])
    xdo("mousedown", 1)
    for i in range(1, 9):
        xdo("mousemove", "--sync", int(a[0] + (b[0] - a[0]) * i / 8), int(a[1] + (b[1] - a[1]) * i / 8))
    xdo("mouseup", 1)
    settle()


def snap(name):
    settle()
    out = os.path.join(os.environ.get("GCS_SCREENSHOT_DIR", R.WORK), name)
    subprocess.run(["import", "-window", "root", out], env=dict(os.environ, DISPLAY=DISP), check=False)
    print("SCREENSHOT", out)


def finish():
    print("\nRESULT:", "PASS" if not R.fails else "FAIL " + ", ".join(R.fails))
    return 1 if R.fails else 0
