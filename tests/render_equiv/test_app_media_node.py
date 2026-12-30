#!/usr/bin/env python3
"""The Media node of a grade: a still picture from a file over (or under) the clip, in the running app.

  - where it is, how large, its own transparency, opacity, a blend mode; a corrector behind it
  - a file that is not there: the clip as it was
  - inside a nested timeline, on the timeline's grade; keyframes; the export is the preview
  - the node editor: added on top (into the Layer Mixer that is there), no input, its settings, undo
  - a file name relative to the project; AI: set_clip_grade, what it refuses

Run through tests/render_equiv/run_app.sh (RE_TEST_SCRIPT).
"""
import json
import os
import sys

import numpy as np
from PIL import Image

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from clip_common import GcsApi, R, T, snap  # noqa: E402
from test_app_grade_keyframes import CL, OFF, ready, seek, undo_count  # noqa: E402
from test_app_node_effects import check, pic  # noqa: E402
import test_app_nested as N  # noqa: E402

wait_until, P, E, J = R.wait_until, R.P, R.E, json.dumps
NE, INS = f"{CL}.nodeEditor", f"{CL}.nodeInspector"
FRAMES = (176, 205, 240)
LOGO = os.path.join(R.WORK, "logo #1.png")
RED, GREEN = (220, 30, 40), (20, 200, 60)


def near(a, colour, limit=3):
    return np.abs(a - np.array(colour)).max() <= limit


def grade(media, layer=None, first=None, more=()):
    nodes = [{"id": "n1", "type": "corrector", "enabled": True, "params": first or {}},
             {"id": "p", "type": "media", "enabled": True, "params": dict({"location": LOGO}, **media)},
             {"id": "l", "type": "layer", "enabled": True, "params": layer or {"mode": "normal", "opacity": 1.0}}] + list(more)
    links = [["src", "n1", 0], ["n1", "l", 0], ["p", more[0]["id"] if more else "l", 0 if more else 1]] + ([[more[0]["id"], "l", 1]] if more else []) + [["l", "out", 0]]
    return {"type": "grade", "id": "g", "enabled": True, "nodes": nodes, "links": [{"from": a, "to": b, "port": p} for a, b, p in links]}


def main():
    # 160 x 80: the left half red, the right one green; a transparent band at the bottom
    a = np.zeros((80, 160, 4), np.uint8)
    a[:, :80] = (*RED, 255); a[:, 80:] = (*GREEN, 255); a[60:, :, 3] = 0
    Image.fromarray(a).save(LOGO)
    api = GcsApi(timeout=90)
    wait_until(lambda: api.eval(f"!!(editingWorkspaceLoader.item && {P})") is True, 60, "workspace")

    def edit(text):
        d = json.loads(text)
        for c in d["timelines"]["items"][0]["state"]["clips"]:
            if c["clipId"] in ("c3", "c4"):
                c.update(sourceOffset=OFF, durationSeconds=3.0, effects="")
        return json.dumps(d)
    T.load_fixture(api, "media_node", edit)
    ready(api)
    base = [c for c in api.eval(f"{P}.clipsArray()") if c["clipId"] == "c3"][0]
    clip = lambda g: [dict(base, effects=J([g]) if g else "")]  # noqa: E731

    def shot(g, tag, frames=FRAMES):
        N.put(api, clip(g))
        return {f: pic(x) for f, x in N.preview(api, frames, tag).items()}

    # ---- the picture. 'fit': as wide as the frame, 2:1
    plain = shot(None, "plain")
    h, w = plain[176].shape[:2]
    top = (h - w / 2) / 2                                     # of the fitted picture
    at = lambda x, y: (slice(int(y) - 4, int(y) + 5), slice(int(x) - 4, int(x) + 5))  # noqa: E731
    m = shot(grade({}), "fit")
    check("fitted: its two colours, the clip under its transparent band and around it",
          all(near(m[f][at(w * .25, h * .4)], RED) and near(m[f][at(w * .75, h * .4)], GREEN)
              and np.abs(m[f] - plain[f])[int(top + w / 2 * .78):].max() <= 2 and np.abs(m[f] - plain[f])[:max(1, int(top) - 2)].max() <= 2 for f in m),
          [m[176][at(w * .25, h * .4)].mean((0, 1)).tolist(), m[176][at(w * .75, h * .4)].mean((0, 1)).tolist()])
    m = shot(grade({"scale": 25, "x": 25, "y": -25, "opacity": 50}), "small", FRAMES[:1])[176]
    box = at(w * .75 - w * .0625, h * .25 - w * .02)
    want = (plain[176][box] + np.array(RED)) / 2
    check("a quarter as large, up right, half seen", np.abs(m[box] - want).max() <= 3 and np.abs(m - plain[176])[:, :int(w * .6)].max() <= 2, float(np.abs(m[box] - want).max()))
    m = shot(grade({"fit": "stretch"}), "stretch", FRAMES[:1])[176]
    check("stretched: from edge to edge", near(m[at(8, 8)], RED) and near(m[at(w - 9, 8)], GREEN) and near(m[at(8, h * .7)], RED), {})
    m = shot(grade({"fit": "stretch"}, {"mode": "multiply", "opacity": 1.0}), "mul", FRAMES[:1])[176]
    box = at(w * .25, h * .3)
    check("multiplied", np.abs(m[box] - plain[176][box] * np.array(RED) / 255).max() <= 3, {})
    grey = {"id": "c", "type": "corrector", "enabled": True, "params": {"saturation": 0}}
    m = shot(grade({}, more=[grey]), "grey", FRAMES[:1])[176]
    box = m[at(w * .25, h * .4)]
    check("a corrector behind it changes it, not the clip", (box.max(2) - box.min(2)).max() <= 2 and np.abs(m - plain[176])[int(top + w / 2 * .78):].max() <= 2, {})
    m = shot(grade({"location": LOGO + ".no"}), "none", FRAMES[:1])[176]
    check("no such file: the clip as it was", np.abs(m - plain[176]).max() <= 2, {})

    # ---- export = preview
    keyed = grade({"scale": 30, "x": {"kf": [{"t": OFF + .5, "v": -30}, {"t": OFF + 2.5, "v": 30}]}})
    cases = {"a picture with a mode": clip(grade({"scale": 60, "y": 10}, {"mode": "screen", "opacity": .8}, {"saturation": 1.4})),
             "moving over the clip": clip(keyed),
             "inside a nested timeline": N.nested([dict(clip(grade({"scale": 50}))[0], startTime=0.0)], dur=3.0, a="")}
    cases["inside a nested timeline"] = [dict(c, startTime=base["startTime"]) for c in cases["inside a nested timeline"]]
    for i, (name, c) in enumerate(cases.items()):
        N.put(api, c)
        p = N.preview(api, FRAMES, "p")
        check(f"{name}: seen", all(np.abs(pic(p[f]) - plain[f]).max() > 40 for f in p), {})
        if "moving" in name:
            red = {f: float(np.nonzero((np.abs(pic(p[f]) - np.array(RED)).max(2) <= 4))[1].mean()) for f in p}
            check("it moves to the right", red[176] < red[205] < red[240], red)
        r, _ = N.render(api, c, 10.0, f"me{i}")
        N.same(f"render == preview: {name}", p, r)

    # ---- the node editor
    api.exec(f"{E}.setClips({P}.clipsArray()); {P}.selectOnly('c3'); root.currentWorkspace = 'Colour'; return true;"); ready(api)
    seek(api, 7.1)
    g = lambda: api.eval(f"{P}.clipGrade('c3')") or {}  # noqa: E731
    u = undo_count(api)
    api.exec(f"{NE}.addMedia({J(LOGO)}); return true;"); ready(api)
    n = g()
    kinds = {x["id"]: x["type"] for x in n["nodes"]}
    lay = [k for k, t in kinds.items() if t == "layer"][0]
    med = [k for k, t in kinds.items() if t == "media"][0]
    into = sorted((l["port"], kinds.get(l["from"], l["from"])) for l in n["links"] if l["to"] == lay)
    check("added on top of the clip, one step", into[-1] == (1, "media") and into[0][0] == 0 and undo_count(api) == u + 1 and api.eval(f"{NE}.selectedNodeId") == med, n)
    check("it has no input, and is part of the picture", api.eval(f"{NE}.lay.nodes['{med}'].ins.length") == 0 and api.eval(f"{NE}.lay.onPath['{med}']") is True, {})
    check("nothing can be linked into it", api.eval(f"(function(){{ return {NE}.ops.edit('x', function(g) {{ g.links.push({{from: 'src', to: '{med}', port: 0}}); return true }}) }})()") is False and g() == n, {})
    check("the palette has its settings", api.eval(f"{INS}.nodeType") == "media" and api.eval(f"{INS}.strVal('location', '')") == LOGO, {})
    snap("media_node.png")
    api.exec(f"{INS}.gestureBegin(); {INS}.liveParam('scale', 60); {INS}.liveParam('scale', 40); {INS}.gestureEnd('Adjust picture scale'); return true;"); ready(api)
    check("a slider: one step", [x for x in g()["nodes"] if x["id"] == med][0]["params"].get("scale") == 40 and undo_count(api) == u + 2, g())
    api.exec(f"{NE}.addMedia({J(LOGO)}); return true;"); ready(api)
    check("a second one goes into the same Layer Mixer", sum(x["type"] == "layer" for x in g()["nodes"]) == 1 and sorted(l["port"] for l in g()["links"] if l["to"] == lay) == [0, 1, 2], g())
    T.steps(api, "undo", 3); ready(api)
    check("undone", not any(x["type"] == "media" for x in (g().get("nodes") or [])), g())

    # ---- over the finished picture
    before = {f: pic(x) for f, x in N.preview(api, FRAMES[:1], "t0").items()}
    api.exec(f"{NE}.wholeTimelinePicked(true); return true;"); ready(api)
    api.exec(f"{NE}.addMedia({J(LOGO)}); return true;"); ready(api)
    after = {f: pic(x) for f, x in N.preview(api, FRAMES[:1], "t1").items()}
    check("in Timeline mode: over the finished picture", near(after[176][at(w * .25, h * .4)], RED) and np.abs(after[176] - before[176]).max() > 40, {})
    api.exec(f"{P}.setClipGrade({P}.timelineGradeId, null, 'x'); {NE}.wholeTimelinePicked(false); {P}.selectOnly('c3'); return true;"); ready(api)

    # ---- AI
    tool = lambda name, **k: (api.tool(name, k, source="ai", client="claude"), ready(api))[0]  # noqa: E731
    want = {k: v for k, v in grade({"scale": 20, "fit": "fill"}).items() if k in ("nodes", "links")}
    r = tool("set_clip_grade", clipId="c3", grade=want)
    check("AI: a picture on a clip", r["ok"] and any(x["type"] == "media" and x["params"]["scale"] == 20 for x in g()["nodes"]), r)
    kept = g()
    bad = [tool("set_clip_grade", clipId="c3", grade={"nodes": [{"id": "p", "type": "media", "params": p}], "links": [{"from": "p", "to": "out"}] + more})
           for p, more in (({"location": 3}, []), ({"fit": "wide"}, []), ({"scale": 0}, []), ({"size": 3}, []), ({}, [{"from": "src", "to": "p"}]))]
    check("AI: refused, nothing changes", not any(b["ok"] for b in bad) and g() == kept, [b.get("error", {}).get("message") for b in bad])

    print("PASS" if not R.fails else "FAIL: " + ", ".join(R.fails), flush=True)
    return 0 if not R.fails else 1


if __name__ == "__main__":
    sys.exit(main())
