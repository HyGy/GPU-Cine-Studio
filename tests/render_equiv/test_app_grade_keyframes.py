#!/usr/bin/env python3
"""Keyframes in a clip's grade (Colour tab), in the running app.

  ui      the palette bar, the keyframe editor (Master, tracks, Auto-Keyframe, box,
          drag, menus, zoom, wide), [ and ], a window that moves, undo; what the palettes show
          follows the playhead; stills and pasted grades
  panel   the switches of the tracks, zoom, wide, windows, Key, All / Color, stills, paste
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


def menu(api, item, which="keyframeRailMenu"):
    m = f"{CL}.keyframePanel.resources"
    click(api, f"(function(){{var m={m}; for (var i=0;i<m.length;i++) if (m[i].objectName==={J(which)}) for (var k=0;k<m[i].count;k++) if (m[i].itemAt(k).objectName==={J(item)}) return m[i].itemAt(k)}})()")


def ruler(api, media):
    """A click in the ruler: the playhead goes there."""
    y = point(api, named("keyframeRuler"))[1]
    xdo("mousemove", "--sync", rail_x(api, "master", media), y)
    xdo("click", 1)
    ready(api)


def params(api, cid="c3", node=0):
    return api.eval(f"{P}.clipGrade({J(cid)})")["nodes"][node]["params"]


def kf(v):
    return [(round(k["t"], 3), round(k["v"], 4)) + ((("hold"),) if k.get("hold") else ()) for k in v["kf"]] if isinstance(v, dict) else v


def rail_x(api, track, media):
    r = named("keyframeRail_" + track)
    x0, x1 = point(api, r, 0)[0], point(api, r, 1)[0]
    return round(x0 + 8 + (media - OFF) / 3.0 * (x1 - x0 - 16))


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
    api.exec(f"{CL}.nodeEditor.select('n1'); {CL}.showMiddle('curves'); return true;"); ready(api)

    # --- the palette bar: one strip, a part per panel, the icons switch the panel under them
    BAR, KP = CL + ".paletteBar", CL + ".keyframePanel"
    geo = lambda n: api.eval(f"(function(){{var i={n}; var p=i.mapToGlobal(0,0); return [Math.round(p.x),Math.round(p.x+i.width),Math.round(p.y),Math.round(p.y+i.height)]}})()")  # noqa: E731
    bar, parts = geo(BAR), [geo(named("paletteBar" + n)) for n in ("Left", "Middle", "Right")]
    panels = [geo(INSP), geo(MID), geo(CL + ".scopePanel")]
    check("the bar runs over the three panels, each part as wide as its panel", bar[0] == panels[0][0] and bar[1] == panels[2][1] and all(bar[3] <= p[2] + 1 for p in panels)
          and all(abs(a[0] - p[0]) <= 1 for a, p in zip(parts, panels)) and parts[0][1] == parts[1][0] and parts[1][1] == parts[2][0], {"bar": bar, "parts": parts, "panels": panels})
    check("the scopes are there at first", api.eval(f"{CL}.scopePanel.visible") is True and api.eval(KP + ".visible") is False, {})
    snap("palette_bar.png")
    click(api, inside(BAR, "paletteTab_keyframes"))
    check("the diamonds: the keyframe editor in the place of the scopes, which rest", api.eval(f"{CL}.scopePanel.visible") is False and api.eval(KP + ".visible") is True
          and api.eval("Scopes.active") is False and geo(KP) == panels[2], {"kp": geo(KP)})
    rows = lambda: api.eval(f"{KP}.rows.map(function(r){{return r.name}})")  # noqa: E731
    check("Master and a track per node", rows() == ["Master", "Corrector 1"], {"rows": rows()})
    click(api, named("keyframeOpen_n1"))
    check("the arrow opens the node's tracks", rows() == ["Master", "Corrector 1", "Color Corrector", "Qualifier", "Key"], {"rows": rows()})
    check("the timecode of the timeline", api.eval(f"{named('keyframeTimecode')}.text") == "00:00:07:10", {"tc": api.eval(f"{named('keyframeTimecode')}.text")})

    # --- without Auto and keyframes a change is a plain number; Auto makes keyframes
    typed(api, INSP, "saturation", 0.5)
    check("without keyframes a change is a plain number", params(api) == {"saturation": 0.5}, {"p": params(api)})
    ruler(api, 1.0)
    check("the ruler moves the playhead", api.eval(f"{E}.position") == 7000, {"pos": api.eval(f"{E}.position")})
    click(api, named("keyframeAuto_n1_color"))
    check("Auto-Keyframe belongs to the track", api.eval(f"[{KF}.isAuto('n1','color'), {KF}.isAuto('n1','key'), {KF}.isAuto('n1','')]") == [True, False, False], {})
    seek(api, 7.4)
    u = undo_count(api)
    typed(api, INSP, "saturation", 0.6)
    check("Auto: the first change makes a dynamic keyframe; up to there the static one of the first frame holds the look",
          kf(params(api)["saturation"]) == [(1.0, 0.5, "hold"), (1.4, 0.6)] and undo_count(api) == u + 1, {"p": params(api)})
    T.steps(api, "undo", 1); ready(api)
    seek(api, 7.0)
    typed(api, INSP, "saturation", 0.7)
    check("on the first frame it is that keyframe itself", kf(params(api)["saturation"]) == [(1.0, 0.7)], {"p": params(api)})
    T.steps(api, "undo", 1); ready(api)

    # --- by hand: right click in the track
    seek(api, 7.4)
    u = undo_count(api)
    click(api, named("keyframeRail_n1_color"), button=3, fx=0.6)
    menu(api, "keyframeMenuDynamic")
    check("Add Dynamic Keyframe: at the playhead, one undo step", kf(params(api)["saturation"]) == [(1.0, 0.5, "hold"), (1.4, 0.5)] and undo_count(api) == u + 1,
          {"p": params(api), "label": api.eval(f"{P}.undoHistory.undoLabel")})
    seek(api, 9.4)
    typed(api, INSP, "saturation", 1.5)
    typed(api, INSP, "gain-r", 1.6)
    p = params(api)
    check("Auto: a change elsewhere makes a keyframe; a number that was neutral keeps that at the others",
          kf(p["saturation"]) == [(1.0, 0.5, "hold"), (1.4, 0.5), (3.4, 1.5)] and kf(p["gain-r"]) == [(1.0, 1, "hold"), (1.4, 1), (3.4, 1.6)], {"p": p})
    seek(api, 8.4)
    check("halfway the palette shows the value halfway", abs(api.eval(f"{INSP}.val('saturation', 1)") - 1.0) < 1e-6
          and abs(api.eval(f"{INSP}.val('gain-r', 1)") - 1.3) < 1e-6, {"s": api.eval(f"{INSP}.val('saturation', 1)")})
    mid = grab(api)
    api.exec(f"{P}.setClipGrade('c3', {J(dict(g, nodes=[dict(g['nodes'][0], params={'saturation': 1.0, 'gain-r': 1.3})]))}, 'plain'); return true;"); ready(api)
    check("and the picture is that of these values", np.array_equal(mid, grab(api)), {})
    T.steps(api, "undo", 1); ready(api)
    check("undo brings the keyframes back", np.array_equal(mid, grab(api)) and kf(params(api)["saturation"])[1:] == [(1.4, 0.5), (3.4, 1.5)], {})
    check("the node has the keyframe badge, the bar its dots", api.eval(f"{named('nodeKeyframesIcon_n1')}.visible") is True
          and api.eval(f"[{BAR}.dots.primaries, {BAR}.dots.curves, {BAR}.dots.keyframes]") == [True, False, True], {"d": api.eval(f"{BAR}.dots")})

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
          isinstance(c, dict) and [k["t"] for k in c["kf"]] == [1.0, 1.4, 2.4, 3.4] and c["kf"][1]["v"] == c["kf"][3]["v"] == 1 != c["kf"][2]["v"]
          and undo_count(api) == u + 1 and np.array_equal(live, grab(api)), {"contrast": c, "steps": undo_count(api) - u})

    # --- the tracks: select, drag, box, static, [ and ]
    n = [api.eval(f"{KF}.keysOf({J(a)},{J(b)}).length") for a, b in (("", ""), ("n1", ""), ("n1", "color"), ("n1", "key"))]
    check("the keyframes are in the track, in the node's and in the Master", n == [4, 4, 4, 0], {"n": n})
    snap("grade_keyframes.png")
    seek(api, 7.0)
    click(api, named("keyframe_n1_color_2"))
    picked = lambda: api.eval(f"{KP}.picked.map(function(k){{return [k.node,k.track,Math.round(k.t*1000)]}})")  # noqa: E731
    check("a click selects a keyframe, the playhead stays", picked() == [["n1", "color", 2400]] and api.eval(f"{E}.position") == 7000, {"p": picked()})
    for _ in range(2):
        xdo("key", "bracketright"); ready(api)
    a = api.eval(f"{E}.position")
    xdo("key", "bracketleft"); ready(api)
    check("] and [ jump", [a, api.eval(f"{E}.position")] == [8400, 7400], {"a": a, "b": api.eval(f"{E}.position")})
    u = undo_count(api)
    drag_to(api, named("keyframe_n1_color_2"), rail_x(api, "n1_color", 3.0))
    t = kf(params(api)["contrast"])[2][0]
    check("a drag moves it on the frame grid; it stays selected", abs(t - 3.0) < 0.05 and abs(t * FPS - round(t * FPS)) < 1e-6 and undo_count(api) == u + 1
          and picked() == [["n1", "color", round(t * 1000)]], {"t": t, "p": picked()})
    T.steps(api, "undo", 1); ready(api)
    # a box from the empty space under the last track up to the Color Corrector, around the last two keyframes
    y1, y0 = point(api, named("keyframeRail_n1_key"))[1], point(api, named("keyframeRail_n1_color"), 0.5, 0.2)[1]
    xdo("mousemove", "--sync", rail_x(api, "n1_color", 2.0), y1); xdo("mousedown", 1)
    for x in (2.6, 3.7):
        xdo("mousemove", "--sync", rail_x(api, "n1_color", x), y0)
    xdo("mouseup", 1); ready(api)
    check("a box selects several", picked() == [["n1", "color", 2400], ["n1", "color", 3400]], {"p": picked()})
    drag_to(api, named("keyframe_n1_color_3"), rail_x(api, "n1_color", 3.2))
    t = [k[0] for k in kf(params(api)["saturation"])]
    c = [k[0] for k in kf(params(api)["contrast"])]
    check("they move together", c[:2] == [1.0, 1.4] and abs(c[2] - 2.2) < 0.05 and abs(c[3] - c[2] - 1.0) < 1e-6 and t[-1] == c[3], {"contrast": c, "saturation": t})
    T.steps(api, "undo", 1); ready(api)
    click(api, named("keyframe_n1_color_1"), button=3)
    menu(api, "keyframeMenuToStatic", "keyframeMenu")
    p = params(api)
    check("static: the values stay until the next keyframe", kf(p["saturation"])[1] == (1.4, 0.5, "hold") and kf(p["gain-r"])[1] == (1.4, 1, "hold"), {"p": p})
    seek(api, 9.36)
    held = api.eval(f"{INSP}.val('saturation', 1)")
    seek(api, 9.4)
    check("... and jump there", held == 0.5 and api.eval(f"{INSP}.val('saturation', 1)") == 1.5, {"held": held})
    T.steps(api, "undo", 1); ready(api)
    click(api, named("keyframe_n1_1"), button=3)
    menu(api, "keyframeMenuDelete", "keyframeMenu")
    check("a keyframe of the node's track stands for those under it", [k[0] for k in kf(params(api)["contrast"])] == [1.0, 2.4, 3.4], {"p": params(api)})
    T.steps(api, "undo", 1); ready(api)

    # --- Auto off
    click(api, named("keyframeAuto_n1_color"))
    seek(api, 8.0)
    typed(api, INSP, "saturation", 0.2)
    check("Auto off: the keyframe left of the playhead changes", kf(params(api)["saturation"]) == [(1.0, 0.5, "hold"), (1.4, 0.2), (3.4, 1.5)], {"p": kf(params(api)["saturation"])})
    T.steps(api, "undo", 1); ready(api)



def part_panel(api):
    """The rest of the editor, on a grade that has keyframes already."""
    ks = lambda a, b, c: {"kf": [{"t": 1.0, "v": a, "hold": True}, {"t": 1.4, "v": b}, {"t": 3.4, "v": c}]}  # noqa: E731
    g = {"id": "grade", "type": "grade", "enabled": True, "nodes": [{"id": "n1", "type": "corrector", "enabled": True, "label": "",
         "params": {"saturation": ks(0.5, 0.5, 1.5), "gain-r": ks(1, 1, 1.6),
                    "contrast": {"kf": [{"t": 1.0, "v": 1, "hold": True}, {"t": 1.4, "v": 1}, {"t": 2.4, "v": 1.5}, {"t": 3.4, "v": 1}]}}}]}
    api.exec(f"{P}.setClipGrade('c3', {J(g)}, 'setup'); {P}.selectOnly('c3'); root.currentWorkspace = 'Colour'; return true;")
    seek(api, 7.4)
    api.exec(f"{CL}.nodeEditor.select('n1'); {CL}.showMiddle('curves'); return true;"); ready(api)
    BAR, KP = CL + ".paletteBar", CL + ".keyframePanel"
    geo = lambda n: api.eval(f"(function(){{var i={n}; var p=i.mapToGlobal(0,0); return [Math.round(p.x),Math.round(p.x+i.width),Math.round(p.y),Math.round(p.y+i.height)]}})()")  # noqa: E731
    panels = [geo(INSP), geo(MID), geo(CL + ".scopePanel")]
    click(api, inside(BAR, "paletteTab_keyframes"))
    click(api, named("keyframeOpen_n1"))

    # --- the header's switches, zoom, wide
    click(api, named("keyframeEnable_n1"))
    off = api.eval(f"{P}.clipGrade('c3')")["nodes"][0]["enabled"]
    click(api, named("keyframeEnable_n1"))
    click(api, named("keyframeLock_n1"))
    lock = api.eval(f"{P}.clipGrade('c3')")["nodes"][0].get("locked")
    before = J(params(api))
    drag_to(api, named("keyframe_n1_color_2"), rail_x(api, "n1_color", 3.0))
    same = J(params(api)) == before
    click(api, named("keyframeLock_n1"))
    check("the dot turns the node off, the lock keeps it as it is", off is False and lock is True and same
          and not api.eval(f"{P}.clipGrade('c3')")["nodes"][0].get("locked"), {"off": off, "lock": lock, "same": same})
    click(api, named("keyframeRail_master"), button=3, fx=0.6)
    menu(api, "keyframeMenuMaxZoom")
    z = api.eval(f"{KP}.viewSpan")
    seek(api, 9.8)
    v = api.eval(f"[{KP}.offset, {KP}.viewSpan]")
    check("Maximum Zoom: a few frames, the playhead stays in sight", z < 0.6 and v[0] <= 2.8 <= v[0] + v[1], {"z": z, "v": v})
    snap("grade_keyframes_zoom.png")
    click(api, named("keyframeRail_master"), button=3, fx=0.6)
    menu(api, "keyframeMenuResetZoom")
    click(api, named("keyframeWideButton"))
    w = geo(KP)
    check("wide: two panels, two parts of the bar, all icons still there", api.eval(f"{MID}.visible") is False and w[1] - w[0] > (panels[2][1] - panels[2][0]) * 1.4
          and api.eval(f"{named('paletteBarMiddle')}.visible") is False and api.eval(f"!!{inside(BAR + '.children[1]', 'paletteTab_window')}") is True, {"w": w})
    snap("grade_keyframes_wide.png")
    click(api, inside(BAR, "paletteTab_key"))
    check("a middle palette in the place of Primaries", api.eval(f"[{INSP}.visible, {MID}.visible, {MID}.paletteKind]") == [False, True, "key"], {})
    click(api, named("keyframeWideButton"))
    check("narrow again: three panels", api.eval(f"[{INSP}.visible, {MID}.visible]") == [True, True] and abs(geo(KP)[0] - panels[2][0]) <= 2, {"kp": geo(KP), "was": panels[2]})

    # --- a window that moves
    api.exec(f"{CL}.showMiddle('window'); {STORE}.addWindow('c3', 'n1', 'circle'); return true;"); ready(api)
    seek(api, 7.0)
    api.exec(f"{STORE}.setWindow('c3','n1',0,'pan',20); {STORE}.flush(); return true;"); ready(api)
    click(api, named("keyframeRail_n1_window:0"), button=3, fx=0.6)
    menu(api, "keyframeMenuDynamic")
    click(api, named("keyframeAuto_n1_window:0"))
    seek(api, 9.0)
    # the change is staged; moving the playhead before the pause must not take it along
    api.exec(f"{STORE}.setWindow('c3','n1',0,'pan',80); {E}.seek(8000); return true;")
    ready(api)
    wait_until(lambda: api.eval(f"{STORE}.pending === null") is True, 10, "staged edit written")
    ready(api)
    w = params(api)["windows"][0]
    check("a window has a track of its own; the change belongs to the moment it was made", kf(w["pan"]) == [(1.0, 20), (3.0, 80)]
          and api.eval(f"{KF}.keysOf('n1','color').length") == 4, {"pan": w["pan"]})
    check("the palette and the overlay follow", abs(api.eval(f"{STORE}.windows('c3','n1')[0].pan") - 50) < 1e-6
          and abs(api.eval(f"{CL}.windowOverlay.wins[0].pan") - 50) < 1e-6, {"pan": api.eval(f"{STORE}.windows('c3','n1')[0].pan")})
    snap("grade_keyframes_window.png")
    api.exec(f"{STORE}.addWindow('c3','n1','linear'); {STORE}.selectWindow('c3','n1',0); {STORE}.deleteWindow('c3','n1'); return true;"); ready(api)
    ws = params(api)["windows"]
    check("deleting another window takes only its own keyframes", len(ws) == 1 and ws[0]["type"] == "linear" and ws[0]["pan"] == 50, {"w": ws})
    T.steps(api, "undo", 2); ready(api)

    # --- Key: a value never stored before
    seek(api, 8.4)
    click(api, named("keyframeRail_n1_key"), button=3, fx=0.6)
    menu(api, "keyframeMenuDynamic")
    click(api, named("keyframeAuto_n1_key"))
    seek(api, 9.0)
    api.exec(f"{STORE}.setKey('c3','n1','outOffset',0.3); {STORE}.setKey('c3','n1','outGain',0.4); {STORE}.flush(); return true;"); ready(api)
    k = params(api)["key"]
    check("Key palette", kf(k["outGain"]) == [(1.0, 1, "hold"), (2.4, 1), (3.0, 0.4)] and kf(k["outOffset"]) == [(1.0, 0, "hold"), (2.4, 0), (3.0, 0.3)], {"k": k})

    # --- All / Color: what Ctrl+[ and the Master mean
    api.exec(f"{CL}.gradeOps.addNode('corrector', 'n1'); return true;"); ready(api)
    n2 = api.eval(f"{P}.clipGrade('c3')")["nodes"][1]["id"]
    seek(api, 9.6)
    at = lambda i: any(abs(k["t"] - 3.6) < 0.01 for k in api.eval(f"{KF}.keysOf({J(i)}, 'color')"))  # noqa: E731
    api.exec(f"{KP}.setMode('color'); {CL}.nodeEditor.select('n1'); {KP}.addHere(false); return true;"); ready(api)
    one = [at("n1"), at(n2)]
    T.steps(api, "undo", 1); ready(api)
    api.exec(f"{KP}.setMode('all'); {KP}.addHere(true); return true;"); ready(api)
    check("Color: only the selected node; All: every node", one == [True, False] and [at("n1"), at(n2)] == [True, True], {"one": one, "all": [at("n1"), at(n2)]})
    u = undo_count(api)
    api.exec(f"{KP}.removeHere(); return true;"); ready(api)
    check("the keyframe at the playhead goes from every node in one step", [at("n1"), at(n2)] == [False, False] and undo_count(api) == u + 1, {})
    T.steps(api, "undo", 3); ready(api)

    # --- the Gallery keeps the look, not the motion; a pasted grade keeps its place in the clip
    seek(api, 8.0)
    pal = api.eval(f"{INSP}.val('saturation', 1)")
    api.exec("Stills.take(%s.stillInfo()); return true;" % CL); ready(api)
    sg = api.eval("Stills.grade(Stills.stills[Stills.stills.length-1].id)")
    check("a still has the values of the moment, no keyframes", '"kf"' not in J(sg) and abs(sg["nodes"][0]["params"]["saturation"] - pal) < 1e-6
          and abs(sg["nodes"][0]["params"]["windows"][0]["pan"] - 50) < 1e-6, {"g": sg})
    api.exec(f"{CL}.gradeOps.copyGradeOf('c3'); {CL}.gradeOps.pasteGrade(['c1']); return true;"); ready(api)
    check("pasted onto other media: as far from the clip's start as before", kf(params(api, "c1")["saturation"]) == [(0.0, 0.5, "hold"), (0.4, 0.5), (2.4, 1.5)], {"p": params(api, "c1")["saturation"]})
    api.exec(f"{CL}.gradeOps.pasteGrade(['c3']); return true;"); ready(api)
    check("onto the same media: where it was", kf(params(api)["saturation"]) == [(1.0, 0.5, "hold"), (1.4, 0.5), (3.4, 1.5)], {})

    # --- off again
    seek(api, 8.4)
    click(api, named("keyframeRail_n1_color"), button=3, fx=0.6)
    menu(api, "keyframeMenuDeleteAll")
    p = params(api)
    check("Delete All: plain numbers, those of the playhead", abs(p["saturation"] - 1.0) < 1e-6 and not isinstance(p["gain-r"], dict) and isinstance(p["windows"][0]["pan"], dict), {"p": p})
    click(api, inside(BAR, "paletteTab_scopes"))
    check("back to the scopes; the choice is remembered", api.eval(f"{CL}.scopePanel.visible") is True and str(api.eval('Backend.getSetting("colour/rightPalette", "")')) == "scopes", {})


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
    {"ui": part_ui, "panel": part_panel, "render": part_render, "ai": part_ai}[part](api)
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
