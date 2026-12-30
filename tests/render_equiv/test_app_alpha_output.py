#!/usr/bin/env python3
"""The alpha output of a clip's grade: a node's key linked to Output > Alpha, in the running app.

  - only what the node selects stays, the clip below shows through; softly at a soft edge
  - a Flip and a Position and Zoom in the effect list take the alpha along
  - inside a nested timeline too; the export is the preview
  - the node editor: drag the blue link, drag it away, undo; not in Timeline mode, and no effect there
  - AI: set_clip_grade takes it, get_clip gives it back

Run through tests/render_equiv/run_app.sh (RE_TEST_SCRIPT).
"""
import json
import os
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from clip_common import GcsApi, R, T, snap, xdo  # noqa: E402
from test_app_grade_keyframes import CL, OFF, ready, seek, undo_count  # noqa: E402
from test_app_node_effects import WINDOW, check, pic  # noqa: E402
import test_app_nested as N  # noqa: E402

wait_until, P, E, J = R.wait_until, R.P, R.E, json.dumps
NE = f"{CL}.nodeEditor"
FRAMES = (176, 205, 240)
LINK = {"from": "n1", "to": "out", "port": 0}


def grade(params, links=None):
    g = {"type": "grade", "id": "g", "enabled": True, "nodes": [{"id": "n1", "type": "corrector", "enabled": True, "params": params}]}
    if links:
        g["keyLinks"] = links
    return g


def drag(api, a, b):
    xdo("mousemove", int(a["x"]), int(a["y"])); xdo("mousedown", 1)
    for i in range(1, 9):
        xdo("mousemove", int(a["x"] + (b["x"] - a["x"]) * i / 8), int(a["y"] + (b["y"] - a["y"]) * i / 8))
    xdo("mouseup", 1); ready(api)


def main():
    api = GcsApi(timeout=90)
    wait_until(lambda: api.eval(f"!!(editingWorkspaceLoader.item && {P})") is True, 60, "workspace")

    def edit(text):
        d = json.loads(text)
        for c in d["timelines"]["items"][0]["state"]["clips"]:
            if c["clipId"] in ("c3", "c4"):
                c.update(sourceOffset=OFF, durationSeconds=3.0, effects="")
        return json.dumps(d)
    T.load_fixture(api, "alpha_output", edit)
    ready(api)
    base = [c for c in api.eval(f"{P}.clipsArray()") if c["clipId"] == "c3"][0]
    under = dict(base, clipId="u", effects=J([grade({"gain-master": 0})]))      # black
    clips = lambda *effects: [under, dict(base, clipId="o", trackId="V2", effects=J(list(effects)))]  # noqa: E731
    W = dict(WINDOW, pan=30, tilt=60, size=50, soft1=10)

    # ---- the picture
    N.put(api, [base])
    plain = {f: pic(a) for f, a in N.preview(api, FRAMES, "plain").items()}
    N.put(api, clips(grade({"windows": [W]})))
    a = N.preview(api, FRAMES, "a")
    check("without the link nothing is transparent", all(np.abs(pic(a[f]) - plain[f]).max() <= 2 for f in a), {})
    N.put(api, clips(grade({"windows": [W]}, [LINK])))
    a = N.preview(api, FRAMES, "a")
    h, w = plain[176].shape[:2]
    yy, xx = np.mgrid[0:h, 0:w]
    away = np.hypot(xx + 0.5 - 0.3 * w, yy + 0.5 - 0.4 * h) / h              # from the window's middle, in heights; its edge: 0.25
    inside, outside = away < 0.19, away > 0.31
    check("the selected part stays, the clip below shows through the rest",
          all(np.abs(pic(a[f]) - plain[f])[inside].max() <= 3 and pic(a[f])[outside].max() <= 3 for f in a),
          {f: [int(np.abs(pic(a[f]) - plain[f])[inside].max()), int(pic(a[f])[outside].max())] for f in a})
    rings = []                                              # how much is left of the picture, from the inside out
    for r in np.arange(0.2, 0.32, 0.01):
        ring = (away >= r) & (away < r + 0.01) & (plain[176].max(2) > 200)
        rings.append(round(float((pic(a[176])[ring].max(1) / plain[176][ring].max(1)).mean()), 3) if ring.sum() > 20 else None)
    k = [x for x in rings if x is not None]
    check("its soft edge is half transparent", k[0] > 0.98 and k[-1] < 0.02 and any(0.25 < x < 0.75 for x in k) and k == sorted(k, reverse=True), rings)
    flip = {"type": "flip", "id": "f", "enabled": True, "params": {"horizontal": True, "vertical": False}}
    cw, ch = R.W, R.H
    small = {"type": "transform", "id": "t", "enabled": True, "params": {"fposx": cw / 4, "fposy": ch / 4, "fwidth": cw / 2, "fheight": ch / 2}}
    N.put(api, clips(flip, grade({"windows": [W]}, [LINK])))
    b = N.preview(api, FRAMES, "b")
    check("a Flip in the list takes it along", all(np.abs(pic(b[f])[:, ::-1] - pic(a[f])).max() <= 3 for f in a), {})

    cases = {"an alpha output": clips(grade({"windows": [W], "saturation": 1.5}, [LINK])),
             "with a Flip and a Position and Zoom": clips(small, flip, grade({"windows": [W]}, [LINK]))}
    inner = [dict(c, startTime=0.0) for c in cases["an alpha output"][1:]]
    cases["inside a nested timeline"] = [under] + [dict(c, startTime=base["startTime"]) for c in N.nested(inner, dur=3.0, v="V2", a="")]
    for i, (name, c) in enumerate(cases.items()):
        N.put(api, c)
        p = N.preview(api, FRAMES, "p")
        check(f"{name}: both clips are seen", all(0.02 < float((pic(x).max(2) > 12).mean()) < 0.6 for x in p.values()), {f: round(float((pic(x).max(2) > 12).mean()), 3) for f, x in p.items()})
        r, _ = N.render(api, c, 10.0, f"al{i}")
        N.same(f"render == preview: {name}", p, r)

    # ---- the node editor
    api.exec(f"{E}.setClips({P}.clipsArray()); {P}.selectOnly('c3'); {P}.setClipGrade('c3', {J(grade({'windows': [W]}))}, 'setup'); root.currentWorkspace = 'Colour'; return true;"); ready(api)
    seek(api, 8.0)
    api.exec(f"{NE}.select('n1'); {NE}.fit(); return true;"); ready(api)
    links = lambda: api.eval(f"{P}.clipGrade('c3').keyLinks") or []  # noqa: E731
    at = lambda node, out: api.eval(f"(function(){{var p={NE}.keyPortScreen('{node}', {'true' if out else 'false'}, 0); return {{x:p.x,y:p.y}}}})()")  # noqa: E731
    shown = lambda: api.eval(f"!!{NE}.klay.alpha")  # noqa: E731
    u = undo_count(api)
    check("Output has an alpha input", shown() is True, {})
    drag(api, at("n1", True), at("out", False))
    check("the blue square dragged onto it: linked, one step", links() == [LINK] and undo_count(api) == u + 1, links())
    snap("alpha_output.png")
    drag(api, at("out", False), dict(at("out", False), y=at("out", False)["y"] + 90))
    check("dragged away: the link is gone", links() == [], links())
    T.steps(api, "undo", 1); ready(api)
    check("undone", links() == [LINK], links())
    api.exec(f"{NE}.wholeTimelinePicked(true); return true;"); ready(api)
    check("no alpha input in Timeline mode", shown() is False, {})
    before = {f: pic(x) for f, x in N.preview(api, FRAMES[:1], "t0").items()}
    api.exec(f"{P}.setClipGrade({P}.timelineGradeId, {J(grade({'windows': [W]}, [LINK]))}, 'setup'); return true;"); ready(api)
    after = {f: pic(x) for f, x in N.preview(api, FRAMES[:1], "t1").items()}
    check("a copied alpha link does nothing to the finished picture", np.abs(after[176] - before[176]).max() <= 2, {})
    api.exec(f"{P}.setClipGrade({P}.timelineGradeId, null, 'x'); {NE}.wholeTimelinePicked(false); {P}.selectOnly('c3'); return true;"); ready(api)

    # ---- AI
    tool = lambda name, **a: (api.tool(name, a, source="ai", client="claude"), ready(api))[0]  # noqa: E731
    nodes = [{"id": "n1", "type": "corrector", "params": {"windows": [W]}}]
    r = tool("set_clip_grade", clipId="c3", grade={"nodes": nodes})
    check("AI: a grade without it", r["ok"] and links() == [], r)
    r = tool("set_clip_grade", clipId="c3", grade={"nodes": nodes, "keyLinks": [LINK]})
    check("AI: the alpha output", r["ok"] and links() == [LINK] and '"out"' in json.dumps(tool("get_clip", clipId="c3").get("clip", {})), r)
    bad = [tool("set_clip_grade", clipId="c3", grade={"nodes": nodes, "keyLinks": x}) for x in ([dict(LINK, port=1)], [LINK, LINK], [{"from": "out", "to": "n1"}], [{"from": "out", "to": "out"}])]
    check("AI: refused, nothing changes", not any(b["ok"] for b in bad) and links() == [LINK], [b.get("error", {}).get("message") for b in bad])

    print("PASS" if not R.fails else "FAIL: " + ", ".join(R.fails), flush=True)
    return 0 if not R.fails else 1


if __name__ == "__main__":
    sys.exit(main())
