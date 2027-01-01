#!/usr/bin/env python3
"""Project Bin "Virtual > Timeline clips" and the jumps between bin, timeline and Clip Monitor.

  1  the folders mirror both timelines: bin structure, source folders, one row per clip (linked
     video + audio = one), titles in the timeline's folder; closed at first
  2  nothing leaks: saved bin JSON, video items, path lookup, MCP bin tools
  3  split, trim, delete, undo / redo, another timeline's edits, rename / duplicate / delete of a
     timeline; expanded folders and the selection stay
  4  a row in the Clip Monitor: only its part, playback stops at Out; Clip Information; not
     deletable or renamable; dragged to the timeline
  5  jumps: Show on Timeline, Select Source in Project Bin, Show in Virtual, Open Source in Clip Monitor
  6  2000 clips: what one update costs

Run through run_app.sh:  RE_TEST_SCRIPT=$PWD/tests/render_equiv/test_app_virtual_clips.py \\
    tests/render_equiv/run_app.sh virtual-clips
"""
import json
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.append(os.path.join(HERE, "..", "ui"))
sys.path.insert(0, HERE)
from gcs_api import GcsApi, settle  # noqa: E402
import test_app_render as R  # noqa: E402
import test_app_timelines as T  # noqa: E402
import test_app_clip_monitor as C  # noqa: E402

P, E, S = T.P, T.E, "root.timelineStoreRef"
SM, CE, TLFIND = C.SM, C.CE, C.TLFIND
check, wait_until = R.check, R.wait_until
WS = "editingWorkspaceLoader.item"
# [id, name, duration, [children]] of everything under an item
DUMP = ("(function(start){var m=Backend.projectBinModel;function D(i){var out=[];for(var r=0;r<m.rowCount(i);r++){"
        "var c=m.index(r,0,i);out.push([m.data(c,ProjectBinModel.IdRole),m.data(c,ProjectBinModel.NameRole),"
        "m.data(c,ProjectBinModel.DurationRole),D(c)])}return out}"
        "var s=m.indexFromItemId(start);return s.valid?D(s):null})")
TABS = ("(function(){function G(o){if(!o)return null;if(o.objectName==='binTabs')return o;var c=o.children||[];"
        "for(var i=0;i<c.length;i++){var r=G(c[i]);if(r)return r}return null} return G(editingWorkspaceLoader.item)})()")
# the delegate of an item in the Editing bin
ROW = ("function G(o){if(!o)return null;if(o.itemId===ID&&o.itemName!==undefined)return o;var c=o.children||[];"
       "for(var i=0;i<c.length;i++){var r=G(c[i]);if(r)return r}return null}")


def dump(api, start="vtc"):
    return api.eval(f"{DUMP}({json.dumps(start)})")


def names(tree):
    """{name: {...}} for folders, name: duration for clip rows (lists for equal names)."""
    out = []
    for i, name, dur, kids in tree or []:
        out.append([name, names(kids)] if kids or ":c:" not in i else [name, dur])
    return out


def rows(api):
    """{clipId: (path of names, item id, duration)} of the clip rows."""
    out = {}

    def walk(tree, path):
        for i, name, dur, kids in tree or []:
            if ":c:" in i:
                out[i.split(":c:")[1]] = ("/".join(path + [name]), i, dur)
            walk(kids, path + [name])
    walk(dump(api), [])
    return out


def synced(api):
    settle()


def row_rect(api, item):
    """Screen rectangle of an item's bin row, once it is scrolled into view."""
    js = ("(function(){" + ROW.replace("ID", json.dumps(item)) + f" var d=G({WS}); if(!d) return null;"
                    " var p=d.mapToGlobal(0,0); return [p.x,p.y,d.width,d.height]})()")
    wait_until(lambda: api.eval(js) is not None, 20, "row of " + item)
    settle()
    return api.eval(js)


def shown(api, item):
    """Rows of the Editing bin's view: [row index or -1, expanded]."""
    return api.eval("(function(){function G(o){if(!o)return null;if(o.rowAtIndex&&o.isExpanded)return o;"
                    "var c=o.children||[];for(var i=0;i<c.length;i++){var r=G(c[i]);if(r)return r}return null}"
                    f" var t=G({WS}); var r=t.rowAtIndex(t.model.indexFromItemId({json.dumps(item)}));"
                    " return [r, r>=0 && t.isExpanded(r), t.contentY]})()")


def tab(api):
    return api.eval(TABS + ".section")


def click_tab(api, name, ws=None):
    x, y, w, h = api.eval("(function(){function G(o){if(!o)return null;if(o.objectName===%s)return o;"
                          "var c=o.children||[];for(var i=0;i<c.length;i++){var r=G(c[i]);if(r)return r}return null}"
                          " var d=G(%s); var p=d.mapToGlobal(0,0); return [p.x,p.y,d.width,d.height]})()" % (json.dumps(name), ws or WS))
    C.click(api, x + w / 2, y + h / 2)
    settle()


def delete_enabled(api):
    return api.eval("(function(){function G(o){if(!o)return null;if(o.text==='Delete'&&o.clicked)return o;"
                    "var c=o.children||[];for(var i=0;i<c.length;i++){var r=G(c[i]);if(r)return r}return null}"
                    f" return G({WS}).enabled}})()")


def selected(api):
    return api.eval("Backend.selectedProjectBinItemId")


def edit_fixture(text):
    p = json.loads(text)
    src = p["projectBin"]["sourceFiles"]
    bars = next(i for i in src if i["name"] == "bars.mp4")
    src.remove(bars)
    src.append({"id": "folder_day1", "name": "Day 1", "type": "folder", "children": [bars]})
    s2 = next(c for c in p["timelines"]["items"][1]["state"]["clips"] if c["clipId"] == "s2")
    s2["sourceOffset"], s2["durationSeconds"] = 1.0, 2.0
    # (c2 is a part of its file too; the others are all of theirs: the file's own row)
    next(c for c in p["timelines"]["items"][0]["state"]["clips"] if c["clipId"] == "c2")["durationSeconds"] = 3.0
    return json.dumps(p)


def check_mirror(api, path):
    synced(api)
    t = names(dump(api))
    want = [["Timeline 1", [["pic.mp4", []], ["pic_a.mp4", []],
                            ["Day 1", [["bars.mp4", [["bars.mp4", "00:00:03.00"]]]]]]],
            ["Short", [["full.mp4", []], ["rot.mp4", [["rot.mp4", "00:00:02.00"]]]]]]
    check("a clip that is all of its file is the file's own row; its sound too", api.eval("['c1','c3'].map(function(c){return Backend.projectBinModel.virtualClipItemId('tl1', c)})") == ["vtc:tl1:s:item_pic.mp4", "vtc:tl1:s:item_pic_a.mp4"]
          and api.eval("Backend.projectBinModel.partsOf('item_pic.mp4').map(function(p){return [p.off, p.len, p.row]})") == [[0, 4, "vtc:tl1:s:item_pic.mp4"]], {})
    check("two timelines, the bin's folders, source folders, linked pair as one row", t == want, {"tree": t})
    check("starts on the Files tab: the files, not the timelines", tab(api) == "files"
          and shown(api, "item_pic.mp4")[0] >= 0 and shown(api, "vtc")[0] == -1, {"tab": tab(api)})
    click_tab(api, "binTabTimelines")
    check("Timelines tab: the timelines themselves, one plain row each", dump(api, "__timelines__")
          == [["timeline:tl1", "Timeline 1", "00:00:11.00", []], ["timeline:tl2", "Short", "00:00:06.00", []]] and shown(api, "vtc")[0] == -1
          and [shown(api, i)[0] for i in ("timeline:tl1", "timeline:tl2", "item_pic.mp4")] == [0, 1, -1],
          {"tree": dump(api, "__timelines__")})
    if os.environ.get("RE_SCREENSHOT"):
        C.snap("bin_timelines.png")
    x, y, w, h = row_rect(api, "timeline:tl2")
    C.click(api, x + 120, y + h / 2)
    settle()
    check("a timeline row cannot be deleted or renamed", delete_enabled(api) is False, {})
    api.exec("var m=Backend.projectBinModel; m.removeItem('timeline:tl2'); m.renameItem('timeline:tl2','x'); return true;")
    settle()
    check("... nor from the model", names(dump(api, "__timelines__"))[1][0] == "Short", {})
    C.click(api, x + 120, y + h / 2)
    C.click(api, x + 120, y + h / 2)
    wait_until(lambda: api.eval(f"{S}.activeId === 'tl2' && !{S}.suppressCapture") is True, 60, "opened by double click")
    check("double click opens the timeline", True, {})
    T.switch(api, "tl1", 4)
    click_tab(api, "binTabVirtual")
    check("Virtual tab: Timeline clips, closed, then the titles", shown(api, "vtc")[:2] == [0, False]
          and names(dump(api, "__virtual__"))[0][0] == "Timeline clips" and shown(api, "item_pic.mp4")[0] == -1, {})
    click_tab(api, "binTabFiles")
    bin_json = api.eval("Backend.projectBinModel.toJson()")
    api.exec("Backend.projectBinModel.setTimelineClips('[]'); return true;")
    plain = api.eval("Backend.projectBinModel.toJson()")
    gone = dump(api)
    api.exec(f"Backend.projectBinModel.setTimelineClips({S}.virtualClipData()); return true;")
    check("the bin's JSON is byte identical with and without the mirror", bin_json == plain and not gone
          and "vtc" not in bin_json and names(dump(api)) == want, {"len": [len(bin_json), len(plain)]})
    ids = api.eval("Backend.projectBinModel.videoItemIds()")
    check("not video items, not found by path", len(ids) == 5 and not any(i.startswith("vtc") for i in ids)
          and api.eval("Backend.projectBinModel.itemIdForPath(%s)" % json.dumps(os.path.join(R.MEDIA, "pic.mp4")))
          == "item_pic.mp4", {"ids": ids})
    listed = api.tool("list_bin_items", {"recursive": True})
    one = api.tool("get_bin_item", {"itemId": "vtc:tl1:c:c1"})
    virt = api.tool("get_bin_item", {"itemId": "__virtual__"})
    check("MCP bin tools do not see them", listed.get("ok") and "vtc" not in json.dumps(listed) and "timeline:" not in json.dumps(listed)
          and not one.get("ok") and "vtc" not in json.dumps(virt), {"listed": str(listed)[:300], "one": one})
    api.exec("root.saveProject(); return true;")
    settle()
    wait_until(lambda: api.eval("root.hasUnsavedChanges()") is False, 30, "saved")
    check("not in the saved file", "vtc" not in open(path).read() and "Timeline clips" not in open(path).read() and "timeline:tl" not in open(path).read(), {})


def check_edits(api):
    api.exec(f"var w={WS}; w.revealInBin('vtc:tl1:c:c2'); return true;")
    settle()
    sel = "vtc:tl1:c:c2"
    opened = [shown(api, i)[1] for i in ("vtc", "vtc:tl1", "vtc:tl1:f:folder_day1", "vtc:tl1:s:item_bars.mp4")]
    check("reveal: Virtual tab, opens the folders above and selects", opened == [True] * 4 and tab(api) == "virtual" and selected(api) == sel
          and shown(api, sel)[0] >= 0, {"opened": opened, "selected": selected(api)})

    click_tab(api, "binTabFiles")
    off = shown(api, sel)[0] == -1 and delete_enabled(api) is False
    click_tab(api, "binTabVirtual")
    opened = [shown(api, i)[1] for i in ("vtc", "vtc:tl1", "vtc:tl1:f:folder_day1", "vtc:tl1:s:item_bars.mp4")]
    check("another tab and back: the folders are open again; what is not in view cannot be deleted",
          opened == [True] * 4 and off, {"opened": opened, "off": off})
    if os.environ.get("RE_SCREENSHOT"):
        C.snap("bin_virtual.png")
    before = rows(api)
    api.exec(f"{E}.seek(1500); return true;")
    api.wait_for(f"Math.abs({E}.position - 1500) < 100")
    api.exec(f"{P}.selectOnly('c1'); {P}.splitAtPlayhead(); return true;")
    settle()
    after = rows(api)
    new = sorted(k for k in after if k not in before)
    check("split (two new clip ids): one more row, lengths follow", len(new) == 2 and "c1" not in after
          and [after[k][2] for k in new] == ["00:00:01.50", "00:00:02.50"], {"new": [(k, after[k]) for k in new]})
    still = [shown(api, i)[1] for i in ("vtc", "vtc:tl1", "vtc:tl1:s:item_bars.mp4")]
    check("expanded folders and the selection stay", still == [True] * 3 and selected(api) == sel
          and shown(api, sel)[0] >= 0, {"still": still, "selected": selected(api)})
    api.exec(f"{P}.undo(); return true;")
    settle()
    check("undo", rows(api) == before, {"rows": rows(api)})
    api.exec(f"{P}.redo(); return true;")
    settle()
    check("redo", set(rows(api)) == set(after), {"rows": list(rows(api))})
    order = lambda: [k[0] for k in dump(api, "vtc:tl1:s:item_pic.mp4")]
    first = order()
    api.exec(f"{P}.clipsModel.setProperty({P}.findClipRowById({json.dumps(new[0])}), 'startTime', 30); return true;")
    settle()
    check("a clip moved past another: the rows change order", len(first) == 2 and order() == first[::-1],
          {"before": first, "after": order()})
    api.exec(f"{P}.clipsModel.setProperty({P}.findClipRowById({json.dumps(new[0])}), 'startTime', 0); return true;")
    api.exec(f"{P}.undo(); return true;")
    settle()

    r = api.tool("delete_clips", {"clipIds": ["c2"], "ripple": False})
    settle()
    check("delete: the row, its empty folders and the selection are gone",
          "c2" not in rows(api) and dump(api, "vtc:tl1:f:folder_day1") is None and selected(api) == "",
          {"r": r, "selected": selected(api), "rows": list(rows(api))})
    api.exec(f"{P}.undo(); return true;")
    settle()
    check("and back with undo", set(rows(api)) == set(before), {"rows": list(rows(api))})

    T.switch(api, "tl2", 2)
    api.tool("delete_clips", {"clipIds": ["s2"], "ripple": False})
    settle()
    check("an edit on the other timeline", set(rows(api)) == set(before) - {"s2"}, {"rows": list(rows(api))})
    api.exec(f"{P}.undo(); return true;")
    settle()
    T.switch(api, "tl1", 4)
    api.exec(f"{S}.rename('tl2', 'Trailer'); return true;")
    synced(api)
    check("rename of a timeline", [n for n, _ in names(dump(api))] == ["Timeline 1", "Trailer"], {})
    api.exec(f"{S}.duplicate('tl2', 'Copy'); return true;")
    wait_until(lambda: api.eval(f"{E}.commitStats().inFlight === false && {P}.clipsModel.count === 2") is True, 60, "dup")
    synced(api)
    t = names(dump(api))
    check("duplicate of a timeline: its own folder", [n for n, _ in t] == ["Timeline 1", "Trailer", "Copy"]
          and t[1][1] == t[2][1] and len(rows(api)) == 3, {"tree": t})
    dup = api.eval(f"{S}.activeId")
    T.switch(api, "tl1", 4)
    api.exec(f"{S}.remove({json.dumps(dup)}); return true;")
    synced(api)
    check("delete of a timeline", [n for n, _ in names(dump(api))] == ["Timeline 1", "Trailer"], {"tree": names(dump(api))})


def check_row(api):
    row = "vtc:tl2:c:s2"
    api.exec(f"{WS}.revealInBin({json.dumps(row)}); return true;")
    settle()
    x, y, w, h = row_rect(api, row)
    C.click(api, x + 120, y + h / 2)
    wait_until(lambda: api.eval(f"{CE}.duration > 0 && !{CE}.isBusy()") is True, 30, "row in monitor")
    C.idle(api)
    length = C.find(api, SM, "clipMonitorDuration", "o.text")
    check("a click shows only the clip's part: bar length, position at In",
          length == "/ 00:00:02:00" and abs(C.pos(api) - 1000) <= 40
          and C.find(api, SM, "clipMonitorTimecode", "o.text") == "00:00:00:00",
          {"length": length, "position": C.pos(api)})
    info = api.eval(f"JSON.stringify({SM}.binSections[0].rows.map(function(r){{return [r.l, r.v]}}))")
    info = dict(json.loads(info))
    check("Clip Information: timeline, track, start, In, Out, length, source, clip id",
          info.get("Timeline:") == "Trailer" and info.get("Track:") == "V1" and info.get("Start:") == "00:00:04:00"
          and info.get("In:") == "00:00:01:00" and info.get("Out:") == "00:00:02:24"
          and info.get("Length:", "").startswith("00:00:02:00") and info.get("File:") == "rot.mp4"
          and info.get("Clip id:") == "s2", {"info": info})
    check("no In / Out marking on it", C.find(api, SM, "markInButton", "o.enabled") is False, {})
    for ms, want in ((0, 1000), (9000, 2960)):
        C.find(api, SM, "clipMonitorSeekBar", f"o.seekTo({ms})")
        C.idle(api)
        check(f"seek to {ms} stays inside the part", abs(C.pos(api) - want) <= 1, {"position": C.pos(api)})
    C.find(api, SM, "clipMonitorSeekBar", "o.seekTo(2400)")
    C.idle(api)
    api.exec(f"{SM}.play(); return true;")
    wait_until(lambda: api.eval(f"{CE}.playing") is True, 10, "plays")
    wait_until(lambda: api.eval(f"{CE}.playing") is False, 10, "stops at Out")
    C.idle(api)
    check("playback stops at Out, on the last frame", abs(C.pos(api) - 2960) <= 1, {"position": C.pos(api)})
    api.exec(f"{SM}.play(); return true;")
    wait_until(lambda: api.eval(f"{CE}.playing") is True, 10, "plays again")
    check("Play at the end starts from In", C.pos(api) < 2000, {"position": C.pos(api)})
    wait_until(lambda: api.eval(f"{CE}.playing") is False, 10, "stops again")
    C.idle(api)
    enabled = delete_enabled(api)
    api.exec(f"var m=Backend.projectBinModel; m.removeItem({json.dumps(row)}); m.renameItem({json.dumps(row)},'x');"
             "m.removeItem('vtc'); m.renameItem('vtc','x'); return true;")
    synced(api)
    check("not deletable, not renamable", enabled is False and "s2" in rows(api)
          and api.eval("Backend.projectBinModel.sectionOf('vtc')") == "virtual", {"delete": enabled})

    # drag the row onto the other timeline
    api.exec(TLFIND + "f.contentX = 0; f.contentY = 0; return true;")
    settle()
    before = C.clips(api)
    x, y, w, h = row_rect(api, row)
    tx, ty = C.timeline_point(api, 13.0, "V1")
    C.drag(api, x + 120, y + h / 2, tx, ty)
    n = C.new_clips(api, before)
    check("dragged to the timeline: the same part, no effects",
          len(n) == 1 and n[0]["off"] == 1.0 and n[0]["dur"] == 2.0 and n[0]["src"] == "item_rot.mp4"
          and api.eval(f"{P}.clipEffects({json.dumps(n[0]['id'])}).length") <= 1, {"new": n})
    synced(api)
    check("and it shows up in the mirror", n[0]["id"] in rows(api), {})
    api.exec(f"{P}.undo(); return true;")
    settle()
    # the row of a file, above its parts: all of the file
    whole = "vtc:tl2:s:item_rot.mp4"
    before = C.clips(api)
    x, y, w, h = row_rect(api, whole)
    C.drag(api, x + 120, y + h / 2, tx, ty)
    n = C.new_clips(api, before)
    check("a file's row dragged to the timeline: all of the file", len(n) == 1 and n[0]["off"] == 0 and abs(n[0]["dur"] - 4.0) < 0.05 and n[0]["src"] == "item_rot.mp4", {"new": n})
    api.exec(f"{P}.undo(); return true;")
    settle()


def menu(api, name, trigger=False):
    return api.eval(f"(function(){{var m={P}.clipContextMenu; for(var i=0;i<m.count;i++){{var it=m.itemAt(i);"
                    f"if(it.objectName==={json.dumps(name)}){{var e=it.enabled; if(e && {json.dumps(trigger)})"
                    " it.triggered(); return e}} return null})()")


def check_jumps(api):
    # Show on Timeline: from tl1, to a clip of tl2 (real right click on the row)
    row = "vtc:tl2:c:s2"
    api.exec(f"{WS}.revealInBin({json.dumps(row)}); return true;")
    settle()
    x, y, w, h = row_rect(api, row)
    C.click(api, x + 120, y + h / 2, 3)
    C.xd("key", "Down", "Down", "Return")       # (the first one is Show in Project Bin)
    wait_until(lambda: api.eval(f"{S}.activeId === 'tl2' && !{S}.suppressCapture") is True, 60, "switched")
    wait_until(lambda: api.eval(f"{E}.commitStats().inFlight === false && Math.abs({E}.position - 4000) < 45") is True,
               30, "playhead")
    check("Show on Timeline: its timeline, the clip selected, playhead on its start",
          api.eval(f"{P}.selectedClipId") == "s2" and api.eval("root.currentWorkspace") == "Editing",
          {"selected": api.eval(f"{P}.selectedClipId"), "position": api.eval(f"{E}.position")})
    T.switch(api, "tl1", 4)

    api.exec(f"{P}.menuClipId = 'c4'; return true;")     # the audio half of the linked pair
    check("Select Source in Project Bin", menu(api, "menuShowSource", True) is True, {})
    settle()
    check("... selects the source file", selected(api) == "item_pic_a.mp4" and shown(api, "item_pic_a.mp4")[0] >= 0
          and tab(api) == "files",
          {"selected": selected(api)})
    wait_until(lambda: api.eval(f"{CE}.duration > 0 && !{CE}.isBusy()") is True, 30, "the source in the Clip Monitor")
    v = api.eval(f"[{SM}.loadedItemId, {SM}.transcriptFile, {CE}.playing, {SM}.showingTimeline, {SM}.sections[0].rows[0].v]")
    check("... and is in the Clip Monitor, paused, with its Transcript and Clip Information",
          v[0] == "item_pic_a.mp4" and v[1].endswith("/pic_a.mp4") and v[2] is False and v[3] is False and v[4] == "pic_a.mp4", {"v": v})
    api.exec("Backend.selectedProjectBinItemId = 'item_bars.mp4'; return true;")
    v = api.eval(f"{SM}.sections[0].rows[0].v")
    check("Clip Information names the file selected in the bin, not the loaded one", v == "bars.mp4", {"v": v})
    # in a closed folder: opened, selected, in view, and the keyboard goes on from there
    m = "Backend.projectBinModel"
    api.exec(f"var m = {m}, a = m.addFolder('Outer'), b = m.addFolder('Inner', a); m.moveItems(['item_pic_a.mp4'], b);"
             "Backend.selectedProjectBinItemId = ''; return true;"); settle()
    menu(api, "menuShowSource", True)
    wait_until(lambda: shown(api, "item_pic_a.mp4")[0] >= 0, 10, "row in the inner folder")
    check("... in a closed folder too", selected(api) == "item_pic_a.mp4" and "TreeView" in api.eval("'' + root.activeFocusItem"),
          {"selected": selected(api), "focus": api.eval("'' + root.activeFocusItem")})
    menu(api, "menuShowVirtual", True)
    settle()
    try:        # the folders above it open one after the other
        wait_until(lambda: shown(api, "vtc:tl1:s:item_pic_a.mp4")[0] >= 0, 10, "row of the pair")
    except Exception as e:
        print(e)
    check("Show in Virtual: the pair's row", tab(api) == "virtual" and selected(api) == "vtc:tl1:s:item_pic_a.mp4" and shown(api, "vtc:tl1:s:item_pic_a.mp4")[0] >= 0,
          {"selected": selected(api)})
    api.exec(f"{P}.menuClipId = 'c2'; return true;")
    api.exec(f"{P}.clipsModel.setProperty({P}.findClipRowById('c2'), 'sourceOffset', 1.0);"
             f"{P}.clipsModel.setProperty({P}.findClipRowById('c2'), 'durationSeconds', 2.0); return true;")
    menu(api, "menuOpenSource", True)
    wait_until(lambda: api.eval(f"{CE}.duration > 0 && !{CE}.isBusy()") is True, 30, "source")
    C.idle(api)
    check("Open Source in Clip Monitor: the whole source with the clip's In / Out",
          C.marks(api, "item_bars.mp4") == [25, 74] and api.eval(f"{SM}.range") is None
          and C.find(api, SM, "clipMonitorDuration", "o.text") == "/ 00:00:04:00" and abs(C.pos(api) - 1000) <= 1,
          {"marks": C.marks(api, "item_bars.mp4"), "position": C.pos(api)})

    api.exec(f"{P}.placeBinClip({{clipKind:'title', itemName:'Head', videoTrackId:'V1', startTime:13,"
             " durationSeconds:2}); return true;")
    settle()
    tid = [c for c in C.clips(api) if c["id"].startswith("title_")][0]["id"]
    t = names(dump(api, "vtc:tl1"))
    check("a title clip sits directly in the timeline's folder", t[-1] == ["Head", "00:00:02.00"], {"tree": t})
    api.exec(f"{P}.menuClipId = {json.dumps(tid)}; return true;")
    en = [menu(api, n) for n in ("menuShowSource", "menuShowVirtual", "menuOpenSource")]
    check("title: no source to show or open", en == [False, True, False] and menu(api, "menuShowInLogging") is False, {"enabled": en})

    # its file in Logging: on the picture at the playhead, else on the clip's first one (c2: source from 1 s, 2 s long)
    LW = "loggingWorkspaceLoader.item"
    start = api.eval(f"{P}.clipTiming('c2').startTime")
    for at, want in ((start + 0.8, 1.8), (0.0 if start > 0.5 else start + 3, 1.0)):
        api.exec(f"root.currentWorkspace = 'Editing'; {E}.seek({at * 1000}); {P}.menuClipId = 'c2'; return true;"); settle()
        wait_until(lambda: abs(api.eval(f"{E}.position") - at * 1000) < 45, 20, "the playhead")
        tab_was = api.eval(f"{LW}.infoTab")
        menu(api, "menuShowInLogging", True); settle()
        eng = C.find(api, LW, "loggingObjectMonitor", "o.engine.currentFile")
        try:
            wait_until(lambda: abs(C.find(api, LW, "loggingObjectMonitor", "o.engine.position") - want * 1000) < 45, 20, "the picture")
        except Exception as e:
            print(e)
        v = {"workspace": api.eval("root.currentWorkspace"), "file": eng, "at": C.find(api, LW, "loggingObjectMonitor", "o.engine.position"), "playing": C.find(api, LW, "loggingObjectMonitor", "o.engine.playing"),
             "row": api.eval("Backend.loggingSelectedBinItemId"), "tab": api.eval(f"{LW}.infoTab") == tab_was}
        check(f"Select Source in Logging, playhead at {at}", v["workspace"] == "Logging" and str(v["file"]).endswith("bars.mp4") and abs(v["at"] - want * 1000) < 45 and v["playing"] is False
              and v["row"] == "item_bars.mp4" and v["tab"], v)
    api.exec("root.currentWorkspace = 'Editing'; return true;"); settle()


def check_logging(api):
    """The Logging bin has the same three tabs, with its own shown tab and open folders."""
    api.exec("root.currentWorkspace = 'Logging'; return true;")
    api.wait_for("!!loggingWorkspaceLoader.item && loggingWorkspaceLoader.item.visible", 30)
    settle()
    names_ = ("function T(o){if(!o)return null;if(o.rowAtIndex&&o.isExpanded&&o.model&&o.model.tab)return o;"
              "var c=o.children||[];for(var i=0;i<c.length;i++){var r=T(c[i]);if(r)return r}return null}")
    state = lambda: api.eval("(function(){" + names_ + "var t=T(loggingWorkspaceLoader.item), o=[];"
                             "for(var i=0;i<t.rows;i++) o.push(t.model.data(t.modelIndex(0,i), ProjectBinModel.NameRole));"
                             "return [t.model.tab.section, o]})()")
    files = state()
    click_tab(api, "binTabTimelines", "loggingWorkspaceLoader.item")
    tls = state()
    if os.environ.get("RE_SCREENSHOT"):
        C.snap("bin_logging.png")
    click_tab(api, "binTabVirtual", "loggingWorkspaceLoader.item")
    virt = state()
    click_tab(api, "binTabFiles", "loggingWorkspaceLoader.item")
    check("Logging bin: Files, Timelines, Virtual tabs", files[0] == "files" and "pic.mp4" in files[1]
          and tls[0] == "timelines" and "Timeline 1" in tls[1] and "pic.mp4" not in tls[1]
          and virt == ["virtual", ["Timeline clips", "Head"]] and state() == files, {"files": files, "timelines": tls, "virtual": virt})
    api.exec("root.currentWorkspace = 'Editing'; return true;")
    settle()


def check_speed(api):
    t0 = time.time()
    # in parts and with nothing selected: every single append updates all bindings
    api.exec(f"{P}.selectedClipId=''; {P}.selectedClipIds=[]; return true;")
    for part in range(0, 2000, 250):
        api.exec(f"var m={P}.clipsModel; var base=m.get({P}.findClipRowById('c1'));"
             "var src=['pic.mp4','full.mp4','rot.mp4','pic_a.mp4']; "
                 f"for(var i={part};i<{part + 250};i++){{var n=src[i%4];"
             "m.append({clipId:'big_'+i, trackId:'V1', itemName:n, itemPath:base.itemPath.replace('pic.mp4',n),"
             "startTime:100+i*2, durationSeconds:2, sourceOffset:0, hasVideo:true, hasAudio:false,"
             "hasTransition:false, linkGroupId:'', linkedClipId:'', isLinked:false, sourceItemId:'item_'+n,"
             "waveformPath:''})} return true;")
    print("TIMING 2000 clips added, s:", round(time.time() - t0, 1), flush=True)
    settle()
    ms = ("(function(){var t0=Date.now(); var d=" + S + ".virtualClipData(); var t1=Date.now();"
          " Backend.projectBinModel.setTimelineClips(d); return [t1-t0, Date.now()-t1]})()")
    change = f"{P}.clipsModel.setProperty({P}.findClipRowById('big_1000'), 'durationSeconds', %s); return true;"
    res = {}
    for state in ("closed", "open"):
        if state == "open":
            api.exec(f"{WS}.revealInBin('vtc:tl1:c:big_1000'); return true;")
            settle()
        times = []
        for i in range(3):
            api.exec(change % (1.5 + i * 0.1 if state == "closed" else 1.8 + i * 0.05))
            times.append(api.eval(ms))
        res[state] = times
    api.exec(f"{P}.clipsModel.remove({P}.findClipRowById('big_1000')); return true;")
    res["delete one"] = api.eval(ms)
    res["full build"] = api.eval("(function(){Backend.projectBinModel.setTimelineClips('[]'); return " + ms + "})()")
    print("TIMING 2000 clips, ms [gather in QML, update the model]:", json.dumps(res), flush=True)
    worst = max(a + b for a, b in res["closed"] + res["open"] + [res["delete one"]])
    check("2000 clips: an update stays well under half a second (times printed above)", worst < 400 and len(rows(api)) >= 2000,
          {"ms": res})


def main():
    api, t_end = None, time.time() + 90
    while api is None:
        try:
            api = GcsApi(timeout=90)
        except (FileNotFoundError, ConnectionRefusedError):
            if time.time() > t_end:
                raise
            time.sleep(0.5)
    wait_until(lambda: api.eval(f"!!({WS} && {P})") is True, 60, "workspace")
    path = T.load_fixture(api, "vc", edit_fixture)[0]
    check_mirror(api, path)
    check_edits(api)
    check_row(api)
    check_jumps(api)
    check_logging(api)
    check_speed(api)
    print("\nRESULT:", "PASS" if not R.fails else "FAIL " + ", ".join(R.fails))
    return 1 if R.fails else 0


if __name__ == "__main__":
    sys.exit(main())
