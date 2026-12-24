#!/usr/bin/env python3
"""A timeline of another project as a clip: linked from the window, saved as a
link, the question when the other project is saved, a moved project file and
"Locate...", what is refused. The other project's file is never written.

Run through tests/render_equiv/run_app.sh (RE_TEST_SCRIPT).
"""
import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import test_app_render as R  # noqa: E402
import test_app_timeline_file as F  # noqa: E402
import test_app_timelines as T  # noqa: E402
from clip_common import snap  # noqa: E402
from gcs_api import GcsApi, settle  # noqa: E402
from test_app_push import find_js  # noqa: E402

check, wait_until, P, E = R.check, R.wait_until, R.P, R.E
S = "root.timelineStoreRef"
D = "root.linkDialog"
J = json.dumps
Q = "linkedChangedDialog"


def read(path):
    with open(path) as f:
        return json.load(f)


def write(path, proj):
    """As the program saves: a new file takes the old one's place."""
    with open(path + ".new", "w") as f:
        json.dump(proj, f, indent=2)
    os.replace(path + ".new", path)


def clips(api):
    return sorted([[c["trackId"], c.get("timelineRef") or c["itemName"], round(c["startTime"], 3), round(c["durationSeconds"], 3)]
                   for c in api.eval(f"{P}.clipsArray()")])


def worst(a, b):
    return max(int(abs(x - y).max()) for x, y in zip(a, b))


def link(api):
    return api.eval(f"{S}.linkRows()")


def ready(api):
    settle(f"{E}.previewSettled()", 30)


def add_tail(path, name, length):
    """Another clip at the end of the other project's first timeline."""
    proj = read(path)
    cs = proj["timelines"]["items"][0]["state"]["clips"]
    end = max(c["startTime"] + c["durationSeconds"] for c in cs)
    cs.append(T.clip("t%d" % len(cs), "V1", name, end, length))
    write(path, proj)


def main():
    api = GcsApi(timeout=90)
    wait_until(lambda: api.eval(f"!!(editingWorkspaceLoader.item && {P})") is True, 60, "workspace")
    G = 0 if api.eval(f"{E}.glMode") else 110

    # --- the other project, as it looks there
    intro, _, _ = T.load_fixture(api, "links/intro")
    times = [0.52, 3.52, 8.0]
    want = F.pictures(api, "li", times)
    bars = F.pictures(api, "lb", [4.0])[0]
    length = api.eval(f"{P}.contentEndSeconds")
    other = read(intro)

    # --- this project: "Short" has one clip, right behind where the link will be
    path, _, _ = T.make_project(os.path.join(R.WORK, "links/film"))
    proj = read(path)
    proj["timelines"]["active"] = "tl2"
    proj["timelines"]["items"][1]["state"]["clips"] = [T.clip("s1", "V1", "full.mp4", length, 4.0)]
    write(path, proj)
    F.open_project(api, path, 2)

    api.exec(f"{D}.load({J(path)}); return true;")
    own = api.eval(f"[{D}.error, {D}.chosen]")
    api.exec(f"{D}.load({J(intro)}); return true;"); api.wait_for(f"{D}.visible"); settle()
    snap("link_window.png")
    rows = api.eval(f"{D}.rows")
    api.exec(f"{D}.accept(); return true;"); settle()
    row = link(api)
    check("linked from the window; the open project itself is refused", "open project" in own[0] and own[1] == ""
          and [r["name"] for r in rows] == ["Timeline 1", "Short"] and api.eval(f"{D}.visible") is False
          and len(row) == 1 and row[0]["id"] == "lnk1" and row[0]["problem"] == "" and abs(row[0]["length"] - length) < 0.01, {"own": own, "row": row})
    ref = api.eval("Backend.projectBinModel.indexFromItemId('timeline:lnk1').valid")
    check("it is in the Timelines tab, not among the project's own", ref is True and api.eval(f"{S}.order") == ["tl1", "tl2"], {"row": ref})

    tabs = find_js("o.objectName===" + J("binTabs"))
    api.exec(f"{tabs}.currentIndex = 2; return true;"); settle()
    snap("link_bin.png")

    # --- placed, seen, saved
    r = api.tool("add_clip", {"timelineId": "lnk1", "trackId": "V1", "start_s": 0}, source="ai", client="claude")
    ready(api)
    placed = clips(api)
    check("placed as a clip with its whole length", ["V1", "lnk1", 0, length] in placed and ["A1", "lnk1", 0, length] in placed
          and ["V1", "full.mp4", length, 4] in placed, {"reply": r, "clips": placed})
    got = F.pictures(api, "lg", times)
    check("the picture is the one the other project shows", worst(want, got) <= G,
          {"max": worst(want, got)})
    n = api.eval(f"root.getTimelineClipsForRender().filter(function(c){{return c.nestedClips.length > 0}}).length")
    api.exec("root.saveProject(); return true;"); settle()
    tl = read(path)["timelines"]
    check("saved as a link, without its content", [i["id"] for i in tl["items"]] == ["tl1", "tl2"] and len(tl["linked"]) == 1 and n >= 1
          and tl["linked"][0]["project"] == intro and tl["linked"][0]["projectRel"] == "../intro/tl.gpucs", {"linked": tl.get("linked")})

    # --- read-only, in use, size
    refused = [api.eval(f"{S}.{c}") for c in ("switchTo('lnk1', null)", "rename('lnk1', 'x')", "remove('lnk1')", "duplicate('lnk1')", "removeLink('lnk1')")]
    t = api.tool("set_timeline_settings", {"timelineId": "tl2", "width": 1280, "height": 720, "connected": True}, source="ai", client="claude")
    check("it cannot be opened, renamed, deleted or resized here", all(x["ok"] is False for x in refused) and "Short" in refused[4]["message"]
          and not t.get("ok") and "another project" in json.dumps(t), {"refused": refused, "size": t})

    out = os.path.join(R.WORK, "links/with_link.gpucst")
    w = api.eval(f"Backend.exportTimelineFile({J(out)}, {S}.timelineFileData(), ['tl2'], true)")
    r = api.eval(f"(function(){{var r=Backend.readTimelines({J(out)}); return [r.ok, r.error, r.rows]}})()")
    check("a timeline file takes the linked timeline along as one of its own", w["ok"] is True and r[0] is True
          and sorted((x["name"], x["inner"]) for x in r[2]) == [("Short", False), ("Timeline 1", True)], {"write": w, "read": r})

    # --- the other project is saved, longer: nothing happens before the answer
    add_tail(intro, "bars.mp4", 2.0)
    api.wait_for(f"{Q}.visible", 15)
    settle()
    snap("link_changed.png")
    check("the other project changed: a question, nothing moved yet", clips(api) == placed and api.eval(f"{Q}.list")[0]["name"] == "Timeline 1"
          and link(api)[0]["newer"] is True, {"clips": clips(api)})
    api.exec(f"{Q}.close(); root.loadLinkedTimelines({Q}.list.map(function(x) {{ return x.id }})); return true;"); ready(api)
    longer = clips(api)
    check("Load Now: the clip has the new length, what is behind it moved", ["V1", "lnk1", 0, length + 2] in longer
          and ["V1", "full.mp4", length + 2, 4] in longer and link(api)[0]["newer"] is False, {"clips": longer})
    got = F.pictures(api, "lt", [length + 1])[0]
    check("... and its new end is seen", worst([got], [bars]) <= G, {"max": worst([got], [bars])})
    label = api.eval(f"{P}.undoHistory.undoLabel")
    T.steps(api, "undo", 1); back = clips(api)
    T.steps(api, "redo", 1)
    check("one undo step", back == placed and clips(api) == longer, {"label": label, "undone": back})

    # --- Later, and the next opening
    api.exec("root.saveProject(); return true;"); settle()
    add_tail(intro, "rot.mp4", 1.0)
    api.wait_for(f"{Q}.visible", 15)
    api.exec(f"{Q}.close(); return true;"); settle()
    check("Later: as it was, marked", clips(api) == longer and link(api)[0]["newer"] is True, {"link": link(api)})
    F.open_project(api, path, 2)
    api.wait_for(f"{S}.linksFollowed", 30); ready(api)
    opened = clips(api)
    told = api.eval(f"[{S}.linksChangedAtOpen, root.mediaStatusText]")
    check("at the next opening the new version is shown and said", ["V1", "lnk1", 0, length + 3] in opened
          and told[0] == ["Timeline 1"] and "Timeline 1" in told[1], {"clips": opened, "told": told})
    api.exec("root.saveProject(); return true;"); settle()

    # --- the project file is moved away, then located
    away = os.path.join(os.path.dirname(os.path.dirname(intro)), "moved")
    os.makedirs(away, exist_ok=True)
    moved = os.path.join(away, "tl.gpucs")
    os.replace(intro, moved)
    api.wait_for(f"{S}.linkRows()[0].problem !== ''", 15); ready(api)
    rs = find_js("o.warnMissingMedia")
    api.exec("root.currentWorkspace = 'Render'; return true;"); settle()
    wait_until(lambda: api.eval(f"{rs} !== null"), 15, "render page")
    warn = api.eval(f"(function(){{var r={rs}; if (!r) return null; var a=r.warnMissingMedia('/nonexistent/out.mp4'), d=r.missingDialog;"
                    " var l=d.linked; d.visible=false; return [a, l];})()")
    api.exec("root.currentWorkspace = 'Editing'; return true;"); settle()
    check("moved away: the clip stays, marked; asked before a render", clips(api) == opened and api.eval(f"{S}.nestedName('lnk1')") == ""
          and api.eval(f"{S}.missingLinkOf('lnk1')") == "lnk1" and warn == [True, [{"id": "lnk1", "name": "Timeline 1"}]], {"link": link(api), "warn": warn})
    snap("link_missing.png")
    r = api.tool("list_timelines", {}, source="ai", client="claude")
    check("list_timelines tells about it", len(r["timelines"]) == 2 and r["linked"][0]["id"] == "lnk1" and "not found" in r["linked"][0]["problem"], {"reply": r})
    api.exec("root.saveProject(); return true;"); settle()
    F.open_project(api, path, 2); ready(api)
    check("missing also after saving and opening", clips(api) == opened and link(api)[0]["name"] == "Timeline 1" and link(api)[0]["problem"] != "", {"link": link(api)})
    api.exec(f"{D}.linkId = 'lnk1'; {D}.load({J(moved)}); return true;"); api.wait_for(f"{D}.visible")
    api.exec(f"{D}.accept(); return true;"); ready(api)
    got = F.pictures(api, "lm", times)
    check("Locate: found again, same clips, same picture", clips(api) == opened and link(api)[0]["problem"] == ""
          and worst(want, got) <= G, {"link": link(api), "clips": clips(api)})

    # --- the timeline is gone from it, and comes back
    now = read(moved)
    gone = json.loads(json.dumps(now))
    gone["timelines"]["items"] = gone["timelines"]["items"][1:]
    gone["timelines"]["active"] = "tl2"
    write(moved, gone)
    api.wait_for(f"{S}.linkRows()[0].problem !== ''", 15)
    why = link(api)[0]["problem"]
    write(moved, now)
    api.wait_for(f"{S}.linkRows()[0].problem === ''", 15); ready(api)
    check("a deleted timeline is missing too, and back when it is there again", "no longer" in why and clips(api) == opened, {"why": why})

    # --- circles, removing
    here = read(moved)
    here["timelines"]["linked"] = [{"id": "lnk1", "project": path, "timelineId": "tl2"}]
    here["timelines"]["items"][1]["state"]["clips"] = [T.clip("x", "V1", "", 0, 2, itemPath="", sourceItemId="", clipKind="timeline",
                                                             timelineRef="lnk1", nestedLength=2)]
    write(moved, here); settle()
    r = api.eval(f"{S}.addLink({J(moved)}, 'tl2')")
    check("two projects cannot contain each other", r["ok"] is False and "contain each other" in r["message"] and len(link(api)) == 1, {"reply": r})
    api.exec(f"{P}.deleteClipsById({P}.clipsArray().filter(function(c) {{ return c.timelineRef }}).map(function(c) {{ return c.clipId }}), true); return true;"); settle()
    r = api.eval(f"{S}.removeLink('lnk1')")
    api.exec("root.saveProject(); return true;"); settle()
    check("an unused link can be removed", r["ok"] is True and link(api) == [] and "linked" not in read(path)["timelines"], {"reply": r, "clips": clips(api)})
    check("the other project's file was never written", read(moved) == here and other["timelines"]["items"][1] == now["timelines"]["items"][1], {})

    print("PASS" if not R.fails else "FAIL: " + ", ".join(R.fails), flush=True)
    return 0 if not R.fails else 1


if __name__ == "__main__":
    sys.exit(main())
