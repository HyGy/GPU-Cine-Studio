#!/usr/bin/env python3
"""Keyframes in a clip's grade (Colour tab), in the running app.

  ui      the diamonds of the palettes, Auto on / off, the keyframe lanes (click,
          drag, menu), [ and ], a window that moves, undo; what the palettes show
          follows the playhead; stills and pasted grades
  render  the export is the preview, frame by frame, with every kind of
          keyframe; a head trim keeps the keyframes on their pictures; split
  ai      set / list / remove_keyframes on the grade, refusals, get_timeline

Run through tests/render_equiv/run_app.sh (RE_TEST_SCRIPT). GKF_PART = one of them.
"""
import json
import os
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from clip_common import GcsApi, R, T, settle, snap, xdo  # noqa: E402
import test_app_nested as N  # noqa: E402
from test_app_push import find_js  # noqa: E402

check, wait_until, P, E, J = R.check, R.wait_until, R.P, R.E, json.dumps
CL = "editingWorkspaceLoader.item.colourLayout"
KF, INSP, MID, STORE = CL + ".gradeKeyframes", CL + ".nodeInspector", CL + ".curvesInspector", CL + ".staticStore"
FPS, START, OFF = 25, 7.0, 1.0          # clip c3: 7 s .. 10 s on the timeline, its media from 1 s


def ready(api):
    settle()
    wait_until(lambda: api.eval(f"{E}.previewSettled()") is True, 30, "preview")
    settle()


def seek(api, sec):
    api.exec(f"{E}.seek({round(sec * 1000)}); return true;")
    ready(api)


def grab(api):
    f = os.path.join(R.WORK, "gkf.rgba")
    i = json.loads(api.eval(f"{E}.grabCanvasFrame({J(f)})"))
    return np.fromfile(f, np.uint8).reshape(i["height"], i["width"], 4)[:, :, :3].astype(int)


def named(n):
    return find_js("o.objectName===" + J(n))


def inside(root, n):
    return ("(function(){function F(o){if(!o)return null; if(o.objectName===" + J(n) + ")return o; var c=o.children||[];"
            "for(var i=0;i<c.length;i++){var r=F(c[i]);if(r)return r} return null} return F(" + root + ")})()")


def point(api, js, fx=0.5, fy=0.5):
    return api.eval(f"(function(){{var i={js}; var p=i.mapToGlobal(i.width*{fx}, i.height*{fy}); return [Math.round(p.x),Math.round(p.y)]}})()")


def click(api, js, button=1, fx=0.5, fy=0.5):
    x, y = point(api, js, fx, fy)
    xdo("mousemove", "--sync", x, y)
    xdo("click", button)
    ready(api)


def drag_to(api, js, x2):
    x, y = point(api, js)
    xdo("mousemove", "--sync", x, y); xdo("mousedown", 1)
    for k in (0.3, 0.7, 1.0):
        xdo("mousemove", "--sync", round(x + (x2 - x) * k), y)
    xdo("mouseup", 1)
    ready(api)


def menu(api, item):
    m = f"{CL}.keyframePanel.resources"
    click(api, f"(function(){{var m={m}; for (var i=0;i<m.length;i++) if (m[i].objectName==='keyframeMenu') for (var k=0;k<m[i].count;k++) if (m[i].itemAt(k).objectName==={J(item)}) return m[i].itemAt(k)}})()")


def params(api, cid="c3", node=0):
    return api.eval(f"{P}.clipGrade({J(cid)})")["nodes"][node]["params"]


def kf(v):
    return [(round(k["t"], 3), round(k["v"], 4)) + ((("hold"),) if k.get("hold") else ()) for k in v["kf"]] if isinstance(v, dict) else v


def rail_x(api, track, media):
    r = named("keyframeRail_" + track)
    x0, x1 = point(api, r, 0)[0], point(api, r, 1)[0]
    return round(x0 + (media - OFF) / 3.0 * (x1 - x0))


def undo_count(api):
    return api.eval(f"{P}.undoCount")


def typed(api, insp, what, value):
    """A typed value of a palette, through the same calls the fields make."""
    api.exec(f"{insp}.commitParams({J({what: value})}, 'Set {what}'); return true;")
    ready(api)


def part_ui(api):
    g = {"id": "grade", "type": "grade", "enabled": True, "nodes": [{"id": "n1", "type": "corrector", "enabled": True, "label": "", "params": {}}]}
    api.exec(f"{P}.setClipGrade('c3', {J(g)}, 'setup'); {P}.selectOnly('c3'); root.currentWorkspace = 'Colour'; return true;")
    seek(api, 7.4)
    api.exec(f"{CL}.nodeEditor.select('n1'); {MID}.paletteKind = 'curves'; return true;"); ready(api)
    check("without keyframes a change is a plain number", (typed(api, INSP, "saturation", 0.5), params(api))[1] == {"saturation": 0.5}, {"p": params(api)})
    check("the lanes are closed at first, the header is there", api.eval(f"{CL}.keyframePanel.open") is False and api.eval(f"{CL}.keyframePanel.height") == 24, {})
    click(api, named("keyframesOpenButton"))
    check("the arrow opens them: one lane, Color", api.eval(f"{CL}.keyframePanel.open") is True
          and api.eval(f"{CL}.keyframePanel.tracks.map(function(t){{return t.name}})") == ["Color"], {})

    # --- diamond, then changes at other moments
    u = undo_count(api)
    click(api, inside(INSP, "paletteKeyButton"))
    check("the diamond keyframes what the node has, one undo step", kf(params(api)["saturation"]) == [(1.4, 0.5)] and undo_count(api) == u + 1,
          {"p": params(api), "label": api.eval(f"{P}.undoHistory.undoLabel")})
    seek(api, 9.4)
    typed(api, INSP, "saturation", 1.5)
    typed(api, INSP, "gain-r", 1.6)
    p = params(api)
    check("Auto: a change elsewhere makes a keyframe; a number that was neutral keeps that at the others",
          kf(p["saturation"]) == [(1.4, 0.5), (3.4, 1.5)] and kf(p["gain-r"]) == [(1.4, 1), (3.4, 1.6)], {"p": p})
    seek(api, 8.4)
    check("halfway the palette shows the value halfway", abs(api.eval(f"{INSP}.val('saturation', 1)") - 1.0) < 1e-6
          and abs(api.eval(f"{INSP}.val('gain-r', 1)") - 1.3) < 1e-6, {"s": api.eval(f"{INSP}.val('saturation', 1)")})
    mid = grab(api)
    api.exec(f"{P}.setClipGrade('c3', {J(dict(g, nodes=[dict(g['nodes'][0], params={'saturation': 1.0, 'gain-r': 1.3})]))}, 'plain'); return true;"); ready(api)
    check("and the picture is that of these values", np.array_equal(mid, grab(api)), {})
    T.steps(api, "undo", 1); ready(api)
    check("undo brings the keyframes back", np.array_equal(mid, grab(api)) and kf(params(api)["saturation"]) == [(1.4, 0.5), (3.4, 1.5)], {})

    # --- a drag of a control is one step and one keyframe, live
    u = undo_count(api)
    f = inside(INSP, "slider_contrast")
    x, y = point(api, f, 0.8)
    xdo("mousemove", "--sync", x, y); xdo("mousedown", 1)
    for d in (8, 20, 34):
        xdo("mousemove", "--sync", x + d, y)
    ready(api)
    live = grab(api)
    xdo("mouseup", 1); ready(api)
    c = params(api).get("contrast")
    check("a drag: a keyframe where the playhead is, one undo step, the picture as during the drag",
          isinstance(c, dict) and [k["t"] for k in c["kf"]] == [1.4, 2.4, 3.4] and c["kf"][0]["v"] == c["kf"][2]["v"] == 1 != c["kf"][1]["v"]
          and undo_count(api) == u + 1 and np.array_equal(live, grab(api)), {"contrast": c, "steps": undo_count(api) - u})

    # --- lanes
    check("three keyframes in the lane", api.eval(f"{KF}.keysOf('n1','color').length") == 3, {})
    snap("grade_keyframes.png")
    seek(api, 7.0)
    click(api, named("keyframe_color_1"))
    check("a click on a keyframe goes there", api.eval(f"{E}.position") == 8400, {"pos": api.eval(f"{E}.position")})
    xdo("key", "bracketright"); ready(api)
    a = api.eval(f"{E}.position")
    xdo("key", "bracketleft"); ready(api); xdo("key", "bracketleft"); ready(api)
    check("] and [ jump", [a, api.eval(f"{E}.position")] == [9400, 7400], {"a": a, "b": api.eval(f"{E}.position")})
    u = undo_count(api)
    drag_to(api, named("keyframe_color_1"), rail_x(api, "color", 3.0))
    t = kf(params(api)["contrast"])[1][0]
    check("a drag moves it on the frame grid", abs(t - 3.0) < 0.05 and abs(t * FPS - round(t * FPS)) < 1e-6 and undo_count(api) == u + 1, {"t": t})
    T.steps(api, "undo", 1); ready(api)
    click(api, named("keyframe_color_0"), button=3)
    menu(api, "keyframeMenuHold")
    p = params(api)
    check("static: the values stay until the next keyframe", kf(p["saturation"])[0] == (1.4, 0.5, "hold") and kf(p["gain-r"])[0] == (1.4, 1, "hold"), {"p": p})
    seek(api, 8.36)
    held = api.eval(f"{INSP}.val('saturation', 1)")
    seek(api, 8.4)
    check("... and jump there", held == 0.5, {"held": held})
    T.steps(api, "undo", 1); ready(api)

    # --- Auto off
    click(api, named("autoKeyframeButton"))
    seek(api, 8.8)
    typed(api, INSP, "saturation", 0.2)
    check("Auto off: the keyframe left of the playhead changes", api.eval(f"{KF}.auto") is False and kf(params(api)["saturation"]) == [(1.4, 0.5), (2.4, 0.2), (3.4, 1.5)]
          or kf(params(api)["saturation"]) == [(1.4, 0.2), (3.4, 1.5)], {"p": kf(params(api)["saturation"])})
    T.steps(api, "undo", 1); ready(api)
    click(api, named("autoKeyframeButton"))

    # --- a window that moves
    api.exec(f"{MID}.paletteKind = 'window'; {STORE}.addWindow('c3', 'n1', 'circle'); return true;"); ready(api)
    seek(api, 7.4)
    api.exec(f"{STORE}.setWindow('c3','n1',0,'pan',20); {STORE}.flush(); return true;"); ready(api)
    click(api, inside(MID, "paletteKeyButton"))
    seek(api, 9.4)
    # the change is staged; moving the playhead before the pause must not take it along
    api.exec(f"{STORE}.setWindow('c3','n1',0,'pan',80); {E}.seek(8400); return true;")
    ready(api)
    wait_until(lambda: api.eval(f"{STORE}.pending === null") is True, 10, "staged edit written")
    ready(api)
    w = params(api)["windows"][0]
    check("a window has a track of its own; the change belongs to the moment it was made", kf(w["pan"]) == [(1.4, 20), (3.4, 80)]
          and api.eval(f"{KF}.keysOf('n1','color').length") == 3, {"pan": w["pan"]})
    check("the palette and the overlay follow", abs(api.eval(f"{STORE}.windows('c3','n1')[0].pan") - 50) < 1e-6
          and abs(api.eval(f"{CL}.windowOverlay.wins[0].pan") - 50) < 1e-6, {"pan": api.eval(f"{STORE}.windows('c3','n1')[0].pan")})
    snap("grade_keyframes_window.png")
    api.exec(f"{STORE}.addWindow('c3','n1','linear'); {STORE}.selectWindow('c3','n1',0); {STORE}.deleteWindow('c3','n1'); return true;"); ready(api)
    ws = params(api)["windows"]
    check("deleting another window takes only its own keyframes", len(ws) == 1 and ws[0]["type"] == "linear" and ws[0]["pan"] == 50, {"w": ws})
    T.steps(api, "undo", 2); ready(api)

    # --- qualifier / key: a value never stored before
    api.exec(f"{MID}.paletteKind = 'key'; return true;"); ready(api)
    click(api, inside(MID, "paletteKeyButton"))
    seek(api, 9.0)
    api.exec(f"{STORE}.setKey('c3','n1','outOffset',0.3); {STORE}.setKey('c3','n1','outGain',0.4); {STORE}.flush(); return true;"); ready(api)
    k = params(api)["key"]
    check("Key palette", kf(k["outGain"]) == [(2.4, 1), (3.0, 0.4)] and kf(k["outOffset"]) == [(2.4, 0), (3.0, 0.3)], {"k": k})

    # --- the Gallery keeps the look, not the motion; a pasted grade keeps its place in the clip
    seek(api, 8.4)
    api.exec("Stills.take(%s.stillInfo()); return true;" % CL); ready(api)
    sg = api.eval("Stills.grade(Stills.stills[Stills.stills.length-1].id)")
    check("a still has the values of the moment, no keyframes", '"kf"' not in J(sg) and abs(sg["nodes"][0]["params"]["saturation"] - 1.0) < 1e-6
          and abs(sg["nodes"][0]["params"]["windows"][0]["pan"] - 50) < 1e-6, {"g": sg})
    api.exec(f"{CL}.gradeOps.copyGradeOf('c3'); {CL}.gradeOps.pasteGrade(['c1']); return true;"); ready(api)
    check("pasted onto other media: as far from the clip's start as before", kf(params(api, "c1")["saturation"]) == [(0.4, 0.5), (2.4, 1.5)], {"p": params(api, "c1")["saturation"]})
    api.exec(f"{CL}.gradeOps.pasteGrade(['c3']); return true;"); ready(api)
    check("onto the same media: where it was", kf(params(api)["saturation"]) == [(1.4, 0.5), (3.4, 1.5)], {})

    # --- off again
    click(api, named("keyframeRail_color"), button=3, fx=0.05)
    menu(api, "keyframeMenuDeleteAll")
    p = params(api)
    check("Delete All: plain numbers, those of the playhead", abs(p["saturation"] - 1.0) < 1e-6 and not isinstance(p["gain-r"], dict) and isinstance(p["windows"][0]["pan"], dict), {"p": p})


KEYED = {"id": "grade", "type": "grade", "enabled": True, "nodes": [
    {"id": "n1", "type": "corrector", "enabled": True, "label": "", "params": {
        "gain-master": {"kf": [{"t": 1.2, "v": 0.6}, {"t": 2.4, "v": 1.5}, {"t": 3.2, "v": 1.0}]},
        "lift-b": {"kf": [{"t": 1.0, "v": 0.0, "hold": True}, {"t": 2.0, "v": 0.2, "hold": True}, {"t": 3.0, "v": -0.1}]}}},
    {"id": "n2", "type": "corrector", "enabled": True, "label": "", "params": {
        "saturation": 0,
        "windows": [{"type": "circle", "name": "Circle 1", "on": True, "invert": False, "size": 40, "aspect": 50,
                     "pan": {"kf": [{"t": 1.0, "v": 10}, {"t": 4.0, "v": 90}]}, "tilt": 50, "rotate": 0, "opacity": 100, "soft1": 10}]}}]}


def part_render(api):
    api.exec(f"{P}.setClipGrade('c3', {J(KEYED)}, 'keyed'); return true;"); ready(api)
    cpu = not api.eval(f"{E}.glMode")
    frames = tuple(range(175, 250, 6)) + (199, 200, 224, 225, 249)      # both sides of the held steps (8.0 and 9.0 s)
    a = N.preview(api, frames, "kf")
    r, _ = N.render(api, api.eval(f"{P}.clipsArray()"), 10.0, "kf")
    N.same("render == preview on keyframed grades", a, r, limit=0)
    check("the picture changes over the clip", all(not np.array_equal(a[x], a[y]) for x, y in ((175, 199), (199, 200), (224, 225))), {})
    d = [int(np.abs(a[n].astype(int) - a[n + 1]).max()) if n + 1 in a else -1 for n in (199, 224)]
    check("a held value jumps on its keyframe's frame", all(x > 5 for x in d), {"step": d})

    # head trim by 0.4 s: every picture stays the same
    before = api.eval(f"{P}.clipsArray()")
    rows = [dict(c) for c in before]
    for c in rows:
        if c["clipId"] in ("c3", "c4"):
            c.update(startTime=7.4, durationSeconds=2.6, sourceOffset=1.4)
    N.put(api, rows)
    N.same("a head trim leaves the keyframes on their pictures", N.preview(api, [n for n in sorted(frames) if n >= 185], "trim"), a)
    N.put(api, before)

    # split
    api.exec(f"{P}.selectOnly('c3'); return true;")
    r2 = api.tool("split_clips", {"clipIds": ["c3"], "at_s": 8.52}, source="ai", client="claude")
    ready(api)
    parts = api.eval(f"{P}.clipsArray().filter(function(c){{return c.itemName==='pic_a.mp4' && c.hasVideo}}).length")
    N.same("a split changes no picture", N.preview(api, frames, "split"), a)
    check("split into two", parts == 2, {"parts": parts, "r": str(r2)[:200]})
    api.tool("undo", {}, source="ai", client="claude"); ready(api)
    # switched off and on, still played right after an in-place head trim without keyframes
    api.exec(f"{P}.setClipGrade('c3', null, 'none'); return true;"); ready(api)
    N.put(api, [dict(c, effects="") if c["clipId"] == "c3" else c for c in rows])
    N.put(api, [dict(c, effects=J([KEYED])) if c["clipId"] == "c3" else c for c in rows])
    N.same("keyframes added after a trim", N.preview(api, [n for n in sorted(frames) if n >= 185], "late"), a)
    check("mode", True, {"cpu": cpu})


def part_ai(api):
    def tool(name, **a):
        r = api.tool(name, a, source="ai", client="claude")
        ready(api)
        return r
    g = {"nodes": [{"id": "n1", "type": "corrector", "params": {"saturation": 1.2, "windows": [{"type": "circle", "on": True, "pan": 30}]}}]}
    tool("set_clip_grade", clipId="c3", grade=g)
    r = tool("list_keyframes", clipId="c3", effectId="grade")
    check("list_keyframes names the numbers of the grade", r["ok"] and [p["param"] for p in r["params"]] == ["n1/saturation", "n1/windows[0].pan"]
          and not any(p["animated"] for p in r["params"]), r)
    r = tool("set_keyframes", clipId="c3", effectId="grade", param="n1/windows[0].pan",
             keyframes=[{"time_s": 7.4, "value": 20}, {"offset_s": 2.0, "value": 80}])
    check("set_keyframes: timeline times and clip offsets, one undo step", r["ok"] and r["applied"] and r["undoLabel"].startswith("AI: ")
          and kf(params(api)["windows"][0]["pan"]) == [(1.4, 20), (3.0, 80)] and [k["time_s"] for k in r["keyframes"]] == [7.4, 9.0], r)
    r = tool("set_keyframes", clipId="c3", effectId="grade", param="n1/gain-master",
             keyframes=[{"time_s": 7.0, "value": 1, "hold": True}, {"time_s": 8.0, "value": 1.5}])
    check("a parameter not set before; hold", r["ok"] and kf(params(api)["gain-master"]) == [(1.0, 1, "hold"), (2.0, 1.5)] and r["keyframes"][0]["hold"] is True, r)
    t = tool("get_timeline", include=["effects", "keyframes"], time_format="seconds")
    row = t["grades"]["c3"]["nodes"][0][3] if t.get("grades") else None
    check("get_timeline shows them at timeline times", row and row["gain-master"] == {"keyframes": [[7.0, 1, "hold"], [8.0, 1.5]]}
          and row["windows"][0]["pan"] == {"keyframes": [[7.4, 20], [9.0, 80]]}, {"row": row, "err": t.get("error")})
    before = api.eval(f"{P}.clipGrade('c3')")
    bad = [tool("set_keyframes", clipId="c3", effectId="grade", param="n1/gain-master", keyframes=[{"time_s": 8.4, "value": 99}]),
           tool("set_keyframes", clipId="c3", effectId="grade", param="n9/saturation", keyframes=[{"time_s": 8.4, "value": 1}]),
           tool("set_keyframes", clipId="c3", effectId="grade", param="n1/nonsense", keyframes=[{"time_s": 8.4, "value": 1}]),
           tool("set_keyframes", clipId="c3", effectId="grade", param="n1/windows[3].pan", keyframes=[{"time_s": 8.4, "value": 1}]),
           tool("set_keyframes", clipId="c3", effectId="grade", param="n1/windows[0].on", keyframes=[{"time_s": 8.4, "value": 1}]),
           tool("set_keyframes", clipId="c3", effectId="grade", param="saturation", keyframes=[{"time_s": 8.4, "value": 1}]),
           tool("set_keyframes", clipId="c3", effectId="grade", param="n1/saturation", keyframes=[{"time_s": 2.0, "value": 1}]),
           tool("set_keyframes", clipId="c1", effectId="grade", param="n1/saturation", keyframes=[{"time_s": 1.0, "value": 1}]),
           tool("set_clip_grade", clipId="c3", grade={"nodes": [{"id": "n1", "type": "corrector", "params": {"saturation": {"kf": []}}}]}),
           tool("set_clip_grade", clipId="c3", grade={"nodes": [{"id": "n1", "type": "corrector", "params": {"saturation": {"kf": [{"t": 1, "v": 1}, {"t": 2, "v": 9}]}}}]})]
    check("refusals say why and change nothing", all(not b["ok"] for b in bad) and api.eval(f"{P}.clipGrade('c3')") == before,
          {"m": [b.get("error", {}).get("message", "OK?!")[:90] for b in bad]})
    r = tool("remove_keyframes", clipId="c3", effectId="grade", param="n1/gain-master", times=[{"time_s": 7.0}])
    check("remove_keyframes: one", r["ok"] and kf(params(api)["gain-master"]) == [(2.0, 1.5)], r)
    r = tool("remove_keyframes", clipId="c3", effectId="grade", param="n1/gain-master", all=True, staticValue=1.1)
    check("remove_keyframes: all", r["ok"] and params(api)["gain-master"] == 1.1, r)
    full = tool("get_clip", clipId="c3")
    c = full.get("clip", full)
    r = tool("set_clip_grade", clipId="c3", grade=c["grade"])
    check("a grade read with get_clip can be sent back as it is", r["ok"] and r["applied"] is False or kf(params(api)["windows"][0]["pan"]) == [(1.4, 20), (3.0, 80)], r)
    r = tool("save_still", time_s=8.2)
    sg = api.eval(f"Stills.grade({J(r['still']['id'])})")
    check("save_still keeps the values of its moment", abs(sg["nodes"][0]["params"]["windows"][0]["pan"] - 50) < 1e-6, {"g": sg})


def main():
    api = GcsApi(timeout=90)
    wait_until(lambda: api.eval(f"!!(editingWorkspaceLoader.item && {P})") is True, 60, "workspace")
    part = os.environ.get("GKF_PART", "ui")

    def edit(text):
        d = json.loads(text)
        for c in d["timelines"]["items"][0]["state"]["clips"]:
            if c["clipId"] in ("c3", "c4"):
                c.update(sourceOffset=OFF, durationSeconds=3.0, effects="")
        return json.dumps(d)
    path = T.load_fixture(api, "gkf_" + part, edit)[0]
    ready(api)
    {"ui": part_ui, "render": part_render, "ai": part_ai}[part](api)
    if part == "ai":        # saved and opened again: the same keyframes, the same picture
        api.exec(f"{P}.setClipGrade('c3', {J(KEYED)}, 'keyed'); return true;")
        seek(api, 8.4)
        g, a = api.eval(f"{P}.clipGrade('c3')"), grab(api)
        api.exec("root.saveProject(); return true;"); settle()
        wait_until(lambda: '\\"kf\\"' in open(path).read() or '"kf"' in open(path).read(), 10, "saved")
        api.exec(f"{P}.setClipGrade('c3', null, 'none'); return true;"); ready(api)
        check("without the grade the picture is another", not np.array_equal(a, grab(api)), {})
        api.exec(f"root.loadProject({J(path)}); return true;")
        wait_until(lambda: api.eval(f"!!({P} && !loadingDialog.visible && {P}.clipsModel.count === 4 && {P}.clipGrade('c3'))") is True, 60, "opened again")
        seek(api, 8.4)
        check("saved and opened again: the same keyframes and picture", api.eval(f"{P}.clipGrade('c3')") == g and np.array_equal(a, grab(api)), {})
    print("PASS" if not R.fails else "FAIL: " + ", ".join(R.fails), flush=True)
    return 0 if not R.fails else 1


if __name__ == "__main__":
    sys.exit(main())
