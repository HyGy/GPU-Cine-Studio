#!/usr/bin/env python3
"""A timeline as a clip in the project's data: it loads, shows the inner
picture, splits, undoes and saves; a used timeline is not deleted; circles and
other sizes are refused; connected timelines change size together.

Run through tests/render_equiv/run_app.sh (RE_TEST_SCRIPT).
"""
import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import numpy as np  # noqa: E402
import test_app_render as R  # noqa: E402
import test_app_timelines as T  # noqa: E402
from test_app_colour_tab import canvas_frame  # noqa: E402
from clip_common import seek  # noqa: E402
from gcs_api import GcsApi, settle  # noqa: E402

check, wait_until, P, E = R.check, R.wait_until, R.P, R.E
S = "root.timelineStoreRef"
J = json.dumps


def nested_pair(length):
    base = dict(itemPath="", sourceItemId="", clipKind="timeline", timelineRef="tl1", nestedLength=length)
    return [T.clip("nv", "V1", "Timeline 1", 1.0, length, link="na", group="gn", **base),
            T.clip("na", "A1", "Timeline 1", 1.0, length, link="nv", group="gn", vid=False, **base)]


def edit(text):
    """tl2 becomes: one second of nothing, then the whole of tl1; same canvas."""
    proj = json.loads(text)
    a, b = proj["timelines"]["items"]
    length = max(c["startTime"] + c["durationSeconds"] for c in a["state"]["clips"])
    b["settings"] = json.loads(json.dumps(a["settings"]))
    b["state"]["clips"] = nested_pair(length)
    return json.dumps(proj, indent=2)


def shot(api, s, name):
    seek(api, s)
    return canvas_frame(api, "nested_" + name + ".rgba").astype(int)


def refs(api):
    return [[c.get("timelineRef"), round(c["sourceOffset"], 3), round(c["durationSeconds"], 3), c["trackId"]]
            for c in sorted(api.eval(f"{P}.clipsArray()"), key=lambda c: (c["trackId"], c["startTime"]))]


def main():
    api = GcsApi(timeout=90)
    wait_until(lambda: api.eval(f"!!(editingWorkspaceLoader.item && {P})") is True, 60, "workspace")
    path, n1, _ = T.load_fixture(api, "nestedrules", edit)
    length = api.eval(f"{P}.contentEndSeconds")
    want = {s: shot(api, s, f"in_{s}") for s in (0.52, 3.52, 8.0)}

    # --- the clip list and the picture
    T.switch(api, "tl2", 2)
    settle(f"{E}.previewSettled()", 30)
    diff = {s: int(np.abs(shot(api, s + 1.0, f"out_{s}") - px).max()) for s, px in want.items()}
    check("the nested clip shows the inner timeline", max(diff.values()) <= (0 if api.eval(f"{E}.glMode") else 110), {"max diff": diff})
    r = api.eval("root.getTimelineClipsForRender()")
    other = api.eval("root.getTimelineClipsForRender('tl2')")
    check("the export gets the inner clips too", len(r) == 2 and len(r[0]["nestedClips"]) == n1
          and [len(c["nestedClips"]) for c in other] == [n1, n1], {"rows": len(r)})

    # --- split, undo, save, open again
    before = refs(api)
    seek(api, 3.0)
    api.exec(f"{P}.selectOnly('nv'); {P}.splitAtPlayhead(); return true;"); settle()
    check("split keeps the timeline on both halves", refs(api) == [
        ["tl1", 0, 2.0, "A1"], ["tl1", 2.0, round(length - 2, 3), "A1"],
        ["tl1", 0, 2.0, "V1"], ["tl1", 2.0, round(length - 2, 3), "V1"]], {"refs": refs(api)})
    T.steps(api, "undo", 1)
    check("undo gives the one clip back", refs(api) == before, {"refs": refs(api)})
    T.steps(api, "redo", 1)
    api.exec("root.saveProject(); return true;"); settle()
    with open(path) as f:
        saved = json.load(f)["timelines"]["items"][1]["state"]["clips"]
    check("saved with the timeline and its length", len(saved) == 4
          and all(c["timelineRef"] == "tl1" and abs(c["nestedLength"] - length) < 1e-6 and "nestedClips" not in c for c in saved),
          {"saved": saved[:1]})
    T.steps(api, "undo", 1)

    # --- rules
    r = api.tool("delete_timeline", {"timelineId": "tl1"}, source="ai", client="claude")
    check("a used timeline is not deleted, and it says where it is used", not r.get("ok")
          and "Short" in json.dumps(r) and api.eval(f"{S}.order.length") == 2, {"reply": r})
    c = api.eval(f"[{S}.nestingCheck('tl1','tl2'), {S}.nestingCheck('tl2','tl2'), {S}.nestingCheck('tl2','tl1')]")
    check("circles are refused, a second use is not", [x["ok"] for x in c] == [False, False, True], {"checks": c})

    r = api.tool("set_timeline_settings", {"timelineId": "tl1", "width": 1280, "height": 720}, source="ai", client="claude")
    check("a new size asks about the connected timelines", not r.get("ok") and "connected" in json.dumps(r), {"reply": r})
    sizes = f"{S}.order.map(function(i) {{ return String({S}.nestingCheck('tl2','tl1').ok) + {S}.items.get(i).settings.width }})"
    old = api.eval(sizes)
    r = api.tool("set_timeline_settings", {"timelineId": "tl1", "width": 1280, "height": 720, "connected": True, "rescale": True},
                 source="ai", client="claude")
    settle(f"{E}.previewSettled()", 30)
    check("connected: true changes both, and they still fit together", r.get("ok") and api.eval(sizes) == ["true1280", "true1280"],
          {"before": old, "after": api.eval(sizes), "reply": r})
    T.wait_canvas(api, 1280, 720)

    print("PASS" if not R.fails else "FAIL: " + ", ".join(R.fails), flush=True)
    return 0 if not R.fails else 1


if __name__ == "__main__":
    sys.exit(main())
