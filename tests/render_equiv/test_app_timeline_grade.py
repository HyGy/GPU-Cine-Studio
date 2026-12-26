#!/usr/bin/env python3
"""The grade of the whole timeline (Colour tab, Timeline mode), in the running app.

The Clip / Timeline choice of the node editor, nodes and values as on a clip, one
undo step each, the element out of the way without a grade, the picture = the same
grade on a clip that fills the canvas, keyframes in timeline time, thumbnails and
picker, stills, export = preview, saved and opened again, a timeline inside another
keeps its grade, the AI tools.

Run through tests/render_equiv/run_app.sh (RE_TEST_SCRIPT).
"""
import glob
import json
import os
import shutil
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from clip_common import GcsApi, R, T, settle, snap, xdo  # noqa: E402
import test_app_nested as N  # noqa: E402
import test_app_nested_rules as NR  # noqa: E402
import test_app_render_range as RR  # noqa: E402
from test_app_grade_keyframes import CL, INSP, KF, click, grab, inside, named, point, ready, seek, typed, undo_count  # noqa: E402

check, wait_until, P, E, S, J = R.check, R.wait_until, R.P, R.E, NR.S, json.dumps
NE, KP = CL + ".nodeEditor", CL + ".keyframePanel"
LOOK = {"saturation": 0.4, "gain-r": 1.3, "lift-b": 0.05}


def grade(params, **kw):
    return dict({"id": "grade", "type": "grade", "enabled": True,
                 "nodes": [{"id": "n1", "type": "corrector", "enabled": True, "label": "", "params": params}]}, **kw)


def put(api, who, g, label="setup"):
    api.exec(f"{P}.setClipGrade({J(who)}, {J(g)}, {J(label)}); return true;")
    ready(api)


def off(a, b):
    """[largest difference, how many pixels differ, the first of them]"""
    d = np.abs(a - b).max(2)
    at = np.argwhere(d > 0)
    return [int(d.max()), len(at), at[:1].tolist() and [at[0].tolist(), a[tuple(at[0])].tolist(), b[tuple(at[0])].tolist()]]


def near(a, b):
    return np.array_equal(a, b)


def tl_grade(api):
    return api.eval(f"{P}.timelineGrade")


def pick_mode(api, name):
    click(api, inside(NE, "gradeModeButton"))
    click(api, f"(function(){{var m={NE}.modeMenu; for(var i=0;i<m.count;i++) if(m.itemAt(i).text==={J(name)}) return m.itemAt(i)}})()")


def main():
    api = GcsApi(timeout=90)
    wait_until(lambda: api.eval(f"!!(editingWorkspaceLoader.item && {P})") is True, 60, "workspace")
    path, _, _ = T.load_fixture(api, "timelinegrade", NR.edit)
    ready(api)
    gl = api.eval(f"{E}.glMode")
    api.exec(f"{P}.selectOnly('c1'); root.currentWorkspace = 'Colour'; return true;")
    ready(api)
    times = (0.52, 3.52, 8.0)
    plain = {}
    for s in times:
        seek(api, s)
        plain[s] = grab(api)

    # --- the switch
    title = lambda: api.eval(inside(NE, "gradeModeText") + ".text")  # noqa: E731
    seek(api, 0.52)
    first = title()
    pick_mode(api, "Timeline")
    check("the node editor's name is a menu: Clip / Timeline", api.eval(CL + ".wholeTimeline") is True and title() == "Timeline" != first
          and api.eval(CL + ".clipId") == "@timeline" and api.eval(NE + ".grade") is None, {"was": first, "now": title()})
    u, before = undo_count(api), api.eval(f"{P}.clipsArray()")
    st0 = N.commits(api)
    click(api, inside(NE, "addSerialButton"))
    check("a node: one undo step, no clip changes, the picture stays", undo_count(api) == u + 1 and len(tl_grade(api)["nodes"]) == 1
          and api.eval(f"{P}.clipsArray()") == before and np.array_equal(grab(api), plain[0.52]), {"g": tl_grade(api)})
    nid = tl_grade(api)["nodes"][0]["id"]
    api.exec(f"{NE}.select({J(nid)}); return true;"); ready(api)
    typed(api, INSP, "saturation", 0)
    grey = {}
    for s in times:
        seek(api, s)
        grey[s] = grab(api)
    check("a typed value works on every clip", all(np.abs(g - g.mean(2, keepdims=True)).max() <= 2 and not np.array_equal(g, plain[s]) for s, g in grey.items()),
          {"max": [int(np.abs(g - g.mean(2, keepdims=True)).max()) for g in grey.values()]})
    snap("timeline_grade.png")
    st1 = N.commits(api)
    check("nothing of the timeline is built again for it", st1["fullRebuilds"] == st0["fullRebuilds"] and st1["issued"] == st0["issued"], {"a": st0, "b": st1})

    # --- a drag: live, one step
    seek(api, 0.52)
    u = undo_count(api)
    x, y = point(api, inside(INSP, "slider_contrast"), 0.8)
    xdo("mousemove", "--sync", x, y); xdo("mousedown", 1)
    for d in (8, 20, 34):
        xdo("mousemove", "--sync", x + d, y)
    ready(api)
    live = grab(api)
    xdo("mouseup", 1); ready(api)
    check("a drag is seen while dragging and is one step", undo_count(api) == u + 1 and not np.array_equal(live, grey[0.52])
          and np.array_equal(live, grab(api)) and tl_grade(api)["nodes"][0]["params"].get("contrast", 1) != 1, {"p": tl_grade(api)["nodes"][0]["params"]})
    T.steps(api, "undo", 1); ready(api)
    back = grab(api)
    T.steps(api, "undo", 2); ready(api)
    none = grab(api)
    check("undo step by step to no grade at all", np.array_equal(back, grey[0.52]) and np.array_equal(none, plain[0.52]) and tl_grade(api) is None, {})
    T.steps(api, "redo", 2); ready(api)
    check("redo", np.array_equal(grab(api), grey[0.52]), {})

    # --- the same grade on a clip that fills the canvas gives the same picture
    put(api, "@timeline", grade(LOOK))
    a = grab(api)
    put(api, "@timeline", None)
    row = api.eval(f"{P}.clipsArray()")
    put(api, "c1", grade(LOOK))
    b = grab(api)
    put(api, "c1", None)
    d = int(np.abs(a - b).max())
    check("the maths is that of a clip's grade", d <= (1 if gl else 3), {"max": d, "clips": len(row)})

    # --- switched off, thumbnails, picker
    put(api, "@timeline", grade(LOOK, enabled=False))
    check("switched off: the picture as it was", np.array_equal(grab(api), plain[0.52]), {})
    put(api, "@timeline", grade(LOOK))
    api.exec(f"{NE}.select('n1'); {CL}.showMiddle('qualifier'); return true;"); ready(api)
    wait_until(lambda: "n1" in str(api.eval(f"{E}.gradeNodeThumbsInfo('@timeline')")), 10, "thumbnails")
    wait_until(lambda: api.eval("Matte.sample(0.5, 0.5, 0).ok && Matte.usingProbe()") is True, 10, "probe")
    px = api.eval("Matte.sample(0.5, 0.5, 0)")
    h, w = plain[0.52].shape[:2]
    want = plain[0.52][h // 2 - 2:h // 2 + 3, w // 2 - 2:w // 2 + 3].reshape(-1, 3) / 255
    check("the picker reads the finished picture before the grade", px["ok"] and all(want[:, i].min() - 0.02 <= px[c] <= want[:, i].max() + 0.02 for i, c in enumerate("rgb")),
          {"px": px, "want": want.mean(0).tolist()})
    pl = api.eval(f"{CL}.placement")
    check("windows lie on the whole canvas", pl["ok"] and pl["x"] == pl["y"] == 0 and pl["width"] == pl["canvasWidth"] and pl["height"] == pl["canvasHeight"], {"p": pl})
    api.exec(f"{CL}.showMiddle('curves'); return true;")

    # --- a still from here goes back to here
    r = api.eval(f"{CL}.stillInfo()")
    check("a still taken here keeps this grade", r["grade"]["nodes"][0]["params"] == LOOK and r["clipName"] == "Timeline", {"r": r})

    # --- keyframes in the time of the timeline
    end = api.eval(f"{P}.contentEndSeconds")
    api.exec(f"{CL}.showRight('keyframes'); return true;"); ready(api)
    seek(api, 3.0)
    check("the keyframe editor spans the timeline", abs(api.eval(f"{KF}.duration") - end) < 1e-6 and abs(api.eval(f"{KF}.time") - 3.0) < 1e-6, {"d": api.eval(f"{KF}.duration")})
    put(api, "@timeline", grade({"saturation": {"kf": [{"t": 1.0, "v": 1}, {"t": 7.0, "v": 0}]}, "gain-master": 1.1}))
    seek(api, 4.0)
    k = grab(api)
    check("halfway the value is halfway", abs(api.eval(f"{INSP}.val('saturation', 1)") - 0.5) < 1e-6, {"s": api.eval(f"{INSP}.val('saturation', 1)")})
    keyed = tl_grade(api)
    put(api, "@timeline", grade({"saturation": 0.5, "gain-master": 1.1}))
    check("... and so is the picture", int(np.abs(k - grab(api)).max()) <= 1, {"max": int(np.abs(k - grab(api)).max())})
    put(api, "@timeline", keyed)

    # --- the export, started as the Render page does it
    frames = [int(x) for x in os.environ["GCS_RENDER_TAP_FRAMES"].split(",")]
    frames = [n for n in frames if n < end * 25 - 1]
    pre = N.preview(api, frames, "tg")
    api.exec("root.currentWorkspace = 'Render'; return true;"); settle()
    wait_until(lambda: api.eval(f"!!{RR.RS}") is True, 60, "render workspace")
    os.makedirs(RR.OUT, exist_ok=True)
    api.eval(f"{RR.RS}.selectCpuEncoderForTests()")
    shutil.rmtree(R.TAP, ignore_errors=True)
    _, st = RR.export(api, "tg")
    tap = {int(p.split("_")[-1][:-5]): np.fromfile(p, np.uint8) for p in glob.glob(R.TAP + "/*.rgba")}
    check("the export ends well", st and st[0] in ("Completed", "Done", "Finished", "completed"), {"st": st})
    N.same("export == preview with a keyframed grade on the timeline", pre, tap)
    other = api.eval(f"{S}.timelineGradeJson('tl2')")
    check("another timeline's export does not get it", other == "" and json.loads(api.eval(f"{S}.timelineGradeJson('')")) == keyed, {"o": other})

    # --- a timeline inside another one keeps its grade, under the clip's own
    api.exec("root.currentWorkspace = 'Editing'; return true;"); settle()
    inner = {}
    for s in times:
        seek(api, s)
        inner[s] = grab(api)
    T.switch(api, "tl2", 2); ready(api)
    check("the other timeline has none of its own", tl_grade(api) is None and undo_count(api) == 0, {"g": tl_grade(api)})
    diff = {}
    for s in times:
        seek(api, s + 1.0)
        diff[s] = np.abs(grab(api) - inner[s])
    check("a timeline as a clip shows its grade, keyframes at its own time",
          all(x.max() <= 1 for x in diff.values()) if gl else all((x.max(2) > 8).mean() < 0.04 for x in diff.values()),
          {"max": {s: int(x.max()) for s, x in diff.items()}, "share": {s: float((x.max(2) > 8).mean()) for s, x in diff.items()}})
    seek(api, 1.52)
    a = grab(api)
    put(api, "nv", grade({"saturation": 0}))
    g = grab(api)
    check("the clip's own grade comes after it", np.abs(g - g.mean(2, keepdims=True)).max() <= 2 and not np.array_equal(a, g), {})
    put(api, "@timeline", grade({"gain-master": 0}))
    check("and then the outer timeline's", grab(api).max() <= 1, {"max": int(grab(api).max())})
    put(api, "@timeline", None)
    put(api, "nv", None)
    check("both gone again", np.array_equal(grab(api), a), {})
    T.switch(api, "tl1", len(before)); ready(api)
    seek(api, 0.52)
    check("back: its grade is there", tl_grade(api) == keyed and near(grab(api), inner[0.52]), {"g": tl_grade(api), "off": off(grab(api), inner[0.52])})

    # --- saved and opened again
    api.exec("root.saveProject(); return true;"); settle()
    with open(path) as f:
        items = json.load(f)["timelines"]["items"]
    check("saved, only where there is one", items[0]["state"].get("timelineGrade") == [keyed] and "timelineGrade" not in items[1]["state"], {})
    put(api, "@timeline", None)
    check("removed: the plain picture", np.array_equal(grab(api), plain[0.52]), {})
    api.exec(f"root.loadProject({J(path)}); return true;")
    wait_until(lambda: api.eval(f"!!({P} && !loadingDialog.visible && {P}.clipsModel.count === {len(before)} && {P}.timelineGrade)") is True, 60, "opened again")
    seek(api, 0.52)
    check("opened again: the same grade and picture", tl_grade(api) == keyed and near(grab(api), inner[0.52]), {"off": off(grab(api), inner[0.52])})

    # --- AI
    def tool(name, **a):
        r = api.tool(name, a, source="ai", client="claude")
        ready(api)
        return r
    g = {"nodes": [{"id": "n1", "type": "corrector", "params": {"saturation": 0}}]}
    r = tool("set_clip_grade", clipId="@timeline", grade=g)
    check("set_clip_grade on @timeline: one AI step", r["ok"] and r["applied"] and r["undoLabel"].startswith("AI: ") and near(grab(api), grey[0.52]), {"r": r, "off": off(grab(api), grey[0.52])})
    r = tool("set_keyframes", clipId="@timeline", effectId="grade", param="n1/saturation", keyframes=[{"time_s": 1.0, "value": 1}, {"time_s": 5.0, "value": 0.2}])
    t = tool("get_timeline", include=["effects", "keyframes"], time_format="seconds")
    check("set_keyframes and get_timeline", r["ok"] and t["timelineGrade"]["nodes"][0][3]["saturation"] == {"keyframes": [[1.0, 1], [5.0, 0.2]]}, {"r": r, "t": t.get("timelineGrade")})
    r = [tool("set_clip_effects", clipId="@timeline", effects=[]), tool("set_clip_grade", clipId="@timeline", grade={"nodes": [{"id": "n1", "type": "x"}]})]
    check("what does not fit is refused", not any(x["ok"] for x in r), {"m": [x.get("error", {}).get("message") for x in r]})
    r = tool("set_clip_grade", clipId="@timeline", grade=None)
    check("removed by the AI", r["ok"] and tl_grade(api) is None and np.array_equal(grab(api), plain[0.52]), r)

    print("PASS" if not R.fails else "FAIL: " + ", ".join(R.fails), flush=True)
    return 0 if not R.fails else 1


if __name__ == "__main__":
    sys.exit(main())
