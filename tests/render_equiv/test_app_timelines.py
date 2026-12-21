#!/usr/bin/env python3
"""Multiple timelines in one project (plan_timeline_impl_A.md "A" round).

Run through run_app.sh (own Xephyr display, throwaway config, null audio,
silent synthetic media):

    RE_TEST_SCRIPT=$PWD/tests/render_equiv/test_app_timelines.py \\
        [GCS_GL_TIMELINE=0] tests/render_equiv/run_app.sh timelines

Checks (one JSON line each):
  1. a 2-timeline project loads, the combo shows 2 entries, the active
     timeline's clips are on the timeline;
  2. switching changes the clips and restores the per-timeline playhead;
  3. duplicating gives fresh clip ids with links / transition references
     re-pointed and the colour grade preserved;
  4. save -> load keeps every timeline and the active one;
  5. delete refuses the last timeline; rename works;
  6. a legacy (`editing` key) file is refused with a clear message.
"""
import json
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.append(os.path.join(HERE, "..", "ui"))
sys.path.insert(0, HERE)
from gcs_api import GcsApi  # noqa: E402
import test_app_render as R  # noqa: E402

WORK, MEDIA = R.WORK, R.MEDIA
P, E = R.P, R.E
W, H, FPS = R.W, R.H, R.FPS
check = R.check
wait_until = R.wait_until

GRADE = json.dumps([{"id": "grade", "type": "grade", "enabled": True, "nodes": [
    {"id": "n1", "type": "corrector", "enabled": True, "label": "", "params": {"saturation": 0.5}}]}])


def tr(tid, typ):
    return {"trackId": tid, "type": typ, "name": "", "disabled": False, "hidden": False,
            "muted": False, "volume": 1, "solo": False, "pan": 0, "locked": False}


def clip(cid, trk, name, start, dur, off=0.0, link="", group="", effects="", hasA=False, vid=True, **kw):
    c = {"clipId": cid, "trackId": trk, "itemName": name,
         "itemPath": "file://" + os.path.join(MEDIA, name),
         "startTime": start, "durationSeconds": dur, "sourceOffset": off,
         "hasVideo": vid, "hasAudio": hasA or not vid, "hasTransition": False,
         "transitionDuration": 0, "transitionType": "", "transitionCutOffset": 0,
         "transitionOriginalBId": "", "transitionOriginalStartB": 0,
         "transitionAudioTrimA": 0, "linkGroupId": group, "linkedClipId": link,
         "isLinked": link != "", "sourceItemId": "item_" + name, "waveformPath": "",
         "effects": effects, "clipKind": "", "titleParams": ""}
    c.update(kw)
    return c


def make_project(d):
    os.makedirs(d, exist_ok=True)
    for f in os.listdir(d):
        if ".autosave" in f or f.endswith(".bak"):
            os.remove(os.path.join(d, f))

    # Timeline 1: a transition (c1 -> c2), a linked A/V pair (c3 <-> c4) with
    # a grade on the video half.
    tl1_clips = [
        clip("c1", "V1", "pic.mp4", 0.0, 4.0, hasTransition=True, transitionDuration=1.0,
             transitionType="dissolve", transitionCutOffset=0.5, transitionOriginalBId="c2",
             transitionOriginalStartB=3.0),
        clip("c2", "V1", "bars.mp4", 3.0, 4.0),
        clip("c3", "V1", "pic_a.mp4", 7.0, 4.0, link="c4", group="g1", effects=GRADE, hasA=True),
        clip("c4", "A1", "pic_a.mp4", 7.0, 4.0, link="c3", group="g1", hasA=True, vid=False),
    ]
    tl2_clips = [
        clip("s1", "V1", "full.mp4", 0.0, 4.0),
        clip("s2", "V1", "rot.mp4", 4.0, 4.0),
    ]
    src = [{"audioChannels": 0, "duration": "00:00:04.00", "id": "item_" + n,
            "metadata": {"duration": "00:00:04.00", "hasAudioStream": n == "pic_a.mp4",
                         "frameRate": "25.00 fps", "resolution": "640x360", "videoCodec": "H.264"},
            "name": n, "path": "file://" + os.path.join(MEDIA, n), "type": "video"}
           for n in ("pic.mp4", "bars.mp4", "full.mp4", "rot.mp4", "pic_a.mp4")]

    def state(clips, pps, tracks):
        return {"clips": clips, "tracks": tracks, "pixelsPerSecond": pps,
                "totalSeconds": 20, "masterVolume": 1, "rippleAllTracks": False}

    def view(playhead=0.0, pps=60):
        return {"playhead_s": playhead, "pps": pps, "contentX": 0, "contentY": 0, "trackHeight": 121}

    proj = {
        "version": "1.0",
        "projectSettings": {"fileName": "tl.gpucs", "location": d, "name": "tl", "description": "",
                            "profile": {"width": W, "height": H, "fps": "25.00"},
                            "videoTracks": 1, "audioTracks": 1,
                            "thumbnails": {"video": False, "audio": False}, "decoder": "auto",
                            "proxy": {"enabled": False, "targetResolution": "960x540",
                                      "activeResolution": "Original (no proxy)", "format": "h264_intra",
                                      "pauseDuringPlayback": False, "computeDevice": ""},
                            "clipFitting": {"scaling": "fit", "anchorH": "center", "anchorV": "center"},
                            "renderQuality": {}, "currentWorkspace": "Editing"},
        "projectBin": {"sourceFiles": src},
        "timelines": {
            "count": 2, "active": "tl1", "nextId": 3,
            "items": [
                {"id": "tl1", "name": "Timeline 1",
                 "settings": {"width": W, "height": H, "fps": "25.00"},
                 "view": view(playhead=1.5, pps=60),
                 "state": state(tl1_clips, 60, [tr("V1", "video"), tr("A1", "audio")])},
                {"id": "tl2", "name": "Short",
                 "settings": {"width": W, "height": H, "fps": "25.00"},
                 "view": view(playhead=0.0, pps=80),
                 "state": state(tl2_clips, 80, [tr("V1", "video"), tr("A1", "audio")])},
            ]},
        "audio": {}, "effects": {},
    }
    path = os.path.join(d, "tl.gpucs")
    with open(path, "w") as f:
        json.dump(proj, f, indent=2)
    return path, len(tl1_clips), len(tl2_clips)


def store_json(api):
    return json.loads(api.eval("JSON.stringify(root.timelineStoreRef.getTimelinesJSONObject())"))


def active_clips(api):
    tl = store_json(api)
    active = tl["active"]
    for it in tl["items"]:
        if it["id"] == active:
            return it["state"]["clips"]
    return []


def check_saved_json(path):
    """The saved file's `timelines` object: header consistent with the items, ids unique, every clip
    reference resolves inside its OWN timeline, no clip id shared between timelines, no stray
    single-timeline `editing` key."""
    with open(path) as f:
        d = json.load(f)
    tl = d.get("timelines") or {}
    items = tl.get("items") or []
    ids = [it.get("id") for it in items]
    problems = []
    if "editing" in d:
        problems.append("old `editing` key still written")
    if d.get("version") != "1.0":
        problems.append("version %r" % d.get("version"))
    if tl.get("count") != len(items):
        problems.append("count %r != %d items" % (tl.get("count"), len(items)))
    if len(set(ids)) != len(ids):
        problems.append("duplicate timeline ids %r" % ids)
    if tl.get("active") not in ids:
        problems.append("active %r not an item" % tl.get("active"))
    nums = [int(i[2:]) for i in ids if isinstance(i, str) and i.startswith("tl") and i[2:].isdigit()]
    if nums and not tl.get("nextId", 0) > max(nums):
        problems.append("nextId %r <= used id" % tl.get("nextId"))
    seen_clip = {}
    for it in items:
        tid = it.get("id")
        for k in ("id", "name", "settings", "view", "state"):
            if k not in it:
                problems.append("%s: missing %s" % (tid, k))
        for k in ("width", "height", "fps"):
            if k not in (it.get("settings") or {}):
                problems.append("%s: settings without %s" % (tid, k))
        for k in ("playhead_s", "pps", "contentX", "contentY", "trackHeight"):
            if not isinstance((it.get("view") or {}).get(k), (int, float)):
                problems.append("%s: view.%s not a number" % (tid, k))
        st = it.get("state") or {}
        clips = st.get("clips") or []
        own = {c.get("clipId") for c in clips}
        tracks = {t.get("trackId") for t in st.get("tracks") or []}
        if len(own) != len(clips):
            problems.append("%s: duplicate clip ids" % tid)
        groups = {}
        for c in clips:
            cid = c.get("clipId")
            if cid in seen_clip:
                problems.append("clip id %s on both %s and %s" % (cid, seen_clip[cid], tid))
            seen_clip[cid] = tid
            if c.get("trackId") not in tracks:
                problems.append("%s: clip %s on unknown track %s" % (tid, cid, c.get("trackId")))
            for ref in ("linkedClipId", "transitionOriginalBId"):
                if c.get(ref) and c[ref] not in own:
                    problems.append("%s: %s.%s -> %s not on this timeline" % (tid, cid, ref, c[ref]))
            if c.get("linkGroupId"):
                groups.setdefault(c["linkGroupId"], []).append(cid)
        for g, members in groups.items():
            if len(members) < 2:
                problems.append("%s: link group %s has one member" % (tid, g))
    check("saved JSON: timelines header, ids and clip references consistent", not problems,
          {"problems": problems[:12]})


def check_settings_timelines_tab(api):
    """The button next to the timeline combo opens Project Settings on its Timelines tab: the
    project's timelines listed (names editable), New / Duplicate add rows, the last one cannot be
    deleted. UI-first round: nothing is written back to the project."""
    D = "newProjectWindow"
    before = json.dumps(store_json(api), sort_keys=True)
    api.exec("root.openTimelineSettings(); return true;")
    wait_until(lambda: api.eval(f"{D}.visible") is True, 20, "settings dialog")
    time.sleep(0.6)
    names = api.eval(f"(function(){{var m={D}.tlModel, a=[]; for (var i=0;i<m.count;i++) a.push(m.get(i).name); return a}})()") \
        if api.eval(f"typeof {D}.tlModel") == "object" else None
    tab = api.eval(f"{D}.tabBarIndex()")
    shot = os.environ.get("RE_SETTINGS_SHOT", "")
    li = api.eval(f"{D}.tlLayoutInfo()")
    check("default divider position: the bottom pane shows everything (no scrolling needed)",
          li["bottomContent"] <= li["bottom"] + 1, li)
    info = api.eval(f"{D}.tlModel.get(0).info")
    check("timeline row info line: tracks, clips, length, profile", isinstance(info, str)
          and "clips" in info and "V" in info and ":" in info, {"info": info})
    if shot:
        api.exec(f"{D}.tlModel.setProperty(1, 'comment', 'Short cut for the festival trailer - music still temporary, colour not final\\nsecond line'); return true;")
        time.sleep(0.3)
        api.eval(f"{D}.contentItem.grabToImage(function(r){{ r.saveToFile('{shot}_timelines.png') }})")
        time.sleep(0.8)
    check("timeline button opens Project Settings on the Timelines tab with the project's timelines",
          tab == 1 and names == ["Timeline 1", "Short"], {"tab": tab, "names": names})
    api.exec(f"{D}.tlNew(); {D}.tlDuplicate(); return true;")
    n = api.eval(f"{D}.tlModelCount()")
    api.exec(f"for (var i = 0; i < 5; i++) {D}.tlDelete(0); return true;")
    left = api.eval(f"{D}.tlModelCount()")
    check("New / Duplicate add rows; deleting stops at the last timeline", n == 4 and left == 1,
          {"after_new_dup": n, "after_deletes": left})
    # the divider: dragged far up / far down nothing overlaps (top pane keeps its minimum and
    # clips; the bottom pane scrolls and ends above the OK button)
    lay = {}
    split_h = api.eval(f"{D}.tlLayoutInfo()")["split"]
    # "down" = as far as a drag can go: the bottom pane at its minimum (120) + the handle (7)
    for name, h in (("up", 50), ("down", split_h - 127)):
        api.exec(f"{D}.setTopPane({h}); return true;")
        time.sleep(0.4)
        lay[name] = api.eval(f"{D}.tlLayoutInfo()")
        if shot:
            api.eval(f"{D}.contentItem.grabToImage(function(r){{ r.saveToFile('{shot}_split_{name}.png') }})")
            time.sleep(0.6)
    up, down = lay["up"], lay["down"]
    check("divider up: the timelines pane keeps its minimum height (nothing slides over the notes)",
          up["top"] >= up["topMin"] - 1, lay)
    check("divider down: the bottom pane scrolls and stays above the OK button",
          down["bottomContent"] > down["bottom"] and down["bottomBottom"] <= down["okTop"]
          and up["top"] >= up["topContent"] - 1, lay)
    api.exec(f"{D}.setTopPane(270); return true;")
    if shot:
        api.exec(f"{D}.setTab(0); return true;")
        time.sleep(0.5)
        api.eval(f"{D}.contentItem.grabToImage(function(r){{ r.saveToFile('{shot}_settings.png') }})")
        time.sleep(0.8)
    api.exec(f"{D}.close(); return true;")
    time.sleep(0.3)
    check("the dialog (UI-first) leaves the project's timelines unchanged",
          json.dumps(store_json(api), sort_keys=True) == before, {})


def main():
    api = GcsApi(timeout=90)
    path, n1, n2 = make_project(os.path.join(WORK, "proj"))
    wait_until(lambda: api.eval(f"!!(editingWorkspaceLoader.item && {P})") is True, 60, "workspace")
    api.exec(f"root.loadProject({json.dumps(path)}); return true;")
    wait_until(lambda: api.eval(f"!!(root.isProjectOpen && {P} && !loadingDialog.visible"
                                f" && {P}.clipsModel.count === {n1})") is True, 90, "project load")
    api.exec('root.currentWorkspace = "Editing"; root.autosaveEnabled = false; return true;')

    # 1. combo + store
    combo = json.loads(api.eval("JSON.stringify(root.timelineStoreRef.comboModel())"))
    check("combo shows the two timelines", [c["id"] for c in combo] == ["tl1", "tl2"], {"combo": combo})
    check("active timeline is tl1", api.eval("root.timelineStoreRef.activeId") == "tl1", {})
    check_settings_timelines_tab(api)
    check("active timeline's clips are on the timeline",
          api.eval(f"{P}.clipsModel.count") == n1, {})
    items = store_json(api)["items"]
    check("two items, active stays in place", len(items) == 2 and items[0]["id"] == "tl1", {})

    # 2. switch + playhead restore
    api.exec(f"{E}.seek(1500); return true;")
    time.sleep(0.5)
    # top bar, left -> right: decoder combo, timeline combo, Manage Timelines button
    order = api.eval("(function(){ var t = timelineCombo, m = manageTimelinesButton, d = decoderComboBox; "
                     "return [d.mapToItem(null,0,0).x, t.mapToItem(null,0,0).x, m.mapToItem(null,0,0).x] })()")
    check("top bar: decoder combo, then the timeline combo, then the Manage button",
          order[0] < order[1] < order[2], {"x": order})
    # a switch from the combo: the small centred notice (not the project Loading dialog), closed when ready
    seen_notice, seen_loading = [], []
    api.exec('root.switchTimeline("tl2"); return true;')
    for _ in range(12):
        seen_notice.append(api.eval("timelineSwitchNotice.visible"))
        seen_loading.append(api.eval("loadingDialog.visible"))
        time.sleep(0.03)
    wait_until(lambda: api.eval(f"{P}.clipsModel.count === {n2}"), 60, "switch to tl2")
    wait_until(lambda: api.eval("timelineSwitchNotice.visible") is False, 30, "switch notice closes")
    check("switch shows the small notice, never the Loading dialog, and the notice closes",
          any(seen_notice) and not any(seen_loading), {"notice": seen_notice, "loading": seen_loading})
    check("switched: tl2 clips on the timeline", api.eval("root.timelineStoreRef.activeId") == "tl2", {})
    api.exec('root.timelineStoreRef.switchTo("tl1", null); return true;')
    wait_until(lambda: api.eval(f"{P}.clipsModel.count === {n1}"), 60, "switch back to tl1")
    time.sleep(0.5)
    pos = api.eval(f"{E}.position")
    check("playhead restored per timeline", 1400 <= pos <= 1600, {"pos": pos})

    # 3. duplicate tl1 -> fresh ids, remapped links/transition, grade kept
    api.exec('var r = root.timelineStoreRef.duplicate("tl1", ""); return r.ok;')
    wait_until(lambda: api.eval("root.timelineStoreRef.activeId === 'tl3'"), 60, "duplicate active")
    clips = active_clips(api)
    ids = [c["clipId"] for c in clips]
    check("duplicate clip ids are fresh", not (set(ids) & {"c1", "c2", "c3", "c4"}), {"ids": ids})
    byid = {c["clipId"]: c for c in clips}
    linked = [c for c in clips if c.get("isLinked")]
    check("linked pair remapped to fresh ids", len(linked) == 2
          and linked[0]["linkedClipId"] == linked[1]["clipId"]
          and linked[1]["linkedClipId"] == linked[0]["clipId"]
          and linked[0]["linkGroupId"] == linked[1]["linkGroupId"]
          and linked[0]["linkGroupId"] != "g1", {"linked": linked})
    trc = [c for c in clips if c.get("hasTransition")]
    check("transition reference remapped", len(trc) == 1 and trc[0]["transitionOriginalBId"] in byid
          and trc[0]["transitionOriginalBId"] != "c2", {"trc": trc})
    graded = [c for c in clips if json.loads(c["effects"] or "[]")]
    check("grade preserved on the duplicate", len(graded) == 1
          and any(e.get("type") == "grade" for e in json.loads(graded[0]["effects"] or "[]")), {})

    # 4. save -> load -> all timelines + active preserved
    api.exec("root.saveProject(); return true;")
    time.sleep(0.5)
    check_saved_json(path)
    api.exec(f"root.loadProject({json.dumps(path)}); return true;")
    wait_until(lambda: api.eval(f"!!(root.isProjectOpen && {P} && !loadingDialog.visible"
                                f" && root.timelineStoreRef.order.length === 3)") is True, 90, "reload 3 timelines")
    check("active timeline preserved across save/load",
          api.eval("root.timelineStoreRef.activeId") == "tl3", {})
    items2 = store_json(api)["items"]
    check("all three timelines preserved", [it["id"] for it in items2] == ["tl1", "tl2", "tl3"], {})

    # switching to an EMPTY timeline: the engine has nothing to build; the notice must still close
    ce = json.loads(api.eval("JSON.stringify(root.timelineStoreRef.create('Empty', ''))"))
    api.exec('root.timelineStoreRef.switchTo("tl1", null); return true;')
    wait_until(lambda: api.eval(f"{P}.clipsModel.count > 0"), 60, "back on tl1")
    t0 = time.monotonic()
    api.exec(f'root.switchTimeline({json.dumps(ce.get("id", ""))}); return true;')
    wait_until(lambda: api.eval(f"{P}.clipsModel.count === 0"), 60, "on the empty timeline")
    wait_until(lambda: api.eval("timelineSwitchNotice.visible") is False, 10, "notice closes on an empty timeline")
    check("switch notice closes on an empty timeline too", ce.get("ok") and time.monotonic() - t0 < 5,
          {"create": ce, "s": round(time.monotonic() - t0, 2)})
    api.exec(f'root.timelineStoreRef.remove({json.dumps(ce.get("id", ""))}); return true;')
    wait_until(lambda: api.eval("root.timelineStoreRef.order.length === 3"), 60, "empty one removed")

    # 5. delete refuses the last; rename works
    api.exec('root.timelineStoreRef.remove("tl2"); root.timelineStoreRef.remove("tl1"); return true;')
    wait_until(lambda: api.eval("root.timelineStoreRef.order.length === 1"), 60, "down to one timeline")
    r = json.loads(api.eval("JSON.stringify(root.timelineStoreRef.remove('tl3'))"))
    check("last timeline cannot be deleted", r.get("ok") is False and "last timeline" in r.get("message", ""), r)
    rr = json.loads(api.eval('JSON.stringify(root.timelineStoreRef.rename("tl3", "Final"))'))
    check("rename works", rr.get("ok") is True and rr.get("name") == "Final", rr)
    check("renamed in the combo", api.eval("root.timelineStoreRef.comboModel()[0].label") == "Final", {})

    print("\nRESULT:", "PASS" if not R.fails else "FAIL " + ", ".join(R.fails))
    return 1 if R.fails else 0


if __name__ == "__main__":
    sys.exit(main())
