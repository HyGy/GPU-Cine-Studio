#!/usr/bin/env python3
"""The Tracker palette of the Colour tab, in the running app.

A textured disc moves, grows and turns over a still texture in a known way
(clip c3: 7 .. 10 s on the timeline, its media from 0.4 s). Its window is tracked
with the buttons: both ways, one frame, stop, some axes only; the window in the
picture is on the disc everywhere, can be moved after it, keeps its track through
other edits, undo, save and open; the AI tool; what cannot be tracked says why.

Run through tests/render_equiv/run_app.sh (RE_TEST_SCRIPT).
"""
import json
import math
import os
import subprocess
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from clip_common import GcsApi, R, T, settle, snap  # noqa: E402
from test_app_grade_keyframes import CL, MID, STORE, click, grab, inside, ready, seek, undo_count  # noqa: E402

check, wait_until, P, E, J = R.check, R.wait_until, R.P, R.E, json.dumps
W, H, FPS, N, START, OFF = 640, 360, 25, 100, 7.0, 0.4
MOVIE = os.path.join(R.WORK, "tracked.mp4")
TRK = "Tracker"


def path(f):
    """Centre (pixels), scale, angle (radians, clockwise) of the disc on frame f."""
    return 170 + 3.0 * f, 180 + 45 * math.sin(f / 15), 1 + 0.006 * f, 0.3 * math.sin(f / 25)


def movie():
    rng = np.random.default_rng(4)

    def noise(cell):
        g = rng.random((400 // cell + 80, 700 // cell + 80))

        def at(x, y):
            x, y = x / cell + 20, y / cell + 20
            i, j = np.floor(x).astype(int), np.floor(y).astype(int)
            fx, fy = x - i, y - j
            fx, fy = fx * fx * (3 - 2 * fx), fy * fy * (3 - 2 * fy)
            return (g[j, i] * (1 - fx) + g[j, i + 1] * fx) * (1 - fy) + (g[j + 1, i] * (1 - fx) + g[j + 1, i + 1] * fx) * fy
        return at
    disc, back = noise(8), noise(14)
    yy, xx = np.mgrid[0:H, 0:W].astype(float)
    still = 60 + 120 * back(xx, yy)
    p = subprocess.Popen(["ffmpeg", "-v", "error", "-y", "-f", "rawvideo", "-pix_fmt", "gray", "-s", f"{W}x{H}", "-r", str(FPS), "-i", "-",
                          "-c:v", "libx264", "-crf", "12", "-pix_fmt", "yuv420p", "-g", "25", MOVIE], stdin=subprocess.PIPE)
    for f in range(N):
        cx, cy, s, a = path(f)
        dx, dy = xx - cx, yy - cy
        lx, ly = (dx * math.cos(a) + dy * math.sin(a)) / s, (-dx * math.sin(a) + dy * math.cos(a)) / s
        inside_ = np.hypot(lx, ly) < 42
        px = still.copy()
        px[inside_] = (40 + 200 * disc(lx + 100, ly + 100))[inside_]
        p.stdin.write(np.clip(px, 0, 255).astype(np.uint8).tobytes())
    p.stdin.close()
    assert p.wait() == 0


def edit(text):
    proj = json.loads(text)
    for c in proj["timelines"]["items"][0]["state"]["clips"]:
        if c["clipId"] in ("c3", "c4"):
            c.update(linkedClipId="", isLinked=False, linkGroupId="", effects="")
        if c["clipId"] == "c3":
            c.update(itemPath="file://" + MOVIE, itemName="tracked.mp4", hasAudio=False, sourceOffset=OFF, durationSeconds=3.0, startTime=START)
    return json.dumps(proj, indent=2)


def grade(frame, **kw):
    """A dark circle on the disc as it is on `frame`."""
    x, y, s, _ = path(frame)
    w = {"type": "circle", "name": "Circle 1", "on": True, "invert": False, "size": round(42 * s / (H * 0.25) * 50, 2), "aspect": 50,
         "pan": round(x / W * 100, 2), "tilt": round((1 - y / H) * 100, 2), "rotate": 0, "opacity": 100, "soft1": 0}
    w.update(kw)
    return {"id": "grade", "type": "grade", "enabled": True,
            "nodes": [{"id": "n1", "type": "corrector", "enabled": True, "label": "", "params": {"gain-master": 0, "windows": [w]}}]}


def put(api, g, label="setup"):
    api.exec(f"{P}.setClipGrade('c3', {J(g)}, {J(label)}); return true;")
    ready(api)
    api.exec(f"{CL}.nodeEditor.select('n1'); {STORE}.selectWindow('c3', 'n1', 0); return true;")
    ready(api)


def window(api):
    return api.eval(f"{P}.clipGrade('c3')")["nodes"][0]["params"]["windows"][0]


def at_frame(api, f):
    seek(api, START + f / FPS - OFF)


def go(api, button, timeout=60):
    click(api, inside(MID, button))
    wait_until(lambda: api.eval(f"{TRK}.running") is False, timeout, "tracked")
    ready(api)


def black(api, f):
    """The dark disc in the picture on media frame f: centre and radius (from its area)."""
    at_frame(api, f)
    ys, xs = np.nonzero(grab(api).max(2) < 12)
    h = json.loads(api.eval(f"{E}.grabCanvasFrame({J(os.path.join(R.WORK, 'tr.rgba'))})"))["height"]
    k = H / h
    return (xs.mean() * k, ys.mean() * k, math.sqrt(len(xs) / math.pi) * k) if len(xs) else (-1, -1, 0)


def follows(api, name, frames, dx=0.0, dy=0.0, tol=3.0, size=True):
    got = {}
    for f in frames:
        x, y, r = black(api, f)
        wx, wy, s, _ = path(f)
        got[f] = [round(x - wx - dx, 2), round(y - wy - dy, 2), round(r / (42 * s) - 1, 3)]
    check(name, all(math.hypot(v[0], v[1]) < tol and (not size or abs(v[2]) < 0.06) for v in got.values()), {"off by": got})


def main():
    movie()
    api = GcsApi(timeout=90)
    wait_until(lambda: api.eval(f"!!(editingWorkspaceLoader.item && {P})") is True, 60, "workspace")
    project, _, _ = T.load_fixture(api, "tracker", edit)
    ready(api)
    api.exec(f"{P}.selectOnly('c3'); root.currentWorkspace = 'Colour'; return true;")
    ready(api)
    mid = 45
    at_frame(api, mid)
    put(api, grade(mid))
    click(api, inside(CL + ".paletteBar", "paletteTab_tracker"))
    note = lambda: api.eval(inside(MID, "trackNote") + ".text")  # noqa: E731
    check("the Tracker palette: its buttons are ready, there is no track yet", api.eval(inside(MID, "trackBoth") + ".enabled") is True
          and api.eval(inside(MID, "trackStop") + ".enabled") is False and api.eval(inside(MID, "trackClear") + ".enabled") is False, {"note": note()})

    # --- both ways
    u, before = undo_count(api), window(api)
    go(api, "trackBoth")
    w = window(api)
    keys = {k: len(v["kf"]) for k, v in w.get("track", {}).items()}
    span = [w["track"]["x"]["kf"][0]["t"], w["track"]["x"]["kf"][-1]["t"]] if "track" in w else None
    check("tracked both ways: one undo step, over the whole clip, the window's own values stay",
          undo_count(api) == u + 1 and span and abs(span[0] - OFF) < 0.05 and abs(span[1] - (OFF + 3.0 - 1 / FPS)) < 0.05
          and {k: v for k, v in w.items() if k != "track"} == before, {"keys": keys, "span": span, "note": note()})
    follows(api, "the window is on the disc: place and size", (10, 25, 45, 60, 84))
    rot = api.eval(f"{STORE}.windows('c3', 'n1')[0].track.r")
    check("and its turn", abs(rot + math.degrees(path(84)[3] - path(mid)[3])) < 2, {"r": rot, "want": -math.degrees(path(84)[3] - path(mid)[3])})
    ov = api.eval(f"{CL}.windowOverlay.wins[0]")
    x, y, s, _ = path(84)
    check("the outline on the monitor follows too", abs(ov["pan"] - x / W * 100) < 1 and abs(ov["tilt"] - (1 - y / H) * 100) < 1, {"shown": [ov["pan"], ov["tilt"]]})
    api.exec(f"{CL}.showMiddle('qualifier'); return true;"); ready(api)
    wait_until(lambda: api.eval("Matte.sample(0.5, 0.5, 0).ok && Matte.usingProbe()") is True, 15, "probe")
    m = [api.eval(f"Matte.matteAt({px / W}, {py / H}, {STORE}.qualifier('c3','n1'), {STORE}.windows('c3','n1'))") for px, py in ((x, y), (path(mid)[0], path(mid)[1]))]
    check("the Highlight follows", m[0] > 0.9 and m[1] < 0.1, {"m": m})
    api.exec(f"{CL}.showMiddle('tracker'); return true;"); ready(api)
    snap("tracker.png")

    # --- moved after it, other edits
    api.exec(f"var v = {STORE}.windows('c3','n1')[0].pan; {STORE}.setWindow('c3','n1',0,'pan', v + 5); {STORE}.flush(); return true;"); ready(api)
    follows(api, "moved by hand afterwards: the same way, beside it", (20, 70), dx=0.05 * W)
    check("the track itself did not change", window(api)["track"] == w["track"], {})
    T.steps(api, "undo", 1); ready(api)
    n = api.tool("list_keyframes", {"clipId": "c3"}, source="ai", client="claude")
    check("the track is not among the keyframes of the window", "track" not in json.dumps(n), {"n": json.dumps(n)[:300]})

    # --- the picture of the node is turned by the node before it: the same disc, somewhere else on the monitor
    for name, effect, place in (("flipped", {"type": "flip", "params": {"horizontal": True, "vertical": False}}, lambda x, y: (W - x, y)),
                                ("upside down", {"type": "rotate", "params": {"angle": 180, "fill": False}}, lambda x, y: (W - x, H - y))):
        g = grade(mid)
        px, py = place(*path(mid)[:2])
        g["nodes"][0]["params"]["windows"][0].update(pan=round(px / W * 100, 2), tilt=round((1 - py / H) * 100, 2))
        g["nodes"].insert(0, {"id": "n0", "type": "corrector", "enabled": True, "label": "", "params": {"fx": [effect]}})
        at_frame(api, mid)
        put(api, g)
        go(api, "trackBoth")
        off = {}
        for f in (15, 45, 80):
            bx, by, br = black(api, f)
            wx, wy = place(*path(f)[:2])
            off[f] = [round(bx - wx, 2), round(by - wy, 2), round(br / (42 * path(f)[2]) - 1, 3)]
        r = api.eval(f"{STORE}.windows('c3', 'n1')[0].track.r")
        turn = math.degrees(path(80)[3] - path(mid)[3]) * (1 if name == "flipped" else -1)
        check(f"{name}: tracked where it is seen", all(math.hypot(v[0], v[1]) < 3 and abs(v[2]) < 0.06 for v in off.values()) and abs(r - turn) < 2, {"off by": off, "r": r, "want": turn})
    at_frame(api, mid)
    put(api, dict(grade(mid), nodes=[dict(grade(mid)["nodes"][0], params={"gain-master": 0, "windows": [w]})]))

    # --- saved and opened again
    api.exec("root.saveProject(); return true;"); settle()
    api.exec(f"root.loadProject({J(project)}); return true;")
    wait_until(lambda: api.eval(f"!!({P} && !loadingDialog.visible && {P}.clipsModel.count === 4 && {P}.clipGrade('c3'))") is True, 60, "opened again")
    api.exec(f"{P}.selectOnly('c3'); root.currentWorkspace = 'Colour'; return true;"); ready(api)
    follows(api, "saved and opened again", (30,))
    api.exec(f"{CL}.nodeEditor.select('n1'); {STORE}.selectWindow('c3','n1',0); {CL}.showMiddle('tracker'); return true;"); ready(api)
    u = undo_count(api)
    click(api, inside(MID, "trackClear"))
    check("Clear removes it, one step", "track" not in window(api) and undo_count(api) == u + 1, {"u": undo_count(api)})

    # --- in parts: a frame, then on from there; only the place
    at_frame(api, 30)
    put(api, grade(30))
    go(api, "trackNext")
    t = window(api)["track"]["x"]["kf"]
    check("one frame forward: one frame of track, the playhead goes along", abs(t[-1]["t"] - t[0]["t"] - 1 / FPS) < 0.002
          and abs(api.eval(f"{E}.position") / 1000 - (START + 31 / FPS - OFF)) < 0.021, {"kf": t, "at": api.eval(f"{E}.position")})
    go(api, "trackForward")
    follows(api, "tracked on from there: the parts are joined", (30, 31, 50, 80))
    click(api, inside(MID, "trackAxis_zoom")); click(api, inside(MID, "trackAxis_rotate"))
    at_frame(api, 30)
    put(api, grade(30))
    go(api, "trackForward")
    t = window(api)["track"]
    check("without Zoom and Rotate: only the place", {k["v"] for k in t["s"]["kf"]} == {1} and {k["v"] for k in t["r"]["kf"]} == {0}, {"s": t["s"], "r": t["r"]})
    follows(api, "... and the place is right", (50, 80), size=False)

    # --- nothing in it
    blank = grade(30, pan=50, tilt=50, size=0.5)
    put(api, blank)
    u = undo_count(api)
    go(api, "trackForward")
    check("a window with nothing in it: said, nothing written", "nothing in the window" in note() and undo_count(api) == u, {"note": note()})
    api.exec(f"{P}.setClipGrade('@timeline', {J(grade(30))}, 'x'); return true;"); ready(api)
    r = api.eval(f"{CL}.trackTask.start({{clipId: '@timeline', nodeId: 'n1', window: 0, at: 1}})")
    check("not for the grade of the whole timeline", r["error"]["code"] == "invalid_argument", r)
    api.exec(f"{P}.setClipGrade('@timeline', null, 'x'); return true;"); ready(api)

    # --- AI
    put(api, grade(mid))
    u = undo_count(api)
    r = api.tool("track_window", {"clipId": "c3", "nodeId": "n1", "time_s": START + mid / FPS - OFF}, source="ai", client="claude")
    ready(api)
    check("track_window: both ways, one AI step", r["ok"] and r["frames"] == 75 and abs(r["from_s"] - START) < 0.05 and abs(r["to_s"] - 9.96) < 0.05
          and undo_count(api) == u + 1, {"r": r})
    follows(api, "... on the disc", (12, 80))
    g = api.eval(f"{P}.clipGrade('c3')")
    r = api.tool("set_clip_grade", {"clipId": "c3", "grade": {k: g[k] for k in ("nodes",)}}, source="ai", client="claude")
    check("a grade with a track can be sent back", r["ok"], {"r": r.get("error")})
    r = api.tool("track_window", {"clipId": "c3", "nodeId": "n1", "action": "clear"}, source="ai", client="claude")
    check("clear", r["ok"] and r["cleared"] and "track" not in window(api), {"r": r})
    bad = [api.tool("track_window", dict({"clipId": "c3", "nodeId": "n1"}, **a), source="ai", client="claude")["error"]["code"]
           for a in ({"window": 5}, {"nodeId": "n9"}, {"time_s": 2.0}, {"clipId": "nope"}, {"pan": False, "tilt": False, "zoom": False, "rotate": False})]
    check("what does not fit is refused", bad == ["not_found", "not_found", "invalid_argument", "invalid_argument", "invalid_argument"], {"codes": bad})

    print("PASS" if not R.fails else "FAIL: " + ", ".join(R.fails), flush=True)
    return 0 if not R.fails else 1


if __name__ == "__main__":
    sys.exit(main())
