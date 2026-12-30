#!/usr/bin/env python3
"""The picture effects a clip's list (Effects tab) and a colour node can both have, in the running app.

  - each one changes the picture, and is the same in both places
  - a slider that is being moved shows what the stored value shows
  - the export is the preview: all at once, with keyframes, a trimmed clip, a window
  - the palette: add, values, order, on / off, remove, undo, the node's icon, keyframe tracks
  - AI: list_effect_types, set_clip_grade, set_keyframes, refusals

Run through tests/render_equiv/run_app.sh (RE_TEST_SCRIPT).
"""
import json
import os
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from clip_common import GcsApi, R, T, snap, xdo  # noqa: E402
from test_app_grade_keyframes import CL, MID, OFF, STORE, click, grab, inside, ready, seek, undo_count  # noqa: E402
import test_app_nested as N  # noqa: E402

wait_until, P, E, J = R.wait_until, R.P, R.E, json.dumps
FRAMES = (176, 190, 205, 220, 240)
FX = {"blur": {"strength": 30, "direction": 20}, "mosaic": {"size": 25}, "sharpen": {"amount": 80, "radius": 30, "threshold": 5},
      "glow": {"amount": 90, "threshold": 40, "radius": 50}, "vignette": {"amount": 80, "size": 50, "softness": 40},
      "grain": {"amount": 80, "size": 30, "colour": 60}, "crop": {"left": 30, "right": 5, "top": 0, "bottom": 20, "softness": 15},
      "flip": {"horizontal": True, "vertical": False}, "rotate": {"angle": 20, "fill": False}}
WINDOW = {"type": "circle", "on": True, "size": 60, "aspect": 50, "pan": 50, "tilt": 50, "rotate": 0, "opacity": 100, "soft1": 10}


def check(tag, ok, info=None):
    R.check(tag, ok, info if isinstance(info, dict) else {"got": info})


def fx(t, on=True, **params):
    return {"type": t, "enabled": on, "params": params}


def pic(a):
    """rows, columns, RGB; signed"""
    h = round((a.size / 4 * R.H / R.W) ** 0.5)
    return a.reshape(h, -1, 4)[:, :, :3].astype(int)


def listed(*effects):
    return [dict(e, id=f"e{i}") for i, e in enumerate(effects)]


def node(*effects, **params):
    return [{"type": "grade", "id": "g", "enabled": True,
             "nodes": [{"id": "n1", "type": "corrector", "enabled": True, "params": dict(params, fx=list(effects))}]}]


def main():
    api = GcsApi(timeout=90)
    wait_until(lambda: api.eval(f"!!(editingWorkspaceLoader.item && {P})") is True, 60, "workspace")

    def edit(text):
        d = json.loads(text)
        for c in d["timelines"]["items"][0]["state"]["clips"]:
            if c["clipId"] in ("c3", "c4"):
                c.update(sourceOffset=OFF, durationSeconds=3.0, effects="")
        return json.dumps(d)
    T.load_fixture(api, "node_effects", edit)
    ready(api)
    clip = [c for c in api.eval(f"{P}.clipsArray()") if c["clipId"] == "c3"]
    put = lambda effects: N.put(api, [dict(clip[0], effects=J(effects))])  # noqa: E731

    # ---- the two places
    put([])
    plain = N.preview(api, FRAMES[:2], "plain")
    for t, v in FX.items():
        put(listed(fx(t, **v)))
        a = N.preview(api, FRAMES[:2], "a")
        put(node(fx(t, **v)))
        b = N.preview(api, FRAMES[:2], "b")
        moved = {f: round(float(np.abs(a[f].astype(int) - plain[f]).mean()), 2) for f in a}
        check(f"{t}: it does something", min(moved.values()) > 0.2, moved)
        N.same(f"{t}: the list and a node make the same picture", a, b)
        name = next(iter(v))
        put(listed(fx(t, **dict(v, **{name: False if v[name] is True else 10}))))
        api.exec(f"{E}.setClipEffectParam('c3', 'e0', {J(name)}, {J(v[name])}); return true;")
        N.same(f"{t}: a slider being moved", N.preview(api, FRAMES[:2], "c"), a)
    put(listed(fx("grain", **FX["grain"])))
    g = N.preview(api, FRAMES[:2], "g")
    check("the grain is another one on every frame", not np.array_equal(g[176].astype(int) - plain[176], g[190].astype(int) - plain[190]), {})
    # ---- the picture's shape
    put(listed(fx("flip", horizontal=True, vertical=True)))
    a = N.preview(api, FRAMES[:2], "a")
    check("flipped both ways", all(float(np.abs(pic(a[f])[::-1, ::-1] - pic(plain[f])).mean()) < 1.0 for f in a), {f: round(float(np.abs(pic(a[f])[::-1, ::-1] - pic(plain[f])).mean()), 2) for f in a})
    put(listed(fx("rotate", angle=180, fill=False)))
    N.same("turned by 180 degrees: the same", N.preview(api, FRAMES[:2], "b"), a)
    grade = {"type": "grade", "id": "g", "enabled": True, "nodes": [{"id": "n1", "type": "corrector", "enabled": True,
             "params": {"gain-master": 0, "windows": [dict(WINDOW, pan=25, tilt=70, size=30)]}}]}
    put([grade])
    a = N.preview(api, FRAMES[:2], "a")
    put([dict(fx("flip", horizontal=True, vertical=False), id="e0"), grade])
    b = N.preview(api, FRAMES[:2], "b")
    check("a Flip in the list comes after the grade: its window stays on its thing", all(float(np.abs(pic(b[f])[:, ::-1] - pic(a[f])).mean()) < 1.0 for f in a),
          {f: round(float(np.abs(pic(b[f])[:, ::-1] - pic(a[f])).mean()), 2) for f in a})

    put(listed(fx("blur", False, strength=50)))
    N.same("switched off: nothing", N.preview(api, FRAMES[:2], "off"), plain)

    # ---- the export
    kf = lambda a, b: {"kf": [{"t": OFF + 0.2, "v": a}, {"t": OFF + 2.6, "v": b}]}  # noqa: E731
    every = [fx(t, **v) for t, v in FX.items()]
    moving = [fx("blur", strength=kf(0, 60), direction=0), fx("vignette", amount=kf(-60, 90), size=60, softness=50), fx("grain", amount=kf(10, 90), size=20, colour=0),
              fx("rotate", angle=kf(-10, 25), fill=True), fx("crop", left=kf(0, 30), softness=20)]
    for i, (name, effects) in enumerate((("all in the list", listed(*every)), ("all on a node, in a window", node(*every, windows=[WINDOW], saturation=1.4)),
                                         ("keyframes in the list", listed(*moving)), ("keyframes on a node", node(*moving, windows=[dict(WINDOW, pan=kf(20, 80))])))):
        put(effects)
        a = N.preview(api, FRAMES, "p")
        if i >= 2:
            d = [round(float(np.abs(a[f].astype(int) - a[FRAMES[0]]).mean()), 2) for f in FRAMES]
            check(f"{name}: the picture changes", min(d[1:]) > 0.5, d)
        r, _ = N.render(api, [dict(clip[0], effects=J(effects))], 10.0, f"fx{i}")
        N.same(f"render == preview: {name}", a, r)

    # ---- the Effects tab's names
    api.exec(f"{E}.setClips({P}.clipsArray()); {P}.selectOnly('c3'); {P}.setClipEffects('c3', {J(listed(fx('grain', **FX['grain'])))}); return true;"); ready(api)
    found = {i["type"]: i for i in api.tool("list_effect_types")["effectTypes"]}
    check("the AI's list of effects knows them, with their ranges", all(t in found and set(found[t]["paramInfo"]) == set(FX[t]) for t in FX), sorted(found))

    # ---- the palette
    api.exec(f"{P}.setClipEffects('c3', []); {P}.setClipGrade('c3', {J(node()[0])}, 'setup'); root.currentWorkspace = 'Colour'; return true;")
    seek(api, 8.0)
    api.exec(f"{CL}.nodeEditor.select('n1'); return true;"); ready(api)
    base = grab(api)
    click(api, inside(CL + ".paletteBar", "paletteTab_fx"))
    check("the palette", api.eval(inside(MID, "effectsPanel") + ".visible") is True and api.eval(inside(MID, "paletteTitle") + ".text") == "Effects", {})
    stored = lambda: api.eval(f"{P}.clipGrade('c3').nodes[0].params.fx") or []  # noqa: E731
    kinds = lambda: [e["type"] for e in stored()]  # noqa: E731
    icon = lambda: api.eval(inside(CL + ".nodeEditor", "nodeFxIcon_n1") + ".visible")  # noqa: E731
    check("a node without effects has no icon", icon() is False, {})
    u = undo_count(api)
    click(api, inside(MID, "fxAdd"))
    snap("fx_menu.png")
    api.exec(f"{STORE}.addEffect('c3', 'n1', 'blur'); return true;"); ready(api)
    api.exec(f"{STORE}.addEffect('c3', 'n1', 'vignette'); return true;"); ready(api)
    check("added: a step each, with its values, the last one is chosen", undo_count(api) == u + 2 and kinds() == ["blur", "vignette"] and icon() is True
          and stored()[0] == {"type": "blur", "enabled": True, "params": {"strength": 10, "direction": 0}} and api.eval(f"{STORE}.selectedEffect('c3','n1')") == 1, stored())
    xdo("key", "Escape"); ready(api)
    click(api, inside(MID, "fxRow_0"), fx=0.4)
    check("a click on a row: its sliders", api.eval(inside(MID, "effectsPanel") + ".curType") == "blur" and api.eval(inside(MID, "fx_strength") + ".value") == 10, {})
    s = inside(MID, "fx_strength")
    y = lambda js, end: api.eval(f"(function(){{var i={js}; return i.mapToGlobal(0, {end} ? i.height : 0).y}})()")  # noqa: E731
    second = inside(MID, "fx_direction")
    check("both sliders are on the screen, under the list", y(s, 0) >= y(inside(MID, "fxRow_1"), 1) and y(second, 1) <= y(inside(MID, "effectsPanel"), 1),
          [y(s, 0), y(second, 1), y(inside(MID, "effectsPanel"), 1)])
    api.exec(f"var s = {s}; s.gestureStarted(); s.moved(30); s.moved(70); return true;"); ready(api)
    live = grab(api)
    api.exec(f"var s = {s}; s.gestureFinished(); return true;"); ready(api)
    check("a drag: seen at once, one step, the same when it is stored", not np.array_equal(live, base) and np.array_equal(live, grab(api))
          and undo_count(api) == u + 3 and stored()[0]["params"]["strength"] == 70, stored())
    snap("fx_palette.png")
    click(api, inside(MID, "fxDown_0"))
    check("moved down, and still chosen", kinds() == ["vignette", "blur"] and api.eval(f"{STORE}.selectedEffect('c3','n1')") == 1, stored())
    click(api, inside(MID, "fxOn_1"))
    check("switched off", stored()[1]["enabled"] is False, stored())
    click(api, inside(MID, "fxOn_1"))
    # keyframes: each effect is a track of its own
    api.exec(f"{CL}.gradeKeyframes.setAuto('n1', 'fx:1', true); var s = {s}; s.typed(20); return true;"); ready(api)
    v = stored()[1]["params"]["strength"]
    check("Auto-Keyframe of that effect only", isinstance(v, dict) and [k["v"] for k in v["kf"]] == [70, 20] and not isinstance(stored()[0]["params"]["amount"], dict), stored())
    click(api, inside(CL + ".paletteBar", "paletteTab_keyframes"))
    api.exec(f"{CL}.keyframePanel.toggleOpen('n1'); return true;"); ready(api)
    names = api.eval(f"{CL}.keyframePanel.rows.map(function(r){{return r.name}})")
    check("the keyframe editor names them", names[:4] == ["Master", "Corrector 1", "Vignette", "Blur"], names)
    snap("fx_keyframes.png")
    click(api, inside(MID, "fxUp_1"))
    check("moved with its keyframes", kinds() == ["blur", "vignette"] and stored()[0]["params"]["strength"] == v, stored())
    click(api, inside(MID, "fxRemove_0"))
    check("removed", kinds() == ["vignette"], stored())
    T.steps(api, "undo", 1); ready(api)
    check("undone, keyframes and all", kinds() == ["blur", "vignette"] and stored()[0]["params"]["strength"] == v, stored())

    # ---- the shape: switches, and what is drawn over the picture turns with it
    api.exec(f"{P}.setClipEffects('c3', []); {P}.setClipGrade('c3', {J(dict(node(fx('flip', horizontal=False, vertical=False), windows=[dict(WINDOW, on=False, pan=30)])[0]))}, 'setup'); return true;"); ready(api)
    click(api, inside(CL + ".paletteBar", "paletteTab_fx"))
    base = grab(api)
    snap("fx_flip.png")
    click(api, inside(MID, "fx_horizontal"), fx=0.1)
    check("a switch: one click", stored()[0]["params"] == {"horizontal": True, "vertical": False} and not np.array_equal(base, grab(api)), stored())
    spot = lambda: api.eval(f"(function(){{var o={CL}.windowOverlay, p=o.pic; o.parent; var q=o.mapToItem(o.parent, p.x+0.3*p.width, p.y+0.25*p.height); return [(q.x-p.x)/p.width, (q.y-p.y)/p.height]}})()")  # noqa: E731
    click(api, inside(CL + ".paletteBar", "paletteTab_window"))
    api.exec(f"{CL}.refreshPlacement(); return true;")
    v = spot()
    check("the window is drawn on the flipped picture", abs(v[0] - 0.7) < 0.002 and abs(v[1] - 0.25) < 0.002, v)
    api.exec(f"{P}.setClipEffects('c3', {J(listed(fx('rotate', angle=90, fill=False)))}); {CL}.refreshPlacement(); return true;"); ready(api)
    v = spot()                              # flipped: 0.2 right, 0.25 up; clockwise: 0.25 right, 0.2 down (of its other side)
    check("and on the turned one", abs(v[0] - (0.5 + 0.25 * 9 / 16)) < 0.002 and abs(v[1] - (0.5 + 0.2 * 16 / 9)) < 0.002, v)
    api.exec(f"{P}.setClipEffects('c3', []); return true;"); ready(api)

    # ---- AI
    tool = lambda name, **a: (api.tool(name, a, source="ai", client="claude"), ready(api))[0]  # noqa: E731
    grade = lambda f: {"nodes": [{"id": "n1", "type": "corrector", "params": {"fx": f}}]}  # noqa: E731
    r = tool("set_clip_grade", clipId="c3", grade=grade([fx("mosaic", size=30)]))
    check("AI: an effect on a node", r["ok"] and stored() == [fx("mosaic", size=30)], r)
    r = tool("set_keyframes", clipId="c3", effectId="grade", param="n1/fx[0].params.size", keyframes=[{"time_s": 7.0, "value": 0}, {"time_s": 9.0, "value": 60}])
    check("AI: keyframes of it", r["ok"] and isinstance(stored()[0]["params"]["size"], dict), r)
    before = stored()
    bad = [tool("set_clip_grade", clipId="c3", grade=grade(x)) for x in ([fx("sparkle")], [fx("blur", strength=500)], [fx("blur", power=1)], [fx("flip", horizontal=1)], "blur")]
    bad.append(tool("set_keyframes", clipId="c3", effectId="grade", param="n1/fx[0].params.size", keyframes=[{"time_s": 8.0, "value": 900}]))
    check("AI: refused, nothing changes", not any(b["ok"] for b in bad) and stored() == before, [b.get("error", {}).get("message") for b in bad])

    print("PASS" if not R.fails else "FAIL: " + ", ".join(R.fails), flush=True)
    return 0 if not R.fails else 1


if __name__ == "__main__":
    sys.exit(main())
