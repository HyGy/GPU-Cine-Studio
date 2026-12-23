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
  6. a legacy (`editing` key) file is refused with a clear message;
  7. every timeline has its own undo / redo history (check_undo_per_timeline);
  8. a media relink reaches every timeline (check_relink_all_timelines).
"""
import json
import shutil
import os
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.append(os.path.join(HERE, "..", "ui"))
sys.path.insert(0, HERE)
from gcs_api import GcsApi, settle  # noqa: E402
import test_app_render as R  # noqa: E402

WORK, MEDIA = R.WORK, R.MEDIA
P, E = R.P, R.E
W, H, FPS = R.W, R.H, R.FPS
check = R.check
wait_until = R.wait_until

# a real transform on tl2's first clip (the per-timeline Rescale check)
XFORM = json.dumps([{"id": "fx_t", "type": "transform", "name": "transform", "enabled": True,
                     "params": {"fposx": 10, "fposy": 20, "fwidth": 320, "fheight": 180}}])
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
        clip("s1", "V1", "full.mp4", 0.0, 4.0, effects=XFORM),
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
    settle()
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
        settle()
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
    api.exec(f"{D}.guardBypass = true; {D}.close(); return true;")   # the rows were edited: discard without the question
    settle()
    check("the dialog (UI-first) leaves the project's timelines unchanged",
          json.dumps(store_json(api), sort_keys=True) == before, {})


D = "newProjectWindow"
RS = "renderWorkspaceLoader.item.settingsPanel"
TINY = "Tiny 320x180"


def item(api, tid):
    for it in store_json(api)["items"]:
        if it["id"] == tid:
            return it
    return None


def tracks_of(it):
    return [t["trackId"] for t in it["state"]["tracks"]]


def open_dialog(api):
    api.exec("root.openTimelineSettings(); return true;")
    wait_until(lambda: api.eval(f"{D}.visible") is True, 20, "settings dialog")
    settle()


def press_ok(api, answers=()):
    """OK; answers the Rescale questions in order; returns the question texts seen."""
    api.exec(f"{D}.pressOkForTests(); return true;")
    seen = []
    for a in answers:
        wait_until(lambda: api.eval(f"{D}.rescaleQuestionForTests().open") is True, 10, "rescale question")
        seen.append(api.eval(f"{D}.rescaleQuestionForTests()"))
        api.exec(f"{D}.answerRescaleForTests({json.dumps(a)}); return true;")
        wait_until(lambda: api.eval(f"{D}.rescaleQuestionForTests().open") is False, 10, "rescale question closes")
        settle()
    wait_until(lambda: api.eval(f"{D}.visible") is False, 20, "dialog closes on OK")
    return seen


def canvas(api):
    return api.eval(f"[{E}.canvasWidth, {E}.canvasHeight, String(Backend.getSetting('project/width','')),"
                    f" String(Backend.getSetting('project/fitScaling',''))]")


def wait_canvas(api, w, h, timeout=30):
    """The engine may still hold the new clip list back (an async seek in flight - it replays it
    when the pipeline is idle again): wait for the canvas it actually built."""
    try:
        wait_until(lambda: api.eval(f"{E}.canvasWidth === {w} && {E}.canvasHeight === {h}"
                                    f" && {E}.commitStats().inFlight === false") is True, timeout, "canvas %dx%d" % (w, h))
    except TimeoutError:
        pass
    return canvas(api)


def switch(api, tid, nclips):
    api.exec(f"root.timelineStoreRef.switchTo({json.dumps(tid)}, null); return true;")
    wait_until(lambda: api.eval(f"root.timelineStoreRef.activeId === {json.dumps(tid)} && {P}.clipsModel.count === {nclips}"),
               60, "switch to " + tid)
    wait_until(lambda: api.eval(f"{E}.commitStats().inFlight === false"), 60, "engine idle after switch")
    settle()


def render_res(api):
    wait_until(lambda: api.eval(f"!!{RS}") is True, 60, "render workspace")
    return [api.eval(f"{RS}.resolutionTextForTests()"), api.eval(f"{RS}.framerateTextForTests()")]


def probe(path):
    out = subprocess.run(["ffprobe", "-v", "error", "-select_streams", "v:0", "-show_entries",
                          "stream=width,height:format=duration", "-of", "json", path],
                         capture_output=True, text=True).stdout
    d = json.loads(out or "{}")
    st = (d.get("streams") or [{}])[0]
    return st.get("width"), st.get("height"), float((d.get("format") or {}).get("duration", 0) or 0)


def check_timelines_wiring(api):
    """Project Settings > Timelines wired to the store (plan_timelines_wiring.md tests 1-6) on a
    fresh copy of the fixture: tl1 640x360 fit (active), tl2 "Short" with a transformed clip."""
    path, n1, n2 = make_project(os.path.join(WORK, "proj2"))
    api.exec(f"root.loadProject({json.dumps(path)}); return true;")
    wait_until(lambda: api.eval(f"!!(root.isProjectOpen && {P} && !loadingDialog.visible"
                                f" && root.timelineStoreRef.order.length === 2 && {P}.clipsModel.count === {n1})") is True,
               90, "proj2 load")
    api.exec('root.currentWorkspace = "Editing"; root.autosaveEnabled = false; return true;')
    settle()
    api.exec(f"Backend.profileStore.removeCustom({json.dumps(TINY)}); "
             f"return Backend.profileStore.addCustom({{name: {json.dumps(TINY)}, w: 320, h: 180, fps: '25', description: ''}});")

    # ---- 1. dialog edits, applied on OK
    open_dialog(api)
    api.exec(f"{D}.tlModel.setProperty(1, 'name', 'Short cut'); {D}.tlModel.setProperty(1, 'comment', 'festival notes'); "
             f"{D}.tlSelect(1); return true;")
    sp_existing = api.eval(f"{D}.trackSpinInfoForTests()")
    check("existing timeline: track spin boxes disabled, showing its real counts (V1 A1)",
          sp_existing["enabled"] is False and sp_existing["v"] == 1 and sp_existing["a"] == 1
          and "Editing workspace" in sp_existing["tip"], sp_existing)
    picked = api.eval(f"{D}.pickProfileForTests({json.dumps(TINY)})")
    api.exec(f"{D}.setFitForTests('fill', 'center', 'center'); return true;")
    api.exec(f"{D}.tlNew(); return true;")
    new_row = api.eval(f"(function(){{var r={D}.tlModel.get({D}.tlModel.count-1); return [r.pw, r.ph, r.fitS, {D}.selectedProfileNameForTests()]}})()")
    sp_new = api.eval(f"{D}.trackSpinInfoForTests()")
    api.exec(f"{D}.setTrackCountsForTests(3, 1); return true;")
    api.exec(f"{D}.tlSelect(0); {D}.tlDuplicate(); return true;")
    sp_dup = api.eval(f"{D}.trackSpinInfoForTests()")
    check("New: profile = the last picked (Tiny), fit = the active timeline's; New rows' track counts editable",
          picked and new_row[:2] == ["320", "180"] and new_row[3] == TINY and new_row[2] == "fit"
          and sp_new["enabled"] is True, {"new_row": new_row, "spin": sp_new})
    check("Duplicate row: track spin boxes disabled, showing the source's counts",
          sp_dup["enabled"] is False and sp_dup["v"] == 1 and sp_dup["a"] == 1, sp_dup)
    seen = press_ok(api, ["rescale"])
    check("profile change of a NON-active timeline asks Rescale/Keep naming the timeline",
          len(seen) == 1 and "Short cut" in seen[0]["text"] and "640x360" in seen[0]["text"]
          and "320x180" in seen[0]["text"], {"seen": seen})
    settle()
    tl = store_json(api)
    ids = [it["id"] for it in tl["items"]]
    t2, t3, t4 = item(api, "tl2"), item(api, "tl3"), item(api, "tl4")
    check("OK applies: order kept (tl1, tl2, New, Duplicate), rename + notes, active unchanged",
          ids == ["tl1", "tl2", "tl3", "tl4"] and t2["name"] == "Short cut" and t2["comment"] == "festival notes"
          and t3["name"] == "Timeline 3" and t4["name"] == "Timeline 1 copy" and tl["active"] == "tl1",
          {"ids": ids, "names": [it["name"] for it in tl["items"]], "active": tl["active"]})
    combo = json.loads(api.eval("JSON.stringify(root.timelineStoreRef.comboModel())"))
    check("timeline combo shows the new names", [c["label"] for c in combo] == ["Timeline 1", "Short cut", "Timeline 3", "Timeline 1 copy"],
          {"combo": combo})
    check("New timeline: Tiny profile, fit of the active, created with exactly V3 A1",
          t3["settings"]["width"] == 320 and t3["settings"]["height"] == 180 and t3["settings"]["fit"]["scaling"] == "fit"
          and tracks_of(t3) == ["V3", "V2", "V1", "A1"] and not t3["state"]["clips"],
          {"settings": t3["settings"], "tracks": tracks_of(t3)})
    dclips = t4["state"]["clips"]
    check("Duplicate: clips copied with fresh ids, the source's tracks and settings",
          len(dclips) == n1 and not ({c["clipId"] for c in dclips} & {"c1", "c2", "c3", "c4"})
          and tracks_of(t4) == ["V1", "A1"] and t4["settings"]["width"] == W,
          {"ids": [c["clipId"] for c in dclips], "tracks": tracks_of(t4), "settings": t4["settings"]})
    s1 = next(c for c in t2["state"]["clips"] if c["clipId"] == "s1")
    xp = json.loads(s1["effects"])[0]["params"]
    check("Rescale on a stored timeline: 640x360 -> 320x180 halves the transform",
          t2["settings"]["width"] == 320 and abs(xp["fposx"] - 5) < 0.01 and abs(xp["fposy"] - 10) < 0.01
          and abs(xp["fwidth"] - 160) < 0.01 and abs(xp["fheight"] - 90) < 0.01
          and t2["settings"]["fit"]["scaling"] == "fill", {"params": xp, "settings": t2["settings"]})
    check("the active timeline keeps its canvas (640x360, fit)", canvas(api)[:4] == [W, H, str(W), "fit"],
          {"canvas": canvas(api)})

    # ---- 2/4. per-timeline profile + fit on switch; Render tab defaults follow
    switch(api, "tl2", n2)
    c2 = wait_canvas(api, 320, 180)
    tip = api.eval("timelineCombo.ToolTip.text")
    rr2 = render_res(api)
    check("switch to tl2: canvas 320x180, project/width 320, fit 'fill', combo tooltip = notes",
          c2 == [320, 180, "320", "fill"] and tip == "festival notes", {"canvas": c2, "tooltip": tip})
    check("Render tab resolution / frame rate follow the active timeline (tl2)",
          rr2[0].startswith("320x180") and rr2[1].startswith("25"), {"render": rr2})
    switch(api, "tl1", n1)
    c1 = wait_canvas(api, W, H)
    rr1 = render_res(api)
    check("back on tl1: canvas 640x360, fit 'fit', Render tab 640x360",
          c1 == [W, H, str(W), "fit"] and rr1[0].startswith("640x360"), {"canvas": c1, "render": rr1})

    # ---- 5. render of tl2; switching while it renders does not change the job
    switch(api, "tl2", n2)
    out_dir = os.path.join(WORK, "render")
    os.makedirs(out_dir, exist_ok=True)
    out = os.path.join(out_dir, "short.mp4")
    if os.path.exists(out):
        os.remove(out)
    backend = api.eval(f"{RS}.selectCpuEncoderForTests()")
    api.exec(f"{RS}.resetToProjectProfile(); {RS}.setOutputForTests({json.dumps(out_dir)}, 'short.mp4'); return true;")
    api.exec(f"{RS}.doStartRender({json.dumps(out)}); return true;")
    settle()
    row = api.eval("(function(){var m=renderWorkspaceLoader.item.jobsPanel.jobsModel; "
                   "return m.count ? {name: m.get(0).timelineName, res: m.get(0).resolution} : null})()")
    switch(api, "tl1", n1)
    wait_until(lambda: R.jobs_idle(api) is True, 600, "render finished")
    st = api.eval("renderWorkspaceLoader.item.jobsPanel.jobsModel.get(0).status")
    w, h, dur = probe(out) if os.path.exists(out) else (None, None, 0)
    check("render job row names the timeline; output = tl2 (320x180, 8 s) although tl1 became active",
          row and row["name"] == "Short cut" and st == "Finished" and (w, h) == (320, 180) and abs(dur - 8.0) < 0.3,
          {"row": row, "status": st, "size": [w, h], "duration": dur, "backend": backend})

    # ---- 1. delete the ACTIVE timeline in the dialog -> the next row becomes active
    open_dialog(api)
    api.exec(f"{D}.tlDelete(0); return true;")
    press_ok(api)
    wait_until(lambda: api.eval(f"root.timelineStoreRef.activeId === 'tl2' && {P}.clipsModel.count === {n2}"), 60,
               "active deleted -> tl2")
    wait_until(lambda: api.eval(f"{E}.commitStats().inFlight === false"), 60, "engine idle")
    settle()
    ids = [it["id"] for it in store_json(api)["items"]]
    cd = wait_canvas(api, 320, 180)
    check("deleting the active timeline in the dialog: tl1 gone, tl2 active with its own canvas",
          ids == ["tl2", "tl3", "tl4"] and cd == [320, 180, "320", "fill"],
          {"ids": ids, "canvas": cd})

    # ---- 6. save + reopen
    api.exec("root.saveProject(); return true;")
    settle()
    check_saved_json(path)
    with open(path) as f:
        saved = json.load(f)
    ps = saved["projectSettings"]
    check("saved projectSettings profile/fit = the active timeline's",
          str(ps["profile"]["width"]) == "320" and ps["clipFitting"]["scaling"] == "fill", {"ps": ps["profile"], "fit": ps["clipFitting"]})
    # load something else first, so the reload really restores the profile
    switch(api, "tl4", n1)
    api.exec("root.saveProject(); return true;")
    settle()
    switch(api, "tl2", n2)          # 320x180 live; the reload must bring tl4's 640x360 back
    api.exec(f"root.loadProject({json.dumps(path)}); return true;")
    wait_until(lambda: api.eval(f"!!(root.isProjectOpen && {P} && !loadingDialog.visible"
                                f" && root.timelineStoreRef.order.length === 3 && {P}.clipsModel.count === {n1})") is True,
               90, "reload")
    wait_until(lambda: api.eval(f"{E}.commitStats().inFlight === false"), 60, "engine idle")
    settle()
    tl = store_json(api)
    t2, t3 = item(api, "tl2"), item(api, "tl3")
    check("save + reopen: names, notes, per-timeline settings and tracks persist",
          [it["name"] for it in tl["items"]] == ["Short cut", "Timeline 3", "Timeline 1 copy"]
          and t2["comment"] == "festival notes" and t2["settings"]["width"] == 320
          and t2["settings"]["fit"]["scaling"] == "fill" and t3["settings"]["width"] == 320
          and tracks_of(t3) == ["V3", "V2", "V1", "A1"], {"items": [(it["name"], it["settings"]) for it in tl["items"]]})
    cl = wait_canvas(api, W, H)
    check("after load the active timeline's profile is live (tl4: 640x360, fit)",
          tl["active"] == "tl4" and cl == [W, H, str(W), "fit"], {"active": tl["active"], "canvas": cl})
    if os.environ.get("RE_SETTINGS_SHOT", ""):
        open_dialog(api)
        api.exec(f"{D}.tlSelect(1); return true;")
        time.sleep(0.5)
        api.eval(f"{D}.contentItem.grabToImage(function(r){{ r.saveToFile('{os.environ['RE_SETTINGS_SHOT']}_wired.png') }})")
        time.sleep(0.8)
        api.exec(f"{D}.close(); return true;")


def history(api):
    """[undo entries, redo entries] of the live history: label, ts, source, clientName, in order."""
    return api.eval(f"[{P}.undoHistory.undoEntries(), {P}.undoHistory.redoEntries()]")


def labels(api):
    return api.eval(f"[{P}.undoHistory.undoLabels(), {P}.undoHistory.redoLabels()]")


def stored(api):
    return api.eval(f"{P}.undoHistory.storedIds()")


def clip_ids(api):
    return api.eval(f"{P}.clipsArray().map(function(c) {{ return c.clipId }}).sort()")


def engine_layout(api):
    """What GES really holds: [layer, kind, start, inpoint, duration] of every clip."""
    wait_until(lambda: api.eval(f"{E}.previewSettled()") is True, 60, "engine idle")     # no clip list held back
    return api.eval(f"{E}.gesLayoutDebug().map(function(m) {{ return [m.layer, m.kind, m.startNs, m.inpointNs, m.durationNs] }})")


def wait_layout(api, want):
    try:
        wait_until(lambda: engine_layout(api) == want, 20, "engine layout")
    except TimeoutError:
        pass
    return engine_layout(api)


def steps(api, name, n):
    for _ in range(n):
        api.exec(f"{P}.{name}(); return true;")
        settle()


def fx(value):
    return json.dumps([{"id": "fx_b", "type": "brightness", "name": "Brightness", "enabled": True,
                        "params": {"brightness": value}}])


def write_fx(api, cid, value, label):
    api.exec(f"return {P}.writeClipEffects({json.dumps(cid)}, {fx(value)}, {json.dumps(label)});")
    settle()


def load_fixture(api, sub, edit=None):
    """edit(text) -> text: changes the project file before it is opened."""
    path, n1, n2 = make_project(os.path.join(WORK, sub))
    if edit:
        with open(path) as f:
            text = edit(f.read())
        with open(path, "w") as f:
            f.write(text)
    api.exec(f"root.loadProject({json.dumps(path)}); return true;")
    wait_until(lambda: api.eval(f"!!(root.isProjectOpen && {P} && !loadingDialog.visible"
                                f" && Backend.getSetting('project/location','') === {json.dumps(os.path.dirname(path))}"
                                f" && root.timelineStoreRef.order.length === 2 && {P}.clipsModel.count === {n1})") is True,
               90, sub + " load")
    api.exec('root.currentWorkspace = "Editing"; root.autosaveEnabled = false; return true;')
    settle()
    return path, n1, n2


def check_undo_per_timeline(api):
    """Own undo / redo history per timeline, for this run only."""
    S = "root.timelineStoreRef"
    buttons = "[undoBtn.enabled, redoBtn.enabled]"
    path, n1, n2 = load_fixture(api, "proj3")
    check("a freshly opened project has no history", labels(api) == [[], []] and stored(api) == [], {"labels": labels(api)})

    # ---- A / B / A
    a_ids, a_layout = clip_ids(api), engine_layout(api)
    r = api.tool("delete_clips", {"clipIds": ["c3"]}, source="ai", client="claude")
    settle()
    write_fx(api, "c2", 0.6, "Edit A2")
    write_fx(api, "c2", 0.7, "Edit A3")
    steps(api, "undo", 1)
    a_hist, a_state, a_cut = history(api), api.eval(f"{P}.serializeTimelineState()"), engine_layout(api)
    check("tl1: 2 undo steps (the first by the AI client) and 1 redo step",
          r.get("ok") and len(a_hist[0]) == 2 and a_hist[0][0]["source"] == "ai" and a_hist[0][0]["clientName"] == "claude"
          and [e["label"] for e in a_hist[1]] == ["Edit A3"] and a_cut != a_layout, {"history": a_hist})

    busy = api.exec(f"{P}.beginUndoableEdit(); var r = {S}.switchTo('tl2', null); {P}.abortUndoableEdit(); return [r, {S}.activeId];")
    check("no switch while an edit scope is open", busy[0].get("code") == "busy" and busy[1] == "tl1"
          and history(api) == a_hist, {"busy": busy})

    now = api.exec(f"{S}.switchTo('tl2', null); return [{P}.undoCount, {P}.redoCount, {buttons}, {S}.activeId];")
    check("switch to tl2: no history there, Undo / Redo buttons off at once", now == [0, 0, [False, False], "tl2"], {"now": now})
    b_ids, b_layout = clip_ids(api), engine_layout(api)
    steps(api, "undo", 1)
    check("undo on tl2 does not touch it", clip_ids(api) == b_ids == ["s1", "s2"], {"ids": clip_ids(api)})
    api.exec(f"return {P}.deleteClipById('s1', true);")
    settle()
    write_fx(api, "s2", 0.5, "Edit B2")
    b_hist, b_cut = history(api), engine_layout(api)

    now = api.exec(f"{S}.switchTo('tl1', null); return [{P}.undoCount, {P}.redoCount, {buttons}];")
    check("back on tl1: counts and buttons follow at once", now == [2, 1, [True, True]], {"now": now})
    check("back on tl1: exactly its own history (labels, order, times, source, client, redo)",
          history(api) == a_hist, {"was": a_hist, "is": history(api)})
    check("the round trip keeps tl1's clips (model and engine)",
          json.loads(api.eval(f"{P}.serializeTimelineState()")) == json.loads(a_state) and wait_layout(api, a_cut) == a_cut,
          {"want": a_cut, "layout": engine_layout(api)})
    steps(api, "undo", 2)
    lay = wait_layout(api, a_layout)
    check("undo after the switch restores tl1's clips in the model and in the engine",
          clip_ids(api) == a_ids and lay == a_layout, {"ids": clip_ids(api), "want": a_layout, "is": lay})
    steps(api, "redo", 3)
    lay = wait_layout(api, a_cut)
    val = api.eval(f"{P}.clipEffects('c2')[0].params.brightness")
    check("redo after the switch: all three edits again", labels(api) == [[e["label"] for e in a_hist[0]] + ["Edit A3"], []]
          and lay == a_cut and val == 0.7, {"labels": labels(api), "brightness": val})

    switch(api, "tl2", n2 - 1)
    check("tl1's undo / redo left tl2's history and clips alone",
          history(api) == b_hist and clip_ids(api) == ["s2"] and wait_layout(api, b_cut) == b_cut,
          {"was": b_hist, "is": history(api), "ids": clip_ids(api), "want": b_cut, "layout": engine_layout(api)})
    steps(api, "undo", 2)
    lay = wait_layout(api, b_layout)
    check("tl2: undo restores its own clips in the model and in the engine",
          clip_ids(api) == b_ids and lay == b_layout, {"ids": clip_ids(api), "want": b_layout, "is": lay})

    # ---- new / duplicate / delete
    dup = api.exec(f"var r = {S}.duplicate('tl1', ''); return [r.id, {P}.undoCount, {P}.redoCount];")
    wait_until(lambda: api.eval(f"{E}.commitStats().inFlight === false"), 60, "engine idle")
    settle()
    new = api.exec(f"var r = {S}.create('', ''); return [r.id, {P}.undoCount, {P}.redoCount];")
    settle()
    check("a duplicate and a new timeline start with an empty history", dup[1:] == [0, 0] and new[1:] == [0, 0]
          and stored(api) == ["tl1", "tl2"], {"dup": dup, "new": new, "stored": stored(api)})
    api.exec(f"{P}.addTrack('Video', ''); return true;")
    settle()
    had = labels(api)
    api.exec(f"return {S}.remove({json.dumps(new[0])});")                       # the active one, with a history
    settle()
    check("deleting a timeline drops its history", len(had[0]) == 1 and new[0] not in stored(api), {"had": had, "stored": stored(api)})
    again = api.exec(f"var r = {S}.create('', ''); return [r.id, {P}.undoCount, {P}.redoCount];")
    settle()
    check("a timeline made after the delete has no old history", again[1:] == [0, 0], {"new": again})
    api.exec(f"{S}.remove({json.dumps(again[0])}); {S}.remove({json.dumps(dup[0])}); return true;")
    wait_until(lambda: api.eval(f"{S}.order.length === 2"), 60, "two timelines left")

    # ---- canvas change (Project Settings > Timelines): one undo step of THAT timeline
    def tf():
        return api.eval(f"{P}.clipEffects('s1')[0].params")

    def look():
        """(canvas the engine built, project profile + fit), transform"""
        settle()
        return [canvas(api), item(api, "tl2")["settings"], tf()]

    def step(name, w, h):
        api.exec(f"{P}.{name}(); return true;")
        wait_canvas(api, w, h)
        return look()

    size = "Change timeline size"
    switch(api, "tl2", n2)
    write_fx(api, "s2", 0.4, "Edit B3")
    v0 = look()
    w0, h0 = v0[0][:2]
    switch(api, "tl1", clip_count(api, "tl1"))
    a_labels, a_canvas = labels(api), canvas(api)
    open_dialog(api)
    api.exec(f"{D}.tlSelect(1); {D}.pickProfileForTests({json.dumps(TINY)}); return true;")
    press_ok(api, ["keep"])
    settle()
    r = api.exec(f"return {S}.setSettings('tl2', {{width: 640, height: 360, rescale: true}});")
    check("size changes of a stored timeline leave the active one's canvas and history alone",
          r.get("rescaledClips") == 1 and labels(api) == a_labels and canvas(api) == a_canvas, {"r": r, "labels": labels(api)})
    switch(api, "tl2", n2)
    wait_canvas(api, 640, 360)
    v2, lab = look(), labels(api)
    check("each one is an undo step there, after the earlier edit", lab[0][-3:] == ["Edit B3", size, size], {"labels": lab})
    v1 = step("undo", 320, 180)
    check("undo of the Rescale: the old size and the old transforms together",
          v1[0][:2] == [320, 180] and v1[2] == v0[2] and abs(v2[2]["fwidth"] - 2 * v1[2]["fwidth"]) < 0.01, {"v0": v0, "v1": v1, "v2": v2})
    u0 = step("undo", w0, h0)
    check("undo of 'Keep as is': the first size again", u0 == v0, {"was": v0, "is": u0})
    steps(api, "undo", 1)
    check("the next undo is the edit before the size change",
          api.eval(f"{P}.clipEffects('s2')").__len__() == 0 or api.eval(f"{P}.clipEffects('s2')[0].params.brightness") != 0.4,
          {"labels": labels(api)})
    steps(api, "redo", 1)
    r1, r2 = step("redo", 320, 180), step("redo", 640, 360)
    check("redo: edit, size, size again", r1 == v1 and r2 == v2 and labels(api) == lab, {"r1": r1, "r2": r2, "labels": labels(api)})

    # the active timeline, through the dialog
    write_fx(api, "s2", 0.3, "Edit B4")
    before = look()
    open_dialog(api)
    api.exec(f"{D}.tlSelect(1); {D}.pickProfileForTests({json.dumps(TINY)}); return true;")
    press_ok(api, ["rescale"])
    wait_canvas(api, 320, 180)
    after = look()
    check("Rescale on the active timeline: transforms scaled, ONE new step",
          abs(after[2]["fwidth"] - before[2]["fwidth"] / 2) < 0.01 and labels(api)[0] == lab[0] + ["Edit B4", size],
          {"before": before, "after": after, "labels": labels(api)})
    back = step("undo", 640, 360)
    fwd = step("redo", 320, 180)
    check("its undo and redo", back == before and fwd == after, {"back": back, "fwd": fwd})
    open_dialog(api)
    press_ok(api, [])
    settle()
    check("OK without a change makes no step", labels(api)[0] == lab[0] + ["Edit B4", size], {"labels": labels(api)})

    # ---- never saved; another project (same timeline ids) starts clean
    write_fx(api, "s2", 0.2, "Edit B5")
    api.exec("root.saveProject(); return true;")
    settle()
    with open(path) as f:
        text = f.read()
    check("the project file holds no history", "Edit A2" not in text and "Edit B5" not in text, {})
    load_fixture(api, "proj4")
    first = [labels(api), stored(api), api.eval(buttons)]
    ids = clip_ids(api)
    steps(api, "undo", 1)
    switch(api, "tl2", n2)
    second = labels(api)
    steps(api, "undo", 1)
    check("opening another project with the same timeline ids clears every history",
          first == [[[], []], [], [False, False]] and second == [[], []] and clip_ids(api) == ["s1", "s2"]
          and ids == a_ids, {"tl1": first, "tl2": second, "ids": ids})
    write_fx(api, "s2", 0.2, "Edit C1")
    switch(api, "tl1", n1)
    write_fx(api, "c2", 0.2, "Edit C2")
    api.exec("root.initNewProjectTimeline({v: 2, a: 2}); return true;")
    settle()
    check("a new project clears every history", labels(api) == [[], []] and stored(api) == []
          and api.eval(f"{P}.clipsModel.count") == 0, {"labels": labels(api), "stored": stored(api)})


def check_relink_all_timelines(api):
    """Missing media > Relink re-points the clips and undo steps of EVERY timeline."""
    S, M = "root.timelineStoreRef", "missingMediaDialog"
    old, new = os.path.join(WORK, "old place"), os.path.join(WORK, "new place")     # `old` never exists
    os.makedirs(new, exist_ok=True)
    names = ["bars.mp4", "full.mp4"]                                               # c2 on tl1, s1 on tl2
    for n in names:
        shutil.copy(os.path.join(MEDIA, n), new)

    def moved(text):
        for n in names:
            text = text.replace(os.path.join(MEDIA, n), os.path.join(old, n))
        return text

    path, n1, n2 = load_fixture(api, "proj5", moved)
    wait_until(lambda: api.eval(f"{M}.visible") is True, 30, "missing media dialog at load")
    api.exec(f"{M}.close(); return true;")
    switch(api, "tl2", n2)
    api.exec(f"return {P}.deleteClipById('s1', true);")                             # only an undo step holds s1 now
    settle()
    steps(api, "undo", 1)
    write_fx(api, "s2", 0.5, "Edit R")
    switch(api, "tl1", n1)
    api.exec("root.openMissingMediaDialog(); return true;")
    wait_until(lambda: api.eval(f"{M}.visible && !Backend.mediaAvailability.checking") is True, 30, "dialog open")
    settle()
    use = api.eval("Backend.mediaAvailability.missing.map(function(m) { return [m.fileName, m.clipCount] })")
    check("the dialog counts the clips of every timeline", sorted(use) == [["bars.mp4", 1], ["full.mp4", 1]], {"missing": use})
    api.exec(f"{M}.startSearch({json.dumps(new)}); return true;")
    wait_until(lambda: api.eval(f"{M}.step") == "confirm", 30, "search done")
    api.exec(f"{M}.applyRelink(); return true;")
    wait_until(lambda: api.eval(f"{M}.visible") is False, 30, "nothing missing, dialog closed")
    settle()

    def path_of(cid):
        return api.eval(f"{P}.clipsArray().filter(function(c) {{ return c.clipId === {json.dumps(cid)} }})[0].itemPath")

    live = path_of("c2")
    switch(api, "tl2", n2)
    settle()
    wait_until(lambda: api.eval(f"{E}.previewSettled()") is True, 60, "engine idle")
    other = path_of("s1")
    check("relink re-points the clips of the active and of the other timeline",
          live == os.path.join(new, "bars.mp4") and other == os.path.join(new, "full.mp4"), {"tl1": live, "tl2": other})
    check("the engine plays both clips of the other timeline", len(engine_layout(api)) >= 2
          and api.eval(f"(function() {{ for (var i = 0; i < {P}.clipsModel.count; i++) if ({P}.clipsModel.get(i).mediaMissing)"
                       " return true; return false })()") is False, {"layout": engine_layout(api)})
    steps(api, "undo", 1)
    check("undo there does not bring the old path back", path_of("s1") == other, {"path": path_of("s1")})
    api.exec("root.saveProject(); return true;")
    settle()
    with open(path) as f:
        text = f.read()
    check("the saved file holds no old path", old not in text and new in text, {})


def clip_count(api, tid):
    return len(item(api, tid)["state"]["clips"])


def main():
    # the app may need more than run_ui_test.sh's 4 s to open its API socket
    api, t_end = None, time.time() + 90
    while api is None:
        try:
            api = GcsApi(timeout=90)
        except (FileNotFoundError, ConnectionRefusedError):
            if time.time() > t_end:
                raise
            time.sleep(0.5)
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
    api.wait_for(f"Math.abs({E}.position - 1500) < 100")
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
    settle()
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
    settle()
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
    # nothing prerolls on an empty timeline, so nothing may wait for it: the engine used to stay busy for
    # 3 s per seek and its watchdog could throw the playhead back to an old position
    t1 = time.monotonic()
    wait_until(lambda: api.eval(f"{E}.previewSettled()") is True, 10, "engine settled on the empty timeline")
    s1 = time.monotonic() - t1
    now = api.exec(f"{E}.seek(2000); var a = [{E}.previewSettled(), {E}.position]; {E}.stop(); "
                   f"a.push({E}.previewSettled(), {E}.position); {E}.seek(2000); return a;")
    check("empty timeline: seek and stop only move the playhead, the engine is not busy afterwards",
          s1 < 1 and now == [True, 2000, True, 0], {"settle_s": round(s1, 2), "seek_stop": now})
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

    check_timelines_wiring(api)
    check_undo_per_timeline(api)
    check_relink_all_timelines(api)

    check("no seek of the whole run was left without an answer (watchdog never needed)",
          api.eval(f"{E}.commitStats().asyncTimeouts") == 0, api.eval(f"{E}.commitStats()"))

    print("\nRESULT:", "PASS" if not R.fails else "FAIL " + ", ".join(R.fails))
    return 1 if R.fails else 0


if __name__ == "__main__":
    sys.exit(main())
