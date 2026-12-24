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
D = T.D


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
    api.exec(f"{AREA}.lastDragX = -9999; return true;")      # (else the place of the drag before could be read)
    xdo("mousemove", "--sync", start[0], start[1])
    xdo("mousedown", 1)
    for i in range(1, 9):
        xdo("mousemove", "--sync", int(start[0] + (goal[0] - start[0]) * i / 8), int(start[1] + (goal[1] - start[1]) * i / 8))
    xdo("mousemove", "--sync", goal[0] + 4, goal[1])     # (the first move over the tracks only enters them)
    xdo("mousemove", "--sync", goal[0], goal[1])

    def arrived():      # quick moves may come as one event, and the first only enters: one more until it is seen
        if api.eval(f"{AREA}.lastDragX") != -9999:
            return True
        xdo("mousemove", "--sync", goal[0] + 1, goal[1])
        xdo("mousemove", "--sync", goal[0], goal[1])
        return False
    wait_until(arrived, 15, "the drag of %s reaches the tracks" % name)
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


def sizes(api):
    """{timeline: "WxH fps"} of the store, the active one's from the project."""
    api.exec(f"{S}.captureActive(); return true;")
    return api.eval(f"{S}.order.map(function(i) {{ var s = {S}.normalizeSettings({S}.items.get(i).settings);"
                    " return i + ' ' + s.width + 'x' + s.height + ' ' + s.fps })")


def ok_and_ask(api, pick=1):
    """Project Settings: the tiny profile for row `pick`, OK -> the Connected Timelines window."""
    T.open_dialog(api)
    api.exec(f"{D}.tlSelect({pick}); {D}.pickProfileForTests({J(T.TINY)}); {D}.pressOkForTests(); return true;")
    settle()
    return api.eval(f"{D}.connectedForTests()")


def check_inside(api):
    """The clips of tl1 on tl2: pictures of what is in it, a mark for its missing files."""
    n1, n2 = api.eval(f"{P}.clipsModel.count"), len(api.eval(f"{S}.items.get('tl2').state.clips"))
    T.switch(api, "tl2", n2)
    idle(api)
    first = sorted([c for c in api.eval(f"{P}.clipsArray()") if c.get("timelineRef") == "tl1"], key=lambda c: (c["startTime"], c["trackId"]))
    vid = [c for c in first if c["trackId"][0] == "V"][0]["clipId"]
    aud = [c for c in first if c["trackId"][0] == "A"][0]["clipId"]
    tiles = (f"(function(){{var out=[]; function F(o){{ if (o.source !== undefined && o.tileIdx !== undefined && o.inRange) out.push([o.tileIdx, String(o.source), o.status]);"
             f" var c=o.children||[]; for (var i=0;i<c.length;i++) F(c[i]) }} F({P}.clipItemsById.get({J(vid)})); return out}})()")
    wait_until(lambda: (lambda t: len(t) > 0 and all(x[2] == 1 for x in t))(api.eval(tiles)), 20, "the filmstrip of a timeline clip")
    got = api.eval(tiles)
    files = {x[1].split("clipthumb/")[-1].split("/")[0] for x in got}
    check("a timeline clip shows the pictures of the files in it", len(files) > 1, {"tiles": len(got), "files": len(files)})

    badge = lambda cid: api.eval(f"(function(){{function F(o){{if(o.objectName==='nestedMissingBadge')return o; var c=o.children||[];"  # noqa: E731
                                 f" for(var i=0;i<c.length;i++){{var r=F(c[i]);if(r)return r}} return null}}"
                                 f" return F({P}.clipItemsById.get({J(cid)})).visible}})()")
    check("no mark while every file is there", not badge(vid) and not badge(aud), {})
    old = [c["itemPath"] for c in api.eval(f"{S}.items.get('tl1').state.clips") if c["hasVideo"] and c.get("itemPath")][0]
    recheck = ("root.startMediaCheck(root.liveTimelineClips()); return true;")
    api.exec(f"{S}.relinkStoredClips(new Map([[Backend.mediaAvailability.localPath({J(old)}), '/nonexistent/gone.mp4']]), new Map()); " + recheck)
    wait_until(lambda: api.eval("!Backend.mediaAvailability.checking && Backend.mediaAvailability.missingCount === 1"), 15, "media check")
    settle()
    check("a missing file inside is marked on picture and sound clip", badge(vid) and badge(aud),
          {"missing": api.eval(f"{P}.clipItemsById.get({J(vid)}).nestedMissing")})
    snap("nested_missing.png")
    rs = find_js("o.warnMissingMedia")
    api.exec('root.currentWorkspace = "Render"; return true;')
    wait_until(lambda: api.eval(f"{rs} !== null"), 15, "render page")
    asked = api.eval(f"(function(){{var r={rs}; var a=r.warnMissingMedia('/nonexistent/out.mp4'), d=r.missingDialog;"
                     " var o={asked: a, files: d.fileCount, clips: d.clipCount}; d.visible=false; return o})()")
    api.exec('root.currentWorkspace = "Editing"; return true;')
    settle()
    check("the render asks first too", asked["asked"] and asked["files"] == 1 and asked["clips"] >= 2, asked)
    api.exec(f"{S}.relinkStoredClips(new Map([['/nonexistent/gone.mp4', {J(old)}]]), new Map()); " + recheck)
    wait_until(lambda: api.eval("!Backend.mediaAvailability.checking && Backend.mediaAvailability.missingCount === 0"), 15, "media check")
    settle()
    check("found again: no mark", not badge(vid) and not badge(aud), {})
    T.switch(api, "tl1", n1)


def check_name_enter(api):
    """Enter in a timeline's name field ends the editing; the window stays."""
    T.open_dialog(api)
    field = find_js("o.objectName==='tlName_0'").replace("F(root.contentItem)", f"F({D}.contentItem)")
    pt = api.eval(f"(function(){{var f={field}, p=f.mapToGlobal(30, f.height/2); return [Math.round(p.x), Math.round(p.y)]}})()")
    xdo("mousemove", "--sync", pt[0], pt[1])
    xdo("click", 1)
    settle()
    had = api.eval(f"{field}.activeFocus")
    xdo("key", "End")
    xdo("type", "x")
    xdo("key", "Return")
    settle()
    st = api.eval(f"({{focus: {field}.activeFocus, text: {field}.text, open: {D}.visible}})")
    check("Enter leaves the name field, keeps the name and the window", had and not st["focus"] and st["text"].endswith("x") and st["open"], {"had": had, "now": st})
    api.exec(f"{D}.tlModel.setProperty(0, 'name', {field}.text.slice(0, -1)); return true;")
    T.press_ok(api)
    idle(api)


def check_order(api):
    """Rows of Project Settings > Timelines dragged and moved: every list follows."""
    def lists():
        return {"combo": api.eval(f"{S}.comboModel().map(function(r) {{ return r.label }})"),
                "store": api.eval(f"{S}.order.map(function(i) {{ return {S}.items.get(i).name }})"),
                "saved": api.eval(f"{S}.getTimelinesJSONObject().items.map(function(t) {{ return t.name }})"),
                "bin": sorted(old, key=lambda n: bin_point(api, n)[1])}

    def grip(row):
        return api.eval("(function(){function F(o){if(!o)return null; if(o.objectName==='tlGrip_" + str(row) + "')return o;"
                        " var c=o.children||[]; for(var i=0;i<c.length;i++){var r=F(c[i]);if(r)return r} return null}"
                        f" var g=F({D}.contentItem), p=g.mapToGlobal(g.width/2, g.height/2); return [Math.round(p.x), Math.round(p.y)]}})()")
    rows_now = lambda: api.eval(f"(function(){{var m={D}.tlModel, a=[]; for (var i=0;i<m.count;i++) a.push(m.get(i).name); return a}})()")  # noqa: E731
    third = api.eval(f"{S}.create('Third').id")
    settle()
    old = api.eval(f"{S}.order.map(function(i) {{ return {S}.items.get(i).name }})")
    active_id = api.eval(f"{S}.activeId")
    T.open_dialog(api)
    api.exec(f"{D}.tlSelect(0); return true;")      # (scrolls the list there)
    settle()
    a, b = grip(0), grip(len(old) - 1)
    drag(a, [b[0], b[1] + 6])
    settle()
    dragged = rows_now()
    if os.environ.get("RE_SCREENSHOT"):
        snap("timeline_order.png")
    want = old[1:] + old[:1]
    check("the first row dragged below the last one", dragged == want and api.eval(f"{D}.tlSelected") == len(old) - 1, {"was": old, "rows": dragged, "from": a, "to": b})
    T.press_ok(api)
    idle(api)
    got = lists()
    check("OK: the selector, the Timelines tab and the saved project follow", all(v == want for v in got.values())
          and api.eval(f"{S}.activeId") == active_id, {"got": got, "want": want})
    T.open_dialog(api)
    api.exec(f"{D}.tlSelect({len(old) - 1}); " + f"{D}.tlMove({D}.tlSelected, {D}.tlSelected - 1); " * (len(old) - 1) + "return true;")
    T.press_ok(api)
    idle(api)
    got = lists()
    check("moved up again: the old order everywhere", all(v == old for v in got.values()), {"got": got})
    api.exec(f"{S}.remove({J(third)}); return true;")
    settle()


def check_connected(api):
    """tl1 (Intro) is inside tl2; 'Alone' is not connected."""
    api.exec(f"Backend.profileStore.addCustom({{name: {J(T.TINY)}, w: 320, h: 180, fps: '25', description: ''}});"
             f" {S}.create('Alone'); return true;")
    settle()
    n2 = len(api.eval(f"{S}.items.get('tl2').state.clips"))
    T.switch(api, "tl2", n2)
    old, count = sizes(api), undo_count(api)
    q = ok_and_ask(api)
    check("a new size asks first and names the connected timelines", q["open"] and q["asks"] and '"Intro"' in q["text"]
          and "Alone" not in q["text"] and "320x180" in q["text"], {"question": q})
    snap("nested_connected.png")
    api.exec(f"{D}.answerConnectedForTests('reject'); return true;")
    settle()
    check("Cancel changes nothing", sizes(api) == old and api.eval(f"{D}.visible") is True and undo_count(api) == count, {"sizes": sizes(api)})
    api.exec(f"{D}.close(); return true;")
    settle()

    ok_and_ask(api)
    api.exec(f"{D}.answerConnectedForTests('accept'); return true;")
    settle()
    asked = 0
    while api.eval(f"{D}.rescaleQuestionForTests().open") is True and asked < 4:
        asked += 1
        api.exec(f"{D}.answerRescaleForTests('rescale'); return true;")
        settle()
    wait_until(lambda: api.eval(f"{D}.visible") is False, 20, "dialog closes")
    T.wait_canvas(api, 320, 180)
    idle(api)
    new = sizes(api)
    check("Change All: both change, the third does not, one Rescale question at most",
          [n.split()[1] == "320x180" for n in new] == [True, True, False] and asked <= 1, {"old": old, "new": new, "asked": asked})
    check("the inner timeline still fits in", api.eval(f"{S}.nestingCheck('tl2','tl1').ok") is True, {})

    call(api, "undo()")
    T.wait_canvas(api, 640, 360)
    idle(api)
    check("one undo gives both sizes back", sizes(api) == old, {"sizes": sizes(api)})
    call(api, "redo()")
    T.wait_canvas(api, 320, 180)
    idle(api)
    check("one redo changes both again", sizes(api) == new, {"sizes": sizes(api)})

    # --- an edit of the other one since: nothing falls apart, the user is told
    n1 = len(api.eval(f"{S}.items.get('tl1').state.clips"))
    T.switch(api, "tl1", n1)
    T.write_fx(api, api.eval(f"{P}.clipsArray().filter(function(c) {{ return c.hasVideo }})[0].clipId"), 0.2, "Edit X")
    T.switch(api, "tl2", n2)
    clear_notice(api)
    call(api, "undo()")
    idle(api)
    check("an edit made there since blocks it, and it says which", sizes(api) == new and "Edit X" in notice(api) and "Intro" in notice(api),
          {"notice": notice(api), "sizes": sizes(api)})
    T.switch(api, "tl1", n1)
    call(api, "undo()")
    idle(api)
    call(api, "undo()")
    T.wait_canvas(api, 640, 360)
    idle(api)
    check("undone from the inner one too: both back", sizes(api) == old, {"sizes": sizes(api)})

    # --- deleting a used one in the dialog
    T.open_dialog(api)
    rows0 = api.eval(f"{D}.tlModelCount()")
    api.exec(f"{D}.tlDelete(0); return true;")
    settle()
    q = api.eval(f"{D}.connectedForTests()")
    check("a used timeline is not deleted, and it says where it is used",
          api.eval(f"{D}.tlModelCount()") == rows0 and q["open"] and not q["asks"] and "is used in" in q["text"], {"message": q})
    api.exec(f"{D}.answerConnectedForTests('accept'); {D}.close(); return true;")
    settle()


def check_length(api):
    """The inner timeline (tl1, active) gets longer and shorter again; tl2 holds it three times in a row."""
    old = round(api.eval(f"{P}.contentEndSeconds"), 3)
    n1, n2 = api.eval(f"{P}.clipsModel.count"), len(api.eval(f"{S}.items.get('tl2').state.clips"))

    def spans(track="V1"):
        return [[round(c["startTime"], 2), round(c["durationSeconds"], 2)] for c in
                sorted(api.eval(f"{P}.clipsArray()"), key=lambda c: c["startTime"]) if c["trackId"] == track]

    def open_outer():
        clear_notice(api)
        T.switch(api, "tl2", n2)
        idle(api)
        return [spans(), spans("A1"), undo_count(api)]

    was = open_outer()
    check("nothing moves while the inner one is the same", notice(api) == "", {"notice": notice(api), "spans": was})
    T.switch(api, "tl1", n1)
    last = sorted([c for c in api.eval(f"{P}.clipsArray()") if c["hasVideo"]], key=lambda c: c["startTime"])[-1]["clipId"]
    api.exec(f"{P}.selectOnly({J(last)}); {CB}.area = 'timeline'; {CB}.copy(); return true;")
    seek(api, old)
    api.exec(f"{CB}.run('paste'); return true;")
    idle(api)
    n1b, new = api.eval(f"{P}.clipsModel.count"), round(api.eval(f"{P}.contentEndSeconds"), 3)
    grow = new - old
    now = open_outer()
    want = [[[round(a + i * grow, 2), round(d + grow, 2)] for i, (a, d) in enumerate(t)] for t in was[:2]]
    near = lambda a, b: len(a) == len(b) and all(abs(x - y) < 0.03 for p, q in zip(a, b) for x, y in zip(p, q))  # noqa: E731
    check("inner longer: every clip of it follows and what is behind moves", grow > 0.5 and near(now[0], want[0]) and near(now[1], want[1]),
          {"was": was, "now": now, "want": want, "grow": grow})
    check("as one undo step, and it is said", now[2] == was[2] + 1 and "changed length" in notice(api), {"label": undo_label(api), "notice": notice(api)})
    end = api.eval(f"{E}.totalDuration") / 1000
    check("the engine plays the new length", abs(end - api.eval(f"{P}.contentEndSeconds")) < 0.1, {"engine": end})
    call(api, "undo()")
    idle(api)
    check("undone here: the old lengths", near(spans(), was[0]) and near(spans("A1"), was[1]), {"spans": spans()})
    T.switch(api, "tl1", n1b)
    again = open_outer()
    check("and it stays undone", near(again[0], was[0]) and again[2] == was[2], {"spans": again})
    call(api, "redo()")
    idle(api)
    T.switch(api, "tl1", n1b)
    call(api, "undo()")
    idle(api)
    back = open_outer()
    check("undone in the inner one: it goes back here too", near(back[0], was[0]) and near(back[1], was[1]), {"was": was, "back": back})
    T.switch(api, "tl1", n1)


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

    # --- a transition between two whole timelines (nothing cut off either): the right one slides over the
    # left one, no in or out point changes; what is behind only comes along with Ripple
    end = api.eval(f"{P}.contentEndSeconds")
    api.exec(f"var o = {S}.nestedPlacement('tl1').clip; o.videoTrackId = 'V1'; o.audioTrackId = 'A1'; o.startTime = {end};"
             f" {P}.placeBinClip(o); o.startTime += o.durationSeconds; {P}.placeBinClip(o); return true;")
    idle(api)
    pair = [c["clipId"] for c in sorted([c for c in api.eval(f"{P}.clipsArray()") if c["trackId"] == "V1"], key=lambda c: c["startTime"])[-3:]]

    def look(ids):
        """[start, duration, transition, cut offset] of the clips, [x, width] of the bar and of both drawn clips, in seconds"""
        return api.eval(f"(function(){{var cs={P}.clipsArray(), pps={P}.pixelsPerSecond, i={P}.transitionItemsByOwner.get({J(ids[0])});"
                        f" var r=[[i.x/pps, i.width/pps]]; {J(ids)}.forEach(function(id){{ var c=cs.filter(function(x){{return x.clipId===id}})[0],"
                        f" t={P}.clipItemsById.get(id); r.push([t.x/pps, t.width/pps]);"
                        " r.push([c.startTime, c.durationSeconds, c.transitionDuration, c.transitionCutOffset, c.sourceOffset]) }); return r})()")
    base = state(api)
    near = lambda x, y: abs(x - y) < 0.03  # noqa: E731
    for ripple in (True, False):
        api.exec(f"{P}.rippleEditEnabled = {J(ripple)}; return true;")
        a0, b0, c0 = (look([x])[2] for x in pair)
        api.exec(f"{P}.applyTransitionById({J(pair[0])}); return true;")
        idle(api)
        bar, drawn_a, a, drawn_b, b = look(pair[:2])
        c = look([pair[2]])[2]
        d, mid = a[2], bar[0] + bar[1] / 2
        what = "Ripple on" if ripple else "Ripple off"
        check(f"{what}: the right clip slides over the left one, in and out points stay", near(d, 2) and near(a[0], a0[0]) and near(a[1], a0[1])
              and near(b[0], b0[0] - d) and near(b[1], b0[1]) and a[4] == a0[4] and b[4] == b0[4], {"a": [a0, a], "b": [b0, b]})
        check(f"{what}: what is behind", near(c[0], c0[0] - (d if ripple else 0)) and c[1] == c0[1], {"c": [c0, c]})
        check(f"{what}: the bar covers the overlap, both clips meet in its middle", near(bar[0], b[0]) and near(bar[1], d)
              and near(drawn_a[0] + drawn_a[1], mid) and near(drawn_b[0], mid), {"bar": bar, "a": drawn_a, "b": drawn_b})
        # a Kdenlive import may say the cut is at the very start of the dissolve: drawn the same
        row = f"{P}.findClipRowById({J(pair[0])})"
        cut = api.eval(f"{P}.clipsModel.get({row}).transitionCutOffset")
        api.exec(f"{P}.clipsModel.setProperty({row}, 'transitionCutOffset', 0); return true;")
        idle(api)
        same = look(pair[:2])
        check(f"{what}: a cut stored at its start (Kdenlive) is drawn in the middle too", same[:2] + same[3:4] == [bar, drawn_a, drawn_b], {"got": same})
        api.exec(f"{P}.clipsModel.setProperty({row}, 'transitionCutOffset', {cut}); return true;")
        sound = api.eval(f"{P}.clipsArray().filter(function(c) {{ return c.trackId === 'A1' && c.hasTransition }}).map(function(c) {{ return c.transitionDuration }})")
        check(f"{what}: the sound crossfades along", len(sound) == 1 and near(sound[0], d), {"sound": sound})
        api.exec(f"{P}.setTransitionDurationById({J(pair[0])}, 1.0); return true;")
        idle(api)
        b1, c1 = look(pair[:2])[4], look([pair[2]])[2]
        check(f"{what}: shorter by 1 s, the right one goes back by 1 s", near(b1[0], b0[0] - 1) and near(b1[1], b0[1])
              and near(c1[0], c0[0] - (1 if ripple else 0)), {"b": b1, "c": c1})
        api.exec(f"{P}.removeTransitionById({J(pair[0])}); return true;")
        idle(api)
        now = [[x["clipId"], round(x["startTime"], 3), round(x["durationSeconds"], 3)] for x in api.eval(f"{P}.clipsArray()")]
        was = [[x["clipId"], round(x["startTime"], 3), round(x["durationSeconds"], 3)] for x in json.loads(base)["clips"]]
        check(f"{what}: removed, everything is where it was", now == was, {"now": now, "was": was})
        for _ in range(3):
            call(api, "undo()")
            idle(api)
        check(f"{what}: three undo steps", state(api) == base, {})
    # deleted beside a transition: the other clip keeps its in and out
    api.exec(f"{P}.rippleEditEnabled = true; {P}.applyTransitionById({J(pair[0])}); {P}.deleteClipsById([{J(pair[1])}]); return true;")
    idle(api)
    left = {x["clipId"]: x for x in api.eval(f"{P}.clipsArray()")}
    end_a = left[pair[0]]["startTime"] + left[pair[0]]["durationSeconds"]
    check("right clip deleted: the left one keeps its length, the next closes up to it", near(left[pair[0]]["durationSeconds"], a0[1])
          and near(left[pair[2]]["startTime"], end_a) and not left[pair[0]]["hasTransition"], {"a": left[pair[0]], "c": left[pair[2]]["startTime"], "end": end_a})
    for _ in range(4):
        call(api, "undo()")
        idle(api)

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

    check_length(api)
    check_inside(api)
    check_name_enter(api)
    check_order(api)
    check_connected(api)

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
