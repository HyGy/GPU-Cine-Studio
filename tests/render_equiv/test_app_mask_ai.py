#!/usr/bin/env python3
"""The AI tools of the object mask, in the running app: add_mask_point, track_object_mask,
set_object_mask (with small models: the object is whatever is bright).

Run through tests/render_equiv/run_app.sh (RE_TEST_SCRIPT).
"""
import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ai_fixture as F  # noqa: E402
from clip_common import GcsApi, R, T  # noqa: E402
from test_app_grade_keyframes import CL, ready, undo_count  # noqa: E402
import test_app_mask_track as B  # noqa: E402

check, wait_until, P, J = R.check, R.wait_until, R.P, json.dumps
W, H, START, OFF = B.W, B.H, B.START, B.OFF


def main():
    B.movie()
    api = GcsApi(timeout=120)
    wait_until(lambda: api.eval(f"!!(editingWorkspaceLoader.item && {P})") is True, 60, "workspace")
    T.load_fixture(api, "mask_ai", B.edit)
    ready(api)
    srv = F.Files()
    runtimes = F.real_runtimes(srv, B.LIBS)
    ids = [r["id"] for r in runtimes]
    F.set_list(api, runtimes, [F.tracking_model(srv, "sam21-tiny", ids), F.edge_model(srv, "vitmatte-small", ids)])
    grade = {"nodes": [{"id": "n1", "type": "corrector", "enabled": True, "params": {"gain-master": 0}}, {"id": "n2", "type": "corrector", "enabled": True, "params": {}}]}
    api.exec(f"{P}.setClipGrade('c3', {J(dict(grade, type='grade', id='g', enabled=True))}, 'setup'); return true;"); ready(api)

    def tool(name, **a):
        r = api.tool(name, dict({"clipId": "c3", "nodeId": "n1"}, **a), source="ai", client="claude")
        ready(api)
        return r
    code = lambda r: (r.get("error") or {}).get("code")  # noqa: E731
    last = lambda: (lambda e: (e["label"], e["source"]))(api.eval(f"{P}.undoHistory.undoEntries()")[-1])  # noqa: E731
    x, y = B.centre(OFF + 1.2)
    at = {"x": x / W, "y": y / H, "time_s": START + 1.2}
    r = tool("add_mask_point", **at)
    check("without a model: said", code(r) == "invalid_argument" and "model" in r["error"]["message"], r)
    for m in ("sam21-tiny", "vitmatte-small"):
        api.exec(f"AiModels.download('{m}'); return true;")
        F.wait_state(api, m, "ready", "failed")

    # (the Colour tab is not open: the tools do not need it)
    u = undo_count(api)
    r = tool("add_mask_point", **at)
    f = r.get("found") or {}
    check("a click: the object's box, one AI step", r["ok"] and abs(f["x"] + f["w"] / 2 - x / W) < 0.01 and abs(f["w"] * W - 2 * B.RADIUS) < 8
          and len(r["points"]) == 1 and undo_count(api) == u + 1 and last()[1] == "ai", {"r": r, "step": last()})
    r = tool("add_mask_point", x=(x - 12) / W, y=y / H, time_s=START + 1.2, add=False)
    check("a part that is too much", r["ok"] and r["found"]["w"] < f["w"] * 0.75 and [p["add"] for p in r["points"]] == [True, False], r)
    r = tool("add_mask_point", remove=1, time_s=START + 1.2)
    check("that point taken away again", r["ok"] and abs(r["found"]["w"] - f["w"]) < 0.01 and len(r["points"]) == 1, r)

    u = undo_count(api)
    r = tool("track_object_mask", time_s=START + 1.2, wait_s=0)
    n = 0
    check("it answers at once when it need not wait", r["ok"] and r.get("working") is True and r["stage"] == "tracking", r)
    while r.get("working") and n < 60:
        r = tool("track_object_mask", action="status", wait_s=5)
        n += 1
    check("followed both ways, one AI step", r["ok"] and r["frames"] > 60 and [(round(p["from_s"], 1), round(p["to_s"], 1)) for p in r["masked"]] == [(START, START + 6.0)]
          and undo_count(api) == u + 1 and last()[1] == "ai", {"r": r, "step": last()})
    # nobody asks again: it still ends in the grade
    tool("set_object_mask", clear=True)
    tool("add_mask_point", **at)
    tool("track_object_mask", time_s=START + 1.2, direction="forward", wait_s=0)
    wait_until(lambda: api.eval(f"{CL}.maskTask.tracking") is False, 90, "the end of the tracking"); ready(api)
    r = tool("set_object_mask")
    check("nobody waited: the track is there all the same", r["ok"] and r["masked"][0]["to_s"] > START + 2.9 and last()[1] == "ai", r)

    r = tool("set_object_mask", grow=10, soft=20, invert=True, fine=True)
    check("the edge, inverted, fine", (r["grow"], r["soft"], r["invert"], r["fine"]) == (10, 20, True, True), r)
    r = tool("track_object_mask", action="status", wait_s=90)
    check("waiting for the fine edges", r["ok"] and not r.get("working") and not r.get("edgesMissing") and not tool("set_object_mask").get("edgesMissing"), r)
    g = tool("get_clip")["clip"]["grade"] if "clip" in tool("get_clip") else api.eval(f"{P}.clipGrade('c3')")
    r = api.tool("set_clip_grade", {"clipId": "c3", "grade": {"nodes": g["nodes"]}}, source="ai", client="claude"); ready(api)
    check("a grade with a mask can be sent back", r["ok"], {"error": r.get("error")})
    g["nodes"][0]["params"]["objectMask"]["layers"][0]["fine"] = "/etc/passwd"
    r = api.tool("set_clip_grade", {"clipId": "c3", "grade": {"nodes": g["nodes"]}}, source="ai", client="claude"); ready(api)
    check("but no other file in it", code(r) == "invalid_argument", r)

    bad = [code(tool(n, **a)) for n, a in (("add_mask_point", dict(at, nodeId="n9")), ("add_mask_point", dict(at, clipId="nope")), ("add_mask_point", dict(at, time_s=2.0)),
                                           ("add_mask_point", {"x": 0.5}), ("track_object_mask", {"nodeId": "n2"}), ("track_object_mask", {"action": "stop"}),
                                           ("set_object_mask", {"nodeId": "n2", "grow": 5}))]
    check("what does not fit is refused", bad == ["not_found", "invalid_argument", "invalid_argument", "invalid_argument", "invalid_argument", "conflict", "invalid_argument"], {"codes": bad})
    before = api.eval(f"{P}.clipGrade('c3')")
    no = api.eval(f"(function() {{ var r = {P}.findClipRowById('c3'); return {P}.clipsModel.get(r).trackId }})()")
    r = api.tool("set_track", {"trackId": no, "locked": True}, source="ai", client="claude"); ready(api)
    check("(the track is locked)", r["ok"] and api.eval(f"{P}.isClipLocked('c3')") is True, {"r": r, "track": no})
    codes = [code(tool("add_mask_point", **at)), code(tool("track_object_mask", time_s=START + 1.2)), code(tool("set_object_mask", grow=1)), code(tool("set_object_mask", clear=True))]
    check("a locked track is locked", codes == ["track_locked"] * 4 and api.eval(f"{P}.clipGrade('c3')") == before, {"codes": codes, "track": no})

    print("PASS" if not R.fails else "FAIL: " + ", ".join(R.fails), flush=True)
    return 0 if not R.fails else 1


if __name__ == "__main__":
    sys.exit(main())
