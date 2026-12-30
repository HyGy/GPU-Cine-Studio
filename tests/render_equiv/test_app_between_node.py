#!/usr/bin/env python3
"""The Track Between node in the node editor and with an object mask, in the running app (its pictures: test_app_track_between.py).

  - added with its button (one undo step), always the last node: what is added, linked or deleted around it
  - its palette: the track that goes in between, what stays in front; keyframes; windows on the monitor
  - an object: in front where it is tracked, covered by the track above where it is not; export = preview; split; undo
  - left out when a grade goes onto a title or the timeline; the layer that is made of it is in no list of clips
  - AI: set_clip_grade, set_object_mask, what is refused

Run through tests/render_equiv/run_app.sh (RE_TEST_SCRIPT).
"""
import json
import os
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from clip_common import GcsApi, R, T, notice, snap  # noqa: E402
from test_app_grade_keyframes import CL, MID, click, inside, ready, seek, undo_count  # noqa: E402
import test_app_nested as N  # noqa: E402
import test_app_mask_track as B  # noqa: E402
from test_app_node_effects import check  # noqa: E402
from test_app_mask_grade import FILE, known, om, picture, track  # noqa: E402

wait_until, P, E, J = R.wait_until, R.P, R.E, json.dumps
NE, INS, BP = f"{CL}.nodeEditor", f"{CL}.nodeInspector", inside(f"{CL}.nodeInspector", "betweenPanel")
FRAMES = (176, 190, 203, 217, 231, 245)                      # of the timeline: 7 s .. 10 s; the masks end at 8.4 s
LAST = 45
N1 = {"id": "n1", "type": "corrector", "enabled": True, "label": "", "params": {"saturation": 1.2}}


def node(**p):
    return {"id": "b", "type": "between", "enabled": True, "label": "", "params": p}


def grade(*nodes, **k):
    return dict({"id": "grade", "type": "grade", "enabled": True, "nodes": list(nodes)}, **k)


def main():
    B.movie()
    api = GcsApi(timeout=90)
    wait_until(lambda: api.eval(f"!!(editingWorkspaceLoader.item && {P})") is True, 60, "workspace")

    def edit(text):
        """the ball on V1, on V2 above it the same clip turned black, on V3 nothing"""
        d = json.loads(B.edit(text))
        s = d["timelines"]["items"][0]["state"]
        c = [x for x in s["clips"] if x["clipId"] == "c3"][0]
        c.update(durationSeconds=3.0, trackId="V1", effects="")
        rest = [x for x in s["clips"] if x["clipId"] not in ("c3", "c4")]
        for x in rest:
            x["startTime"] += 30
        s["clips"] = [c, dict(c, clipId="black", trackId="V2", effects=J([grade(dict(N1, params={"gain-master": 0}))]))] + rest
        have = {t["trackId"]: t for t in s["tracks"]}
        for t in ("V2", "V3"):
            if t not in have:
                s["tracks"].insert(0, dict(have["V1"], trackId=t))
        return json.dumps(d)
    project = T.load_fixture(api, "between_node", edit)[0]
    ready(api)
    for d in (os.path.dirname(project), R.WORK):
        track(os.path.join(d, FILE), B.RADIUS + 3, LAST)
    api.exec(f"Backend.projectBinModel.addFile({J(B.MOVIE)}); return true;")
    known(api, ("oball", "Ball", [FILE]))

    g = lambda c="c3": api.eval(f"{P}.clipGrade({J(c)})") or {}  # noqa: E731
    put = lambda x, c="c3": (api.exec(f"{P}.setClipGrade({J(c)}, {J(x)}, 'x'); return true;"), ready(api))  # noqa: E731
    do = lambda js: (api.exec(js + "; return true;"), ready(api))  # noqa: E731
    links = lambda: sorted((l["from"], l["to"], l.get("port", 0)) for l in g().get("links") or [])  # noqa: E731
    kind = lambda i: next((n["type"] for n in g()["nodes"] if n["id"] == i), i)  # noqa: E731
    last = lambda: [kind(l[0]) for l in links() if l[1] == "out"]  # noqa: E731

    def before():
        """what feeds the Track Between node"""
        b = [n["id"] for n in g()["nodes"] if n["type"] == "between"][0]
        return [l[0] for l in links() if l[1] == b], [l[1] for l in links() if l[0] == b]

    # ---- the button
    put(grade(N1))
    do(f"{E}.setClips({P}.clipsArray()); {P}.selectOnly('c3'); root.currentWorkspace = 'Colour'")
    seek(api, 7.6)
    u = undo_count(api)
    click(api, inside(NE, "addBetweenButton"))
    b = api.eval(f"{NE}.selectedNodeId")
    check("added after the node, one step, selected", undo_count(api) == u + 1 and kind(b) == "between" and links() == sorted([("src", "n1", 0), ("n1", b, 0), (b, "out", 0)]), g())
    text = lambda n: api.eval(inside(BP, n) + ".text")  # noqa: E731
    check("its palette: V2 goes in between, nothing is chosen", api.eval(BP + ".visible") is True and api.eval(inside(BP, "betweenTrack") + ".displayText").startswith("V2")
          and "V2" in text("betweenTracksText") and "Nothing is chosen" in text("betweenPartText"), {"tracks": text("betweenTracksText"), "part": text("betweenPartText")})
    dark = N.preview(api, FRAMES, "d")
    check("nothing chosen: the track above covers it all", max(int(picture(v).max()) for v in dark.values()) < 40, {})
    snap("between_new.png")
    click(api, inside(NE, "addBetweenButton"))
    check("a second click selects the one that is there", len(g()["nodes"]) == 2 and undo_count(api) == u + 1, g())

    # ---- always the last
    do(f"{NE}.addSerial('corrector')")
    n = api.eval(f"{NE}.selectedNodeId")
    check("a serial node goes before it", kind(n) == "corrector" and before() == ([n], ["out"]) and last() == ["between"], links())
    xs = {x["id"]: x["x"] for x in g()["nodes"]}
    check("and it stays on the right", xs["n1"] < xs[n] < xs[b], xs)
    do(f"{NE}.select({J(b)}); {NE}.addBranch('parallel')")
    check("a parallel node too", kind(before()[0][0]) == "parallel" and last() == ["between"], links())
    do(f"{NE}.select({J(b)}); {NE}.addSplitter()")
    check("a splitter and combiner too", kind(before()[0][0]) == "combiner" and last() == ["between"], links())
    do(f"{NE}.addMedia('/none.png')")
    check("a picture too", kind(before()[0][0]) == "layer" and last() == ["between"], links())
    was = g()
    do(f"{NE}.ops.removeLink('{b}>out#0')")
    check("its line to Output cannot be deleted", g() == was, links())
    do(f"{NE}.ops.connect('n1', 'out', 0)")
    check("a node linked to Output comes in before it", before() == (["n1"], ["out"]) and last() == ["between"], links())
    do(f"{NE}.ops.connect('src', 'out', 0)")
    check("so does Source", before() == (["src"], ["out"]) and last() == ["between"], links())
    T.steps(api, "undo", 6); ready(api)
    check("undone", links() == sorted([("src", "n1", 0), ("n1", b, 0), (b, "out", 0)]), links())
    do(f"{NE}.select({J(b)}); {NE}.deleteSelected()")
    check("deleted: the node before it goes to Output again", links() == [("n1", "out", 0), ("src", "n1", 0)], links())
    put(None)
    do(f"{NE}.addBetween()")
    b = api.eval(f"{NE}.selectedNodeId")
    check("on a clip without a grade: Source goes into it", links() == sorted([("src", b, 0), (b, "out", 0)]), links())
    do(f"{NE}.putLut('', '/x.cube')")
    check("a LUT from the Gallery: on a node before it", before()[0] != ["src"] and last() == ["between"], links())

    # ---- the track in between, a window
    put(grade(N1, node()))
    do(f"{NE}.select('b')")
    do(f"var x = {inside(BP, 'betweenTrack')}; x.activated(1)")
    check("another track is chosen", g()["nodes"][1]["params"] == {"over": "V3"} and "V2, V3" in text("betweenTracksText"), [g()["nodes"][1], text("betweenTracksText")])
    do(f"var x = {inside(BP, 'betweenTrack')}; x.activated(0)")
    click(api, inside(BP, "between_window"))
    check("its Window button opens that palette", api.eval(f"{CL}.middleShown") == "window" and api.eval(f"{MID}.nodeId") == "b", api.eval(f"{CL}.middleShown"))
    do(f"{CL}.staticStore.addWindow({P}.selectedClipIds[0] || 'c3', 'b', 'circle')" if api.eval(f"!!{CL}.staticStore") else f"{MID}.store.addWindow('c3', 'b', 'circle')")
    wait_until(lambda: len(g()["nodes"][1]["params"].get("windows") or []) == 1, 10, "the window")
    check("a window: on the monitor, in its list", api.eval(f"{CL}.windowOverlay.visible" if api.eval(f"!!{CL}.windowOverlay") else "true") is True and "window" in text("betweenPartText"), text("betweenPartText"))
    w = N.preview(api, FRAMES[:1], "w")[FRAMES[0]]
    check("what is in it is in front", picture(w)[R.H // 2, R.W // 2].max() >= picture(dark[FRAMES[0]])[R.H // 2, R.W // 2].max() + 20, {})
    snap("between_window.png")
    do(f"{CL}.openPalette('mask')")

    # ---- an object, tracked to 8.4 s
    api.exec("var o = " + inside(MID, "maskObject") + "; o.activated(1); return true;"); ready(api)
    note = api.eval(inside(MID, "maskNote") + ".text")
    check("the Object Mask palette chooses it, and says where it is not tracked", g()["nodes"][1]["params"]["objectMask"]["object"] == "oball" and "The tracks above cover it there" in note, note)
    put(grade(N1, node(objectMask=om())))
    clips = api.eval(f"{P}.clipsArray()")
    a = N.preview(api, FRAMES, "o")
    seen = {f: int(picture(a[f]).max()) for f in FRAMES}
    ground = {f: float((picture(a[f]).max(2) > 40).mean()) for f in FRAMES}
    check("the ball is in front where it is tracked, else covered", all((seen[f] > 200) == (f < 211) and seen[f] < (256 if f < 211 else 40) for f in FRAMES), seen)
    check("only the ball", max(ground.values()) < 0.1, ground)
    r, _ = N.render(api, clips, 11.0, "bn")
    N.same("render == preview", a, r)
    seek(api, 7.6)
    snap("between_object.png")
    u = undo_count(api)
    for v in (5, 15, 30):
        api.exec(f"{NE}.select('b'); {MID}.maskPanel.set('grow', {v}, true); return true;")
    wait_until(lambda: g()["nodes"][1]["params"]["objectMask"]["grow"] == 30, 10, "the slider's value"); ready(api)
    big = N.preview(api, FRAMES[:2], "g")
    more = [int((picture(big[f]).max(2) > 8).sum() - (picture(a[f]).max(2) > 8).sum()) for f in FRAMES[:2]]
    check("Shrink / Grow: a slider, one step, seen", undo_count(api) == u + 1 and min(more) > 100, more)
    T.steps(api, "undo", 1); ready(api)
    N.same("undone", N.preview(api, FRAMES[:2], "g"), {f: a[f] for f in FRAMES[:2]})
    do(f"{NE}.select('b'); {NE}.toggleSelected()")
    check("Ctrl+D switches it off", [n["enabled"] for n in g()["nodes"]] == [True, False], g())
    N.same("switched off: the track above covers it", N.preview(api, FRAMES, "off"), dark)
    T.steps(api, "undo", 1); ready(api)
    tool = lambda name, **k: (api.tool(name, k, source="ai", client="claude"), ready(api))[0]  # noqa: E731
    tool("split_clips", clipIds=["c3"], at_s=8.0)
    halves = [c for c in api.eval(f"{P}.clipsArray()") if c["trackId"] == "V1" and c["startTime"] < 20]
    check("split: both halves have it", len(halves) == 2 and all('"between"' in c["effects"] for c in halves), {})
    N.same("and no picture changes", N.preview(api, FRAMES, "sp"), a)
    T.steps(api, "undo", 1); ready(api)
    N.same("no picture changes by the undo", N.preview(api, FRAMES, "sp2"), a)
    lists = api.eval(f"JSON.stringify({P}.clipsArray())") + json.dumps(tool("get_timeline")) + json.dumps(api.eval("root.timelineStoreRef.getTimelinesJSONObject()"))
    check("the layer that is made of it is in no list", "~cut" not in lists and "V2^" not in lists, {})

    # ---- where it cannot be
    do(f"{CL}.gradeOps.copyGradeOf('c3'); {CL}.gradeOps.pasteGrade(['@timeline'])")
    tg = api.eval(f"{P}.timelineGrade")
    check("pasted on the timeline: without it, and that is said", [n["type"] for n in tg["nodes"]] == ["corrector"] and [l["to"] for l in tg["links"] if l["from"] == "n1"] == ["out"]
          and "Track Between" in (notice(api) or ""), [tg, notice(api)])
    T.steps(api, "undo", 1); ready(api)
    do(f"{NE}.wholeTimelinePicked(true)")
    check("Timeline mode: its button is off", api.eval(inside(NE, "addBetweenButton") + ".enabled") is False, {})
    do(f"{NE}.wholeTimelinePicked(false); {P}.selectOnly('c3')")

    # ---- AI
    put(None)
    r = tool("set_clip_grade", clipId="c3", grade={"nodes": [{"id": "n1", "type": "corrector", "params": {"saturation": 1.2}}, {"id": "b", "type": "between"}]})
    r2 = tool("set_object_mask", clipId="c3", nodeId="b", objectId="oball")
    check("AI: the node, then the object on it", r["ok"] and r2["ok"], [r, r2])
    N.same("the same picture", N.preview(api, FRAMES, "ai"), a)
    kept = g()
    n1, bt = {"id": "n1", "type": "corrector"}, {"id": "b", "type": "between"}
    bad = [tool("set_clip_grade", clipId=c, grade=x) for c, x in (
        ("c3", {"nodes": [bt, n1]}), ("c3", {"nodes": [n1, bt, dict(bt, id="b2")]}),
        ("c3", {"nodes": [n1, bt], "links": [{"from": "src", "to": "n1"}, {"from": "n1", "to": "out"}, {"from": "src", "to": "b"}]}),
        ("c3", {"nodes": [n1, bt], "links": [{"from": "src", "to": "b"}, {"from": "b", "to": "n1"}, {"from": "n1", "to": "out"}]}),
        ("c3", {"nodes": [dict(bt, params={"over": "V1"})]}), ("c3", {"nodes": [dict(bt, params={"over": "A2"})]}), ("c3", {"nodes": [dict(bt, params={"saturation": 1})]}),
        ("black", {"nodes": [dict(bt, params={"over": "V2"})]}), ("@timeline", {"nodes": [bt]}))]
    check("AI: refused, nothing changes", not any(x["ok"] for x in bad) and g() == kept, [x.get("error", {}).get("message") for x in bad])

    print("PASS" if not R.fails else "FAIL: " + ", ".join(R.fails), flush=True)
    return 0 if not R.fails else 1


if __name__ == "__main__":
    sys.exit(main())
