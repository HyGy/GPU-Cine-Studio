#!/usr/bin/env python3
"""Fine edges of an object mask, in the running app: the masks are discs a bit larger than the
ball, the model (a small one in place of ViTMatte) knows what is bright: with fine edges the
node changes the ball and nothing beside it.

  - without the model it is refused and said; with it the work begins at once, says how far it
    is, can be stopped and gone on with; the first masks stay as they are
  - the picture and the export use the fine ones; off and on again needs no work; undo
  - a new click and a new track get theirs by themselves

Run through tests/render_equiv/run_app.sh (RE_TEST_SCRIPT).
"""
import json
import os
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ai_fixture as F  # noqa: E402
from clip_common import GcsApi, R, T, snap, xdo  # noqa: E402
from test_app_grade_keyframes import CL, MID, click, inside, point, ready, seek, undo_count  # noqa: E402
import test_app_nested as N  # noqa: E402
import test_app_mask_grade as G  # noqa: E402
import test_app_mask_track as B  # noqa: E402

check, wait_until, P, E, J = R.check, R.wait_until, R.P, R.E, json.dumps
S, OV = CL + ".maskTask", CL + ".maskOverlay"
W, H, START, OFF = B.W, B.H, B.START, B.OFF
FRAMES = (175, 196, 224, 249)
WIDE = 9                                                    # the masks are that much larger than the ball


def main():
    B.movie()
    api = GcsApi(timeout=90)
    wait_until(lambda: api.eval(f"!!(editingWorkspaceLoader.item && {P})") is True, 60, "workspace")
    home = os.path.dirname(T.load_fixture(api, "mask_fine", B.edit)[0])
    ready(api)
    G.track(os.path.join(home, G.FILE), B.RADIUS + WIDE)
    srv = F.Files()
    runtimes = F.real_runtimes(srv, B.LIBS)
    ids = [r["id"] for r in runtimes]
    F.set_list(api, runtimes, [F.tracking_model(srv, "sam21-tiny", ids), F.edge_model(srv, "vitmatte-small", ids)])
    api.exec("AiModels.download('sam21-tiny'); return true;")
    check("the mask's model is there", F.wait_state(api, "sam21-tiny", "ready", "failed") == "ready", {})
    api.exec(f"{P}.selectOnly('c3'); root.currentWorkspace = 'Colour'; return true;"); ready(api)

    def put(om, label="setup"):
        api.exec(f"{P}.setClipGrade('c3', {J(G.grade(om))}, {J(label)}); return true;"); ready(api)
    api.exec(f"{P}.setClipGrade('c3', null, 'none'); return true;"); ready(api)
    plain = N.preview(api, FRAMES, "plain")
    put(G.om())
    api.exec(f"{CL}.nodeEditor.select('n1'); return true;"); ready(api)
    seek(api, START + 1.2)
    click(api, inside(CL + ".paletteBar", "paletteTab_mask"))
    mask = lambda: api.eval(f"{S}.mask('c3', 'n1')")  # noqa: E731
    note = lambda: api.eval(inside(MID, "maskNote") + ".text")  # noqa: E731
    seen = lambda n: api.eval(inside(MID, n) + ".visible")  # noqa: E731

    def times(f):
        path = os.path.join(home, f or "")
        return sorted(e[0] for e in G.M.read(path)["frames"]) if f and os.path.exists(path) else []

    def idle():
        wait_until(lambda: api.eval(f"!{S}.refining && ObjectMask.asked.length === 0 && !MaskTracker.running"), 90, "the models")
        ready(api)

    def ring(shots):
        """how much is changed beside the ball, and how bright the ball still is"""
        yy, xx = np.mgrid[0:H, 0:W]
        beside, ball = 0, 0
        for f in shots:
            a, b = G.picture(plain[f]), G.picture(shots[f])
            on = a.max(2) > 150
            d = np.hypot(xx - xx[on].mean(), yy - yy[on].mean())
            near = (d > B.RADIUS + 3) & (d < B.RADIUS + WIDE - 2)
            beside, ball = max(beside, float(np.abs(a - b).max(2)[near].mean())), max(ball, int(b.max(2)[d < B.RADIUS - 2].max()))
        return round(beside, 1), ball

    a = ring(N.preview(api, FRAMES, "rough"))
    check("(the first masks take too much)", a[0] > 20 and a[1] < 110, {"beside, ball": a})
    seek(api, START + 1.2)
    u = undo_count(api)
    click(api, inside(MID, "maskFine"))
    check("without its model: said, nothing changed", "ViTMatte" in note() and undo_count(api) == u and api.eval(inside(MID, "maskFine") + ".checked") is False, {"note": note()})
    snap("mask_fine_none.png")
    api.exec("AiModels.download('vitmatte-small'); return true;")
    check("ViTMatte's place in the list", F.wait_state(api, "vitmatte-small", "ready", "failed") == "ready", {"error": F.item(api, "vitmatte-small", "error")})
    check("it is no model to click with", len(api.eval(f"{S}.versions.map(function(v) {{ return v.name }})")) == 1, {})

    # ---- stopped, gone on with
    api.exec(f"{MID}.maskPanel.note = ''; return true;")
    x, y = point(api, inside(MID, "maskStop"))
    api.exec(f"{S}.setFine('c3', 'n1', true); return true;")
    wait_until(lambda: api.eval("MaskEdges.progress") > 0.02, 60, "some progress")
    text = api.eval(inside(OV, "maskNoticeText") + ".text")
    xdo("mousemove", "--sync", x, y); xdo("click", 1); idle()
    snap("mask_fine_stopped.png")
    l = mask()["layers"][0]
    part, whole = times(l["fine"]), times(G.FILE)
    check("it runs at once, one undo step, says how far it is", undo_count(api) == u + 1 and text.startswith("Refining the edges... ") and "%" in text, {"text": text})
    check("stopped: what is done stays, and that some are left is said", 1 < len(part) < len(whole) and "Stopped" in note() and seen("maskFineGoOn") is True, {"done": len(part), "of": len(whole), "note": note()})
    click(api, inside(MID, "maskFineGoOn")); idle()
    f = mask()["layers"][0]["fine"]
    check("gone on with: every frame has one, in a new file", times(f) == whole and f != l["fine"] and seen("maskFineGoOn") is False, {"n": len(times(f))})
    b = N.preview(api, FRAMES, "fine")
    a = ring(b)
    check("the ball and nothing beside it", a[0] < 6 and a[1] < 110, {"beside, ball": a})
    clips = api.eval(f"{P}.clipsArray()")
    os.makedirs(os.path.join(R.WORK, "masks", "000"), exist_ok=True)
    for n in (G.FILE, f):
        with open(os.path.join(home, n), "rb") as i, open(os.path.join(R.WORK, n), "wb") as o:
            o.write(i.read())
    r, _ = N.render(api, clips, 10.0, "fine")
    N.same("render == preview", b, r)
    seek(api, START + 1.2)
    shown = api.eval(inside(OV, "maskOverlayImage") + ".source")
    check("the coloured mask is the fine one too", os.path.basename(f) in shown, {"source": shown})

    # ---- off and on, undo
    click(api, inside(MID, "maskFine"))
    a = ring(N.preview(api, FRAMES, "off"))
    check("off: the first masks again", a[0] > 20, {"beside, ball": a})
    api.exec(f"{S}.setFine('c3', 'n1', true); return true;")
    busy = api.eval(f"{S}.refining")
    ready(api)
    check("on again: they are there already", busy is False and ring(N.preview(api, FRAMES, "on"))[0] < 6, {"busy": busy})
    T.steps(api, "undo", 1); ready(api)
    check("undo: off", mask()["fine"] is False and ring(N.preview(api, FRAMES, "undone"))[0] > 20, {})
    T.steps(api, "redo", 1); ready(api)

    # ---- a click and a track of their own
    seek(api, START + 1.2)
    click(api, inside(MID, "maskClear"))
    check("clear", mask()["layers"] == [], mask())
    x, y = B.centre(OFF + 1.2)
    click(api, inside(OV, "maskOverlayMouse"), 1, x / W, y / H)
    wait_until(lambda: api.eval("ObjectMask.asked.length") == 0, 60, "the click")
    check("a clicked mask without fine edges stays so", mask()["fine"] is False and "fine" not in mask()["layers"][-1], mask())
    click(api, inside(MID, "maskFine")); idle()
    l = mask()["layers"]
    check("one frame", len(times(l[-1]["fine"])) == 1, {"layers": l})
    click(api, inside(MID, "maskForward"))
    wait_until(lambda: api.eval("MaskTracker.running") is True, 30, "tracking"); idle()
    l = [x for x in mask()["layers"] if "t" not in x]
    check("the track gets its fine edges by itself", len(l) == 1 and len(times(l[0]["file"])) > 20 and times(l[0]["fine"]) == times(l[0]["file"]), {"layers": l})
    x, y = B.centre(OFF + 2.0)
    seek(api, START + 2.0)
    api.exec(f"{S}.addPoint('c3', 'n1', {OFF + 2.0}, {(x - 12) / W}, {y / H}, false); return true;"); idle()
    l = mask()["layers"][-1]
    check("a correction on the way too", "t" in l and len(times(l["fine"])) == 1, l)

    print("PASS" if not R.fails else "FAIL: " + ", ".join(R.fails), flush=True)
    return 0 if not R.fails else 1


if __name__ == "__main__":
    sys.exit(main())
