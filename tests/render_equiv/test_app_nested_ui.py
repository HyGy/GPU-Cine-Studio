#!/usr/bin/env python3
"""A timeline placed on another one with the real mouse: dragged from the
Timelines tab, copied and pasted, opened with a double click; what is refused
says why; an Automatic timeline takes over the size.

Run through tests/render_equiv/run_app.sh (RE_TEST_SCRIPT).
"""
import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import test_app_timelines as T  # noqa: E402
from clip_common import *  # noqa: E402,F401,F403
from test_app_push import AREA, bin_point, find_js  # noqa: E402

S = "root.timelineStoreRef"
CB = f"{P}.clipboard"


def edit(text):
    """tl2 empty, with tl1's size."""
    proj = json.loads(text)
    a, b = proj["timelines"]["items"]
    b["settings"] = json.loads(json.dumps(a["settings"]))
    b["state"]["clips"] = []
    return json.dumps(proj, indent=2)


def rows(api):
    return [[c.get("clipKind"), c.get("timelineRef"), c["trackId"], round(c["startTime"], 2), round(c["durationSeconds"], 2),
             c["hasVideo"], c["hasAudio"], c["isLinked"]]
            for c in sorted(api.eval(f"{P}.clipsArray()"), key=lambda c: (c["startTime"], c["trackId"]))]


def drag_timeline(api, name, seconds, track="V1"):
    """The row of the Timelines tab dropped with the clip's start at `seconds`."""
    start = bin_point(api, name)
    x, y, pps = api.eval(f"(function(){{var a={AREA}; var p=a.mapToGlobal(a.headerWidth, {P}.getTrackYPosition({J(track)}) + 20);"
                         f" return [p.x, p.y, {P}.pixelsPerSecond]}})()")
    goal = [int(x + seconds * pps), int(y)]
    xdo("mousemove", "--sync", start[0], start[1])
    xdo("mousedown", 1)
    for i in range(1, 9):
        xdo("mousemove", "--sync", int(start[0] + (goal[0] - start[0]) * i / 8), int(start[1] + (goal[1] - start[1]) * i / 8))
    xdo("mousemove", "--sync", goal[0] + 4, goal[1])     # (the first move over the tracks only enters them)
    xdo("mousemove", "--sync", goal[0], goal[1])
    settle()
    seen = api.eval(f"(function(){{var a={AREA}; return [a.lastDragX - a.headerWidth, a.previewIsValid, a.refusal]}})()")
    xdo("mousemove", "--sync", int(goal[0] + seconds * pps - seen[0]) + 1, goal[1])     # the hot spot is not the pointer
    settle()
    snap(f"nested_drag_{name.replace(' ', '')}.png")
    seen = api.eval(f"(function(){{var a={AREA}; return [a.previewIsValid, a.refusal, a.previewDuration]}})()")
    xdo("mouseup", 1)
    settle()
    idle(api)
    return seen


def main():
    api = GcsApi(timeout=90)
    wait_until(lambda: api.eval(f"!!(editingWorkspaceLoader.item && {P})") is True, 60, "workspace")
    T.load_fixture(api, "nestedui", edit)
    names = api.eval(f"{S}.order.map(function(i) {{ return {S}.items.get(i).name }})")
    length = round(api.eval(f"{P}.contentEndSeconds"), 2)
    api.exec("root.requestActivate(); return true;")
    api.exec(f"var t={find_js('o.objectName===' + J('binTabs'))}; t.currentIndex = 2; return true;")
    settle()

    # --- itself: refused, with the reason
    base = state(api)
    clear_notice(api)
    seen = drag_timeline(api, names[0], 11.5)
    check("a timeline is not placed in itself, and it says so", not seen[0] and state(api) == base
          and "into itself" in notice(api), {"seen": seen, "notice": notice(api)})

    # --- placed by the mouse
    T.switch(api, "tl2", 0)
    n = undo_count(api)
    seen = drag_timeline(api, names[0], 2.0)
    want = [["timeline", "tl1", "A1", 2.0, length, False, True, True], ["timeline", "tl1", "V1", 2.0, length, True, False, True]]
    got = rows(api)
    check("dragged from the Timelines tab: linked picture and sound, the whole length",
          len(got) == 2 and all(abs(g[3] - 2.0) < 0.1 for g in got) and [g[:3] + g[4:] for g in got] == [w[:3] + w[4:] for w in want],
          {"rows": got, "seen": seen})
    check("one undo step", undo_count(api) == n + 1 and undo_label(api) == "Add clip", {"label": undo_label(api)})
    vid = api.eval(f"{P}.clipsArray().filter(function(c) {{ return c.hasVideo }})[0].clipId")
    look = api.eval(f"(function(){{var i={P}.clipItemsById.get({J(vid)}); return [i.isNested, i.shownName, i.isMediaMissing]}})()")
    check("shows the timeline's name", look == [True, "☰ " + names[0], False], {"look": look})
    snap("nested_clip.png")

    # --- renamed: the clip follows
    api.exec(f"{S}.rename('tl1', 'Intro'); return true;")
    settle()
    check("a new name shows on the clip", api.eval(f"{P}.clipItemsById.get({J(vid)}).shownName") == "☰ Intro", {})

    # --- copy and paste of the clip, and of the bin row
    end = api.eval(f"{P}.contentEndSeconds")
    api.exec(f"{P}.selectOnly({J(vid)}); {P}.setActiveTrack('V1'); {CB}.area = 'timeline'; {CB}.copy(); return true;")
    seek(api, end)
    api.exec(f"{CB}.run('paste'); return true;")
    idle(api)
    check("pasted clip is the same timeline", len(rows(api)) == 4 and all(r[1] == "tl1" for r in rows(api)), {"rows": rows(api), "notice": notice(api)})
    pt = bin_point(api, "Intro")
    xdo("mousemove", "--sync", pt[0], pt[1])
    xdo("click", 1)
    settle()
    api.exec(f"{CB}.area = 'bin'; {CB}.run('copy'); return true;")
    seek(api, api.eval(f"{P}.contentEndSeconds"))
    api.exec(f"{CB}.run('paste'); return true;")
    idle(api)
    check("bin row copied and pasted", len(rows(api)) == 6 and all(r[1] == "tl1" for r in rows(api)), {"rows": rows(api), "notice": notice(api)})

    # --- double click opens it on the same frame
    seek(api, 3.0)
    first = [c for c in api.eval(f"{P}.clipsArray()") if c["clipId"] == vid][0]
    pt = clip_point(api, vid, 0.1, 0.5)
    xdo("mousemove", "--sync", pt[0], pt[1])
    xdo("click", "--repeat", 2, "--delay", 60, 1)
    wait_until(lambda: api.eval(f"{S}.activeId") == "tl1", 15, "double click opens the inner timeline")
    idle(api)
    at = round((3.0 - first["startTime"]) * 1000)
    wait_until(lambda: abs(api.eval(f"{E}.position") - at) < 60, 10, "playhead on the same frame")
    check("double click opens it on the same frame", True, {"position": api.eval(f"{E}.position"), "want": at})

    # --- a circle by paste: refused
    base = state(api)
    clear_notice(api)
    api.exec(f"{S}.nestedPlacement('tl2').ok; {CB}.json = JSON.stringify({{kind: 'bin', item: {{itemId: 'timeline:tl2', clipKind: 'timeline',"
             f" timelineRef: 'tl2'}}}}); {CB}.run('paste'); return true;")
    settle()
    check("a circle is refused, with the reason", state(api) == base and "already contains" in notice(api), {"notice": notice(api)})

    # --- Automatic takes the size over
    size = api.eval(f"[{E}.canvasWidth, {E}.canvasHeight]")
    api.exec(f"Backend.setSetting('timelines/lastProfile', ''); return {S}.create('Auto').ok;")
    settle()
    was = api.eval(f"[{S}.liveSettings().width, {P}.clipsModel.count]")
    check("the new timeline is Automatic and empty", was == ["auto", 0], {"was": was})
    drag_timeline(api, "Intro", 0.0)
    st = api.eval(f"{S}.liveSettings()")
    check("an Automatic timeline takes over the size and rate", len(rows(api)) == 2 and [int(st["width"]), int(st["height"])] == size
          and str(st["fps"]) == str(api.eval(f"{S}.items.get('tl1').settings.fps")), {"settings": st, "size": size, "rows": rows(api)})
    return finish()


if __name__ == "__main__":
    sys.exit(main())
