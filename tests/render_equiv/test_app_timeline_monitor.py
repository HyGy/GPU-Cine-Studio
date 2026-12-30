#!/usr/bin/env python3
"""A timeline in the clip monitors (Editing and Logging), own and of another
project: picture, playing, In / Out placed on the timeline, Clip Information,
following a change; the reduced preview size inside a nested timeline; the
"switching" mark that has to go out again.

Run through tests/render_equiv/run_app.sh (RE_TEST_SCRIPT).
"""
import json
import os
import sys
import time

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import test_app_linked as L  # noqa: E402
from test_app_linked import F, R, T, GcsApi, find_js, settle, snap  # noqa: E402

from clip_common import xdo  # noqa: E402
from test_app_push import bin_point  # noqa: E402

check, wait_until, P, E, S, J = R.check, R.wait_until, R.P, R.E, L.S, json.dumps
WS = "editingWorkspaceLoader.item"
SM = WS + ".sourceMonitor"


def grab(api, eng, name):
    f = os.path.join(R.WORK, name + ".rgba")
    info = json.loads(api.eval(f"{eng}.grabCanvasFrame({J(f)})"))
    return np.fromfile(f, np.uint8).reshape(info["height"], info["stride"], -1)[:, :info["width"] * 4].reshape(info["height"], info["width"], 4)


def shrunk(a, h, w):
    """a at the size of a reduced preview (whole divisor)."""
    n = a.shape[0] // h
    return a[:h * n, :w * n].reshape(h, n, w, n, 4).mean((1, 3))


def at(api, view, seconds):
    api.exec(f"{view}.seekExact({seconds * 1000}); return true;")
    settle(f"{view}.engine.previewSettled()", 20)


def rows(api, expr):
    return {r["l"]: r["v"] for r in api.eval(expr)}


def play_check(api, view, what):
    api.exec(f"{view}.play(); return true;")
    a = api.eval(f"{view}.position")
    ok = wait_until(lambda: api.eval(f"{view}.playing && {view}.position > {a + 500}") is True, 15, what)
    main = api.eval(f"{E}.playing")
    api.exec(f"{view}.pause(); return true;"); settle(f"{view}.engine.previewSettled()", 20)
    check(what, ok is not False and main is False, {"from": a, "to": api.eval(f"{view}.position")})


def own_context(api, eng, what):
    """All of a timeline's elements draw in one GL context, whatever another monitor has open: with
    two of them pictures were written over before they were drawn, playing began back and forth."""
    api.exec(f"{E}.seek(1000); return true;"); settle(f"{E}.previewSettled()", 20)
    api.exec(f"{eng}.seek(3520); return true;"); settle(f"{eng}.previewSettled()", 20)
    n = api.eval(f"{eng}.glContextsForTests()")
    check(what, n == 1 or (n == 0 and not api.eval(f"{E}.glMode")), {"GL contexts": n})


def main():
    api = GcsApi(timeout=90)
    wait_until(lambda: api.eval(f"!!({WS} && {P})") is True, 60, "workspace")
    gl = api.eval(f"{E}.glMode")

    intro, _, _ = T.load_fixture(api, "mon/intro")
    api.exec(f"{E}.seek(3520); return true;"); L.ready(api)
    want = grab(api, E, "want")
    length = api.eval(f"{P}.contentEndSeconds")
    path, _, _ = T.make_project(os.path.join(R.WORK, "mon/film"))
    proj = L.read(path)
    proj["timelines"]["active"] = "tl2"
    proj["timelines"]["items"][1]["state"]["clips"] = [T.clip("s1", "V1", "full.mp4", length + 2, 4.0)]
    L.write(path, proj)
    F.open_project(api, path, 2)

    # --- linked from the Timeline menu's window; Logging has it too
    items = api.eval("(function(){var o=[]; for (var i=0;i<timelineMenu.count;i++) o.push(timelineMenu.itemAt(i).text); return o})()")
    check("the Timeline menu has it", "Link Timeline of Another Project..." in items, {"items": items})
    r = api.eval(f"{S}.addLink({J(intro)}, 'tl1')"); settle()
    check("linked", r["ok"] is True, {"reply": r})

    # --- Clip Monitor
    V = find_js("o.objectName===" + J("clipMonitorTimeline"))
    api.exec(f"{WS}.openTimeline('lnk1'); return true;")
    wait_until(lambda: api.eval(f"{V}.playing") is True, 30, "double click plays it")
    api.exec(f"{V}.pause(); return true;"); settle(f"{V}.engine.previewSettled()", 20)
    at(api, V, 3.52)
    got = grab(api, V + ".engine", "mon")
    diff = float(np.abs(got - shrunk(want, *got.shape[:2])).mean())
    check("the picture the other project shows", diff < 6 and got.max() > 60, {"mean": diff, "size": got.shape[:2], "full": want.shape[:2]})
    check("its length and rate", abs(api.eval(f"{V}.duration") - length * 1000) < 60 and api.eval(f"{SM}.sourceFps") == api.eval(f"{S}.rateOf('tl1')"),
          {"ms": api.eval(f"{V}.duration"), "length": length})
    play_check(api, V, "it plays; the open timeline does not meanwhile")
    snap("monitor_linked.png")
    own_context(api, V + ".engine", "a timeline in the Clip Monitor draws in one GL context")

    # --- Clip Information
    api.exec("Backend.selectedProjectBinItemId = 'timeline:lnk1'; return true;"); settle()
    info = rows(api, f"{SM}.timelineRows")
    check("Clip Information of the linked timeline", info.get("Project:") == "tl.gpucs" and info.get("Link:") == "Up to date"
          and info.get("Resolution:") == f"{want.shape[1]}x{want.shape[0]}" and info["Frame Rate:"].endswith("fps") and "frames)" in info["Duration:"]
          and "video" in info["Clips:"] and "video" in info["Tracks:"] and "Project file:" in info and int(info["Source files:"]) > 0, info)
    snap("monitor_info.png")

    # --- In / Out of it onto the timeline
    fps = api.eval(f"{SM}.sourceFps")
    api.exec(f"{SM}.setMarkIn({round(fps)}); {SM}.setMarkOut({round(3 * fps) - 1}); return true;")
    api.exec(f"{E}.seek(0); return true;"); L.ready(api)
    api.exec(f"{P}.activeTrackId = 'V1'; {SM}.insertAtPlayhead(); return true;"); L.ready(api)
    placed = [c for c in api.eval(f"{P}.clipsArray()") if c.get("timelineRef") == "lnk1"]
    check("In / Out of a timeline is placed as that part", len(placed) == 2 and all(abs(c["durationSeconds"] - 2) < 0.03 and abs(c["sourceOffset"] - 1) < 0.03 for c in placed),
          {"clips": [[c["trackId"], c["startTime"], c["durationSeconds"], c["sourceOffset"]] for c in placed]})
    tl = api.tool("get_timeline", {}, source="ai", client="claude")
    flags = [c[5] for t in tl["tracks"] for c in t.get("clips", []) if c[4] == "timeline:lnk1"]
    check("the AI's view does not call it missing", flags == ["V", "A"], {"flags": flags})
    api.exec(f"{P}.selectedClipId = {J(placed[0]['clipId'])}; return true;"); settle()
    sec = rows(api, f"{SM}.info.sections[0].rows")
    check("the clip on the timeline tells the same", sec.get("Project:") == "tl.gpucs" and "Resolution:" in sec, sec)

    # --- the reduced preview reaches the inner timeline
    api.exec(f"{V}.close(); {E}.setPreviewScale(2); return true;"); L.ready(api)
    w = api.eval(f"{E}.nestedStats().widths")
    api.exec(f"{E}.seek(500); return true;"); L.ready(api)
    half = grab(api, E, "half")
    api.exec(f"{E}.setPreviewScale(1); return true;"); L.ready(api)
    w1 = api.eval(f"{E}.nestedStats().widths")
    api.exec(f"{E}.seek(500); return true;"); L.ready(api)
    full = grab(api, E, "full")
    d = float(np.abs(half - shrunk(full, *half.shape[:2])).mean())
    n = want.shape[1]
    check("Half: the inner timeline composites at half size too", len(w) > 0 and set(w) == {n // 2 if gl else n} and set(w1) == {n} and d < 6,
          {"half": w, "full": w1, "mean": d})

    # --- the same clip list twice, also while media is asked for again
    for name, js in (("twice", ""), ("twice, media asked for again", f"{E}.invalidateAssetCache();")):
        api.exec(f"var l = root.getTimelineClipsForRender().map(function(c) {{ return Object.assign({{}}, c, {{ hasTransition: false }}) }});"
                 f" l.push(Object.assign({{}}, l[l.length - 1], {{ clipId: 'x{len(js)}', startTime: 60 }}));"
                 f" {E}.setClips(l); {js} {E}.setClips(l); return true;")
        t, on = time.time(), True
        while on and time.time() - t < 10:
            time.sleep(0.2)
            on = api.eval(f"{E}.reloadingAssets || !{E}.previewSettled()")
        check(f"\"switching\" goes out again: same list {name}", on is False, {})
    api.exec(f"{WS}.updateTimelineEngine(); return true;"); L.ready(api)

    # --- Logging
    api.exec("root.currentWorkspace = 'Logging'; return true;"); settle()
    W = "loggingWorkspaceLoader.item"
    tabs = find_js("o.objectName===" + J("loggingBinTabs"))
    wait_until(lambda: api.eval(f"!!{W} && !!{tabs}") is True, 20, "Logging")
    api.exec(f"{tabs}.currentIndex = 2; return true;"); settle()
    b = find_js("o.objectName===" + J("loggingLinkTimelineButton"))
    api.exec(f"{W}.playTimeline('lnk1'); return true;")
    LV = find_js("o.objectName===" + J("loggingMonitorTimeline"))
    wait_until(lambda: api.eval(f"{LV}.playing") is True, 30, "Logging plays it")
    api.exec(f"{LV}.pause(); return true;"); settle(f"{LV}.engine.previewSettled()", 20)
    at(api, LV, 3.52)
    got = grab(api, LV + ".engine", "log")
    diff = float(np.abs(got - shrunk(want, *got.shape[:2])).mean())
    info = rows(api, f"{W}.timelineRows")
    check("Logging: the button, the picture and the information", api.eval(f"{b}.visible") is True and diff < 6 and info.get("Project:") == "tl.gpucs", {"mean": diff, "info": info})
    snap("logging_linked.png")

    # --- the other project changes, then an own timeline, then a file again
    L.add_tail(intro, "bars.mp4", 2.0)
    api.wait_for(f"{L.Q}.visible", 15)
    api.exec(f"{L.Q}.close(); root.loadLinkedTimelines(['lnk1']); return true;"); settle()
    ok = wait_until(lambda: abs(api.eval(f"{LV}.duration") - (length + 2) * 1000) < 60, 20, "new length")
    check("the monitor follows the new version", ok is not False, {"ms": api.eval(f"{LV}.duration")})
    api.exec("root.currentWorkspace = 'Editing'; return true;"); settle()
    check("a hidden monitor lets its player go", api.eval(f"{LV}.engine === null") is True, {})
    api.exec(f"{SM}.openTimeline('tl2', true); return true;")
    wait_until(lambda: api.eval(f"{V}.playing") is True, 30, "own timeline")
    check("an own timeline plays too, the open one included", api.eval(f"{V}.duration") > 0, {"ms": api.eval(f"{V}.duration")})
    api.exec(f"{SM}.openPath('', {J(os.path.join(R.MEDIA, 'pic.mp4'))}, false); return true;"); settle()
    wait_until(lambda: api.eval(f"{SM}.videoEngine.duration") > 0, 15, "file")
    check("a file after it", api.eval(f"{SM}.timelineId") == "" and api.eval(f"{V}.engine === null") is True, {})
    # clips built while the Clip Monitor has a file
    ids = [c["clipId"] for c in api.eval(f"{P}.clipsArray()")][:2]
    api.exec(f"{P}.deleteClipsById({J(ids)}, true, {{}}); return true;"); settle(f"{E}.previewSettled()", 20)
    api.exec(f"{P}.undo(); return true;"); settle(f"{E}.previewSettled()", 20)
    own_context(api, E, "the timeline too, with a file in the Clip Monitor")
    wait_until(lambda: api.eval(f"{E}.nestedStats().alive") <= 2, 10, "inner timelines freed")
    check("no player is left behind", api.eval(f"{E}.nestedStats().alive") <= 2, api.eval(f"{E}.nestedStats()"))

    # --- with the mouse in the bin: a click shows it, a double click opens it
    def click(name, n):
        x, y = bin_point(api, name)
        xdo("mousemove", "--sync", x, y)
        xdo("click", "--repeat", n, "--delay", 60, 1)
    api.exec(f"{find_js('o.objectName===' + J('binTabs'))}.currentIndex = 2; return true;"); settle()
    was = api.eval(f"{S}.activeId")
    click("Short", 1)
    wait_until(lambda: api.eval(f"{V}.timelineId === 'tl2' && {V}.ready") is True, 20, "a click shows the timeline")
    check("a click shows the timeline paused, the open one stays", api.eval(f"{V}.playing") is False and api.eval(f"{S}.activeId") == was, {"active": was})
    click("Timeline 1", 2)
    wait_until(lambda: api.eval(f"{S}.activeId") == "tl1", 20, "a double click opens it")
    time.sleep(1)       # longer than a double click
    check("a double click opens it and leaves the monitor alone", api.eval(f"{V}.timelineId") == "tl2", {"monitor": api.eval(f"{V}.timelineId")})

    print("PASS" if not R.fails else "FAIL: " + ", ".join(R.fails), flush=True)
    return 0 if not R.fails else 1


if __name__ == "__main__":
    sys.exit(main())
