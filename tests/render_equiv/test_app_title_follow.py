#!/usr/bin/env python3
""""Follow object" of a title (title panel, Effects workspace), with mask files made here (no
model): a bright ball moves over a dark ground, a red title has to keep its distance from it.

Run through tests/render_equiv/run_app.sh (RE_TEST_SCRIPT).
"""
import json
import os
import sys
import time

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from clip_common import GcsApi, R, T, snap  # noqa: E402
from test_app_grade_keyframes import click, inside, ready, seek  # noqa: E402
import test_app_nested as N  # noqa: E402
import test_app_mask_track as B  # noqa: E402
from test_app_mask_grade import grade, om, picture  # noqa: E402
import maskfile as M  # noqa: E402

check, wait_until, P, E, J = R.check, R.wait_until, R.P, R.E, json.dumps
W, H, FPS, START, OFF = B.W, B.H, B.FPS, B.START, B.OFF
T0, LEN, REF = 7.6, 2.2, 8.4                                 # the title; where Follow is pressed (timeline)
FRAMES = tuple(range(192, 243, 10))                          # of the timeline
PANEL = "editingWorkspaceLoader.item"
FILE = "masks/000/ball_test.gcsmask"


def track(path, radius, shake=0):
    n, side, out = 100, 200, []
    yy, xx = np.mgrid[0:n, 0:n] + 0.5
    for f in range(85):
        cx, cy = B.centre(f / FPS)
        cx += shake * (-1) ** f
        x, y = round(cx - side / 2), round(cy - side / 2)
        d = np.hypot(xx * side / n + x - cx - 0.5, yy * side / n + y - cy - 0.5)
        raw = (np.clip((radius(f / FPS) - d) / 2 + 0.5, 0, 1) * 255 + 0.5).astype(np.uint8).tobytes()
        out.append((round(f * 1e6 / FPS), (x, y, side, side), n, n, raw, True))
    os.makedirs(os.path.dirname(path), exist_ok=True)
    M.write(path, (W, H), out, name="ball.mp4")


def edit(text):
    proj = json.loads(B.edit(text))
    state = proj["timelines"]["items"][0]["state"]
    if all(t["trackId"] != "V2" for t in state["tracks"]):
        state["tracks"].insert(0, T.tr("V2", "video"))
    for c in state["clips"]:
        if c["clipId"] == "c4":
            c.update(trackId="V2", clipKind="title", itemPath="", sourceItemId="", itemName="Rider", hasVideo=True, hasAudio=False, startTime=T0,
                     durationSeconds=LEN, sourceOffset=0,
                     titleParams=J({"text": "XOX", "font-desc": "Sans Bold 24", "color": 0xFFFF0000, "outline-color": 0, "foreground-color": 0, "draw-shadow": False,
                                    "shaded-background": False, "halignment": "position", "valignment": "position", "xpos": 0.3, "ypos": 0.2}))
    return json.dumps(proj, indent=2)


def red(raw):
    """middle and width of the title"""
    a = picture(raw)
    y, x = np.nonzero(a[:, :, 0] - a[:, :, 2] > 90)
    return (float((x.min() + x.max()) / 2), float((y.min() + y.max()) / 2), int(x.max() - x.min() + 1)) if len(x) else None


def ball(f):
    return B.centre(f / FPS - START + OFF)


def main():
    B.movie()
    api = GcsApi(timeout=90)
    wait_until(lambda: api.eval(f"!!(editingWorkspaceLoader.item && {P})") is True, 60, "workspace")
    home = os.path.dirname(T.load_fixture(api, "title_follow", edit)[0])
    ready(api)
    for d in (home, R.WORK):
        track(os.path.join(d, FILE), lambda t: B.RADIUS)
    api.exec(f"{P}.selectOnly('c4'); root.currentWorkspace = 'Effects'; return true;"); ready(api)
    seek(api, REF)
    root = inside(PANEL, "titleFollow")
    at = lambda n: inside(PANEL, n)  # noqa: E731
    text = lambda: api.eval(at("followNote") + ".text")  # noqa: E731
    entry = lambda: api.eval(f"{P}.clipEffects('c4').find(function(e) {{ return e.type === 'transform' }}) || null")  # noqa: E731
    seen = lambda: {f: red(v) for f, v in N.preview(api, FRAMES, "t").items()}  # noqa: E731
    back = lambda: (api.exec(f"{E}.setClips({P}.clipsArray()); return true;"), ready(api))  # noqa: E731

    def other(name, *a, **k):
        """another tracking of the same clip"""
        track(os.path.join(home, f"masks/000/{name}.gcsmask"), *a, **k)
        api.exec(f"{P}.setClipGrade('c3', {J(grade(om(layers=[{'file': f'masks/000/{name}.gcsmask'}]), **{'gain-master': 1}))}, 'mask'); return true;"); ready(api)

    def press(name):
        api.exec(f"var o = {at(name)}, f = o.parent; while (f && f.contentY === undefined) f = f.parent; if (f) f.contentY = Math.max(0, f.contentHeight - f.height); return true;")
        ready(api)
        click(api, at(name)); ready(api)

    def moved(shots, zero, share=1.0, off=1.6):
        """frames where the title is not as far from its place as the ball from where it was at REF"""
        r, bad = ball(REF * FPS), {}
        for f, s in shots.items():
            b = ball(f)
            want = (zero[0] + share * (b[0] - r[0]), zero[1] + share * (b[1] - r[1]))
            if s is None or max(abs(s[0] - want[0]), abs(s[1] - want[1])) > off:
                bad[f] = {"title": s, "wanted": want}
        return bad

    check("nothing is tracked: it says what to do", "Track an object" in text() and api.eval(at("followGo") + ".visible") is False, {"note": text()})
    api.exec(f"{P}.setClipGrade('c3', {J(grade(om(), **{'gain-master': 1}))}, 'mask'); return true;"); ready(api)
    still = seen()
    zero = still[FRAMES[0]]
    check("the title stands still", zero is not None and all(s[:2] == zero[:2] for s in still.values()), still)
    seek(api, REF)
    check("the tracked object can be chosen", api.eval(at("followObject") + ".currentText") == "ball.mp4, node 1", {"text": api.eval(at("followObject") + ".currentText")})
    press("followGo")
    snap("title_follow.png")
    e = entry()
    n = {k: len(v["kf"]) if isinstance(v, dict) else v for k, v in e["params"].items()}
    check("its movement is in Position and Zoom, with few keyframes; it says so", e["follow"]["clip"] == "c3" and abs(e["follow"]["at"] - (REF - START + OFF)) < 0.021
          and 2 <= n["fposx"] < 12 and 3 < n["fposy"] < 45 and n["fwidth"] == W and text().startswith("The title moves with the object"), {"entry": n, "follow": e["follow"], "note": text()})
    a = N.preview(api, FRAMES, "p")
    shots = {f: red(v) for f, v in a.items()}
    check("the title keeps its distance from the ball on every frame", moved(shots, zero) == {}, moved(shots, zero))
    r, _ = N.render(api, api.eval(f"{P}.clipsArray()"), 10.0, "follow")
    N.same("render == preview", a, r, cpu_rim=api.eval("AiModels.cpuMode"))

    api.exec(f"{P}.undo(); return true;"); ready(api)
    check("one undo step", entry() is None, {"entry": entry()})
    api.exec(f"{P}.redo(); return true;"); ready(api)
    press("followStop")
    check("stop: it is where it was", entry() is None and seen() == still, {"entry": entry()})

    # Fade works on a title; a colour effect would make its see-through picture opaque: it does nothing
    clips = api.eval(f"{P}.clipsArray()")
    bright = {"id": "b", "type": "brightness", "name": "Brightness", "enabled": True, "params": {"brightness": 0.8}}
    fade = {"id": "f", "type": "fade", "name": "Fade from/to Black", "enabled": True, "params": {"in": 1.6, "out": 0}}
    before, got = N.preview(api, FRAMES[1:3], "before"), {}
    for name, fx in (("colour effect", [bright]), ("fade", [bright, fade])):
        c = [dict(x, effects=J(fx)) if x["clipId"] == "c4" else x for x in clips]
        N.put(api, c)
        a = N.preview(api, FRAMES[1:3], "fx")
        v, v0 = picture(a[FRAMES[1]]), picture(before[FRAMES[1]])
        under = (v0[:, :, 0] - v0[:, :, 2]) < 12
        got[name] = {"text": int(np.abs(v - v0)[~under].max()), "under it": int(np.abs(v - v0)[under].max())}
        r, _ = N.render(api, c, 10.0, name.replace(" ", "_"))
        N.same(f"{name} on a title: render == preview", a, r, limit=1, cpu_rim=api.eval("AiModels.cpuMode"))
    check("fade acts on the title, a colour effect does not hide the picture", got["colour effect"] == {"text": 0, "under it": 0}
          and got["fade"]["text"] > 60 and got["fade"]["under it"] < 14, got)
    back()
    # changed in the running preview, next to an effect that does not act
    api.exec(f"{P}.setClipEffects('c4', {J([bright, fade])}, true); return true;"); ready(api)
    api.exec(f"{P}.setClipEffects('c4', {J([dict(bright, enabled=False), dict(fade, params={'in': 0, 'out': 0})])}, true); return true;"); ready(api)
    check("changed in the running preview", seen() == still, seen())
    api.exec(f"{P}.setClipEffects('c4', [], true); return true;"); ready(api)

    # the clip in half size at another place, and a position the title had before
    half = [{"id": "z", "type": "transform", "enabled": True, "params": {"fposx": 100, "fposy": 90, "fwidth": W / 2, "fheight": H / 2}}]
    api.exec(f"{P}.setClipEffects('c3', {J(half)}, true); return true;"); ready(api)
    api.exec(f"{P}.setClipEffects('c4', {J([dict(half[0], params={'fposx': 20, 'fposy': 30, 'fwidth': W, 'fheight': H})])}, true); return true;"); ready(api)
    seek(api, REF)
    press("followGo")
    own = (zero[0] + 20, zero[1] + 30)
    shots = seen()
    check("a clip that is smaller in the frame moves it less; the title's own position counts", moved(shots, own, 0.5) == {}, moved(shots, own, 0.5))
    press("followStop")
    check("stop: its own position again", entry()["params"]["fposx"] == 20 and "follow" not in entry() and entry()["params"]["fwidth"] == W, entry())
    api.exec(f"{P}.setClipEffects('c3', [], true); {P}.setClipEffects('c4', [], true); return true;"); ready(api)

    # the object grows; a mask that trembles
    other("grows", lambda t: 20 + 10 * t)
    seek(api, REF)
    press("followGo")
    press("followSize")
    shots, at_ref = seen(), 20 + 10 * (REF - START + OFF)
    want = {f: zero[2] * (20 + 10 * (f / FPS - START + OFF)) / at_ref for f in FRAMES}
    check("it grows with the object", entry()["follow"]["size"] is True and all(abs(shots[f][2] - want[f]) < 3 for f in FRAMES), {"width": {f: shots[f][2] for f in FRAMES}, "wanted": want})
    seek(api, T0)                                           # its size changes on every frame: does it still play?
    t = time.monotonic()
    api.exec(f"{E}.play(); return true;")
    wait_until(lambda: api.eval(f"{E}.position") >= (T0 + LEN - 0.2) * 1000, 20, "playing over the title")
    t = time.monotonic() - t
    api.exec(f"{E}.pause(); return true;"); ready(api)
    check("it plays at its speed", t < LEN + 1.5, {"seconds": t})
    if api.eval(f"{E}.glMode"):
        api.exec(f"{E}.setPreviewScale(2); return true;"); ready(api)
        small = {f: red(np.repeat(np.repeat(v.reshape(H // 2, W // 2, 4), 2, 0), 2, 1).reshape(-1) if v.size == W * H else v) for f, v in N.preview(api, FRAMES, "s").items()}
        api.exec(f"{E}.setPreviewScale(1); return true;"); ready(api)
        check("the same place in the half size preview", all(small[f] and max(abs(small[f][i] - shots[f][i]) for i in range(3)) < 4 for f in FRAMES), {"half": small, "full": shots})
    press("followStop")
    api.exec(f"{root}.wantSize = false; return true;")
    other("trembles", lambda t: B.RADIUS, shake=6)
    seek(api, REF)
    api.exec(f"{root}.wantEven = 0; return true;"); press("followGo")
    def off():
        """how far the keyframes are from the ball's own way (its x goes on steadily)"""
        k = entry()["params"]["fposx"]["kf"]
        t, v = np.array([q["t"] for q in k]), np.array([q["v"] for q in k])
        d = v - B.centre(0)[0] - (B.centre(1)[0] - B.centre(0)[0]) * (t + T0 - START + OFF)
        return round(float((d.max() - d.min()) / 2), 2)
    rough = off()
    api.exec(f"{root}.change('even', 40); return true;"); ready(api)
    even = off()
    check("smoothness takes the trembling out, at the ends too", rough > 5.5 and even < 1.5, {"off without": rough, "with": even, "keys": len(entry()["params"]["fposx"]["kf"])})

    api.exec(f"{P}.setClipGrade('c3', null, 'none'); return true;"); ready(api)
    check("the object is gone: following can still be ended", api.eval(at("followGo") + ".enabled") is False and api.eval(at("followStop") + ".visible") is True, {})
    print("PASS" if not R.fails else "FAIL: " + ", ".join(R.fails), flush=True)
    return 0 if not R.fails else 1


if __name__ == "__main__":
    sys.exit(main())
