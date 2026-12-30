#!/usr/bin/env python3
"""The AI tools of the objects, in the running app: list_objects, add_object_point, track_object,
change_object, set_object_mask, follow_object (with small models: the object is whatever is bright).

Run through tests/render_equiv/run_app.sh (RE_TEST_SCRIPT).
"""
import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ai_fixture as F  # noqa: E402
from clip_common import GcsApi, R, T  # noqa: E402
from test_app_grade_keyframes import ready, undo_count  # noqa: E402
import test_app_mask_track as B  # noqa: E402
from test_app_title_follow import edit  # noqa: E402

check, wait_until, P, J = R.check, R.wait_until, R.P, json.dumps
W, H, START, OFF = B.W, B.H, B.START, B.OFF


def main():
    B.movie()
    api = GcsApi(timeout=120)
    wait_until(lambda: api.eval(f"!!(editingWorkspaceLoader.item && {P})") is True, 60, "workspace")
    T.load_fixture(api, "mask_ai", edit)
    ready(api)
    srv = F.Files()
    runtimes = F.real_runtimes(srv, B.LIBS)
    ids = [r["id"] for r in runtimes]
    F.set_list(api, runtimes, [F.tracking_model(srv, "sam21-tiny", ids), F.edge_model(srv, "vitmatte-small", ids)])
    api.exec(f"Backend.projectBinModel.addFile({J(B.MOVIE)}); return true;")
    wait_until(lambda: api.eval(f"Backend.projectBinModel.itemIdForPath({J(B.MOVIE)})") != "", 30, "import")
    item = api.eval(f"Backend.projectBinModel.itemIdForPath({J(B.MOVIE)})")
    wait_until(lambda: "25" in str(api.eval(f"Backend.projectBinModel.getItemMetadata({J(item)}).frameRate")), 60, "metadata")
    grade = {"nodes": [{"id": "n1", "type": "corrector", "enabled": True, "params": {"gain-master": 0}}, {"id": "n2", "type": "corrector", "enabled": True, "params": {}}]}
    api.exec(f"{P}.setClipGrade('c3', {J(dict(grade, type='grade', id='g', enabled=True))}, 'setup'); return true;"); ready(api)

    def tool(which, **a):
        r = api.tool(which, a, source="ai", client="claude")
        ready(api)
        return r
    code = lambda r: (r.get("error") or {}).get("code")  # noqa: E731
    last = lambda: (lambda e: (e["label"], e["source"]))(api.eval(f"{P}.undoHistory.undoEntries()")[-1])  # noqa: E731
    parts = lambda r: [(round(p["from_s"], 1), round(p["to_s"], 1)) for p in r["tracked"]]  # noqa: E731
    x, y = B.centre(1.6)
    at = {"x": x / W, "y": y / H, "time_s": 1.6}
    r = tool("add_object_point", itemId=item, **at)
    check("without a model: said, no empty object is left", code(r) == "invalid_argument" and "model" in r["error"]["message"] and tool("list_objects")["objects"] == [], r)
    for m in ("sam21-tiny", "vitmatte-small"):
        api.exec(f"AiModels.download('{m}'); return true;")
        F.wait_state(api, m, "ready", "failed")

    # (Logging is not open: the tools do not need it)
    u = undo_count(api)
    r = tool("add_object_point", itemId=item, name="Ball", **at)
    f, oid = r.get("found") or {}, r.get("objectId")
    check("a click: a new object with its box, no step of the timeline", r["ok"] and r["name"] == "Ball" and abs(f["x"] + f["w"] / 2 - x / W) < 0.01 and abs(f["w"] * W - 2 * B.RADIUS) < 8
          and len(r["points"]) == 1 and undo_count(api) == u, r)
    r = tool("add_object_point", objectId=oid, x=(x - 12) / W, y=y / H, time_s=1.6, add=False)
    check("a part that is too much", r["ok"] and r["found"]["w"] < f["w"] * 0.75 and [p["add"] for p in r["points"]] == [True, False], r)
    r = tool("add_object_point", objectId=oid, remove=1)
    check("that point taken away again", r["ok"] and abs(r["found"]["w"] - f["w"]) < 0.01 and len(r["points"]) == 1, r)

    r = tool("track_object", objectId=oid, from_s=1.2, to_s=2.0, wait_s=0)
    n = 0
    check("it answers at once when it need not wait", r["ok"] and r.get("working") is True and r["stage"] == "tracking", r)
    busy = [code(tool("change_object", objectId=oid, name="X")), code(tool("track_object", objectId=oid))]
    while r.get("working") and n < 60:
        r = tool("track_object", action="status", wait_s=5)
        n += 1
    check("only the part that was asked for", r["ok"] and r["frames"] >= 18 and parts(r) == [(1.2, 2.0)], r)
    check("(meanwhile it was busy)", busy == ["busy", "busy"], {"codes": busy})
    tool("track_object", objectId=oid, wait_s=0)
    wait_until(lambda: api.eval("root.objectTask.working") is False, 90, "the end of the tracking"); ready(api)
    r = tool("list_objects", itemId=item)["objects"][0]
    check("nobody waited: the rest is there all the same", parts(r) == [(0.0, 6.4)] and r["usedBy"] == [], r)

    # ---- used by a node and by a title
    r = tool("set_object_mask", clipId="c3", nodeId="n1", objectId=oid, grow=10, soft=20, invert=True)
    check("a node uses it: its edge, inverted, where it has a mask; one AI step", r["ok"] and (r["grow"], r["soft"], r["invert"], r["fine"]) == (10, 20, True, True) and r["name"] == "Ball"
          and [(round(p["from_s"], 1), round(p["to_s"], 1)) for p in r["masked"]] == [(START, START + 6.0)] and undo_count(api) == u + 1 and last()[1] == "ai", {"r": r, "step": last()})
    r = tool("set_object_mask", clipId="c3", nodeId="n1")
    check("only asked: nothing is changed", r["ok"] and r["changed"] is False and r["objectId"] == oid and undo_count(api) == u + 1, r)
    r = tool("follow_object", clipId="c4", objectId=oid, time_s=8.4, size=True)
    check("a title follows it, one AI step", r["ok"] and r["objectId"] == oid and r["size"] is True and abs(r["at_s"] - 1.8) < 0.03 and undo_count(api) == u + 2 and last()[1] == "ai", {"r": r, "step": last()})
    r = tool("follow_object", clipId="c4", even=50)
    check("changed: the frame it stands on stays", r["ok"] and (r["even"], r["size"]) == (50, True) and abs(r["at_s"] - 1.8) < 0.03, r)
    r = tool("list_objects")["objects"][0]
    check("both are listed as users", len(r["usedBy"]) == 2 and any(s.startswith("title") for s in r["usedBy"]), r)

    r = tool("change_object", objectId=oid, name="Red ball", colour="#ff0000", fine=True)
    check("renamed, coloured, fine edges on", r["ok"] and (r["name"], r["colour"], r["fine"]) == ("Red ball", "#ff0000", True), r)
    r = tool("track_object", action="status", wait_s=90)
    check("waiting for the fine edges", r["ok"] and not r.get("working") and not r.get("edgesMissing"), r)
    g = api.eval(f"{P}.clipGrade('c3')")
    r = tool("set_clip_grade", clipId="c3", grade={"nodes": g["nodes"]})
    check("a grade with an object can be sent back", r["ok"], {"error": r.get("error")})
    g["nodes"][0]["params"]["objectMask"]["layers"] = [{"file": "/etc/passwd"}]
    r = tool("set_clip_grade", clipId="c3", grade={"nodes": g["nodes"]})
    check("but no file in it", code(r) == "invalid_argument", r)

    other = next(c["clipId"] for c in api.eval(f"{P}.clipsArray()") if c["hasVideo"] and not c["clipKind"] and "ball" not in c["itemPath"])
    bad = [code(tool(n, **a)) for n, a in (
        ("add_object_point", dict(at, itemId="nope")), ("add_object_point", dict(at, objectId="nope")), ("add_object_point", dict(at, itemId=item, time_s=99)), ("add_object_point", {"itemId": item, "x": 0.5}),
        ("track_object", {"objectId": "nope"}), ("track_object", {}), ("track_object", {"action": "stop"}), ("change_object", {"objectId": oid, "delete": True}), ("change_object", {"objectId": oid, "colour": "red"}),
        ("set_object_mask", {"clipId": "c3", "nodeId": "n9", "objectId": oid}), ("set_object_mask", {"clipId": "c3", "nodeId": "n2", "grow": 5}), ("follow_object", {"clipId": "c3", "objectId": oid}),
        ("follow_object", {"clipId": "c4", "objectId": "nope"}))]
    check("what does not fit is refused", bad == ["not_found", "not_found", "invalid_argument", "invalid_argument", "not_found", "invalid_argument", "conflict", "conflict", "invalid_argument",
                                                  "not_found", "not_found", "invalid_argument", "invalid_argument"], {"codes": bad})
    check("(another recording's clip)", code(tool("set_object_mask", clipId=other, nodeId="n1", objectId=oid)) == "not_found", {"clip": other})

    r = tool("follow_object", clipId="c4", convert=True)
    e = next(e for e in api.eval(f"{P}.clipEffects('c4')") if e["type"] == "transform")
    check("made to keyframes", r["ok"] and r["objectId"] == "" and "follow" not in e and len(e["params"]["fposx"]["kf"]) > 1, r)
    tool("undo")
    r = tool("follow_object", clipId="c4", stop=True)
    check("stopped", r["ok"] and r["objectId"] == "" and not any(e.get("follow") for e in api.eval(f"{P}.clipEffects('c4')")), r)
    r = tool("set_object_mask", clipId="c3", nodeId="n1", clear=True)
    check("taken off the node, the object stays", r["ok"] and r["objectId"] == "" and len(tool("list_objects")["objects"]) == 1, r)

    before = api.eval(f"{P}.clipGrade('c3')")
    track = {c["clipId"]: c["trackId"] for c in api.eval(f"{P}.clipsArray()")}
    for c in ("c3", "c4"):
        tool("set_track", trackId=track[c], locked=True)
    codes = [code(tool("set_object_mask", clipId="c3", nodeId="n1", objectId=oid)), code(tool("follow_object", clipId="c4", objectId=oid, time_s=8.4))]
    check("a locked track is locked", codes == ["track_locked"] * 2 and api.eval(f"{P}.clipGrade('c3')") == before, {"codes": codes})
    r = tool("change_object", objectId=oid, delete=True)
    check("not used any more: deleted", r["ok"] and r["deleted"] is True and tool("list_objects")["objects"] == [], r)

    print("PASS" if not R.fails else "FAIL: " + ", ".join(R.fails), flush=True)
    return 0 if not R.fails else 1


if __name__ == "__main__":
    sys.exit(main())
