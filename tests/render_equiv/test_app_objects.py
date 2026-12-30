#!/usr/bin/env python3
"""The Objects tab of the Logging workspace: an object belongs to the recording. Clicks on the Clip
Monitor, tracking of the whole clip or from In to Out (what is there is never made again), stop,
lost, a corrected picture, names, colours, delete, an Undo of its own, saved with the project,
the marks in both bins, the list of files, the warning when the memory is full.

The same bright ball and small networks as in test_app_mask_track.py.
Run through tests/render_equiv/run_app.sh (RE_TEST_SCRIPT).
"""
import json
import math
import os
import shutil
import subprocess
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from clip_common import GcsApi, R, T, settle, snap  # noqa: E402
from test_app_grade_keyframes import click, inside, point, xdo  # noqa: E402
from test_app_mask_track import FPS, GONE, H, LIBS, MOVIE, N, RADIUS, W, centre, edit, movie  # noqa: E402
import ai_fixture as F  # noqa: E402

check, wait_until, P, J = R.check, R.wait_until, R.P, json.dumps
S, O, LW = "root.objectTask", "root.objects", "loggingWorkspaceLoader.item"
PN, MON = inside(LW, "loggingObjectsPanel"), inside(LW, "loggingObjectMonitor")
E = f"{MON}.engine"
FILE = J(MOVIE)


def main():
    need = [f["name"] for r in json.load(open(os.path.join(F.ROOT, "src/core/ml/models.json")))["runtimes"] for f in r["files"]]
    if any(not os.path.exists(os.path.join(LIBS, n)) for n in need):
        print("SKIP: ONNX Runtime is missing in external_libs/onnxruntime, run scripts/fetch-onnxruntime.sh", flush=True)
        return 3
    movie()
    api = GcsApi(timeout=90)
    wait_until(lambda: api.eval(f"!!(editingWorkspaceLoader.item && {P})") is True, 60, "workspace")
    T.load_fixture(api, "objects", edit)
    srv = F.Files()
    runtimes = F.real_runtimes(srv, LIBS)
    ids = [r["id"] for r in runtimes]
    F.set_list(api, runtimes, [F.tracking_model(srv, "sam21-tiny", ids), F.edge_model(srv, "vitmatte-small", ids)])
    api.exec(f"Backend.projectBinModel.addFile({FILE}); return true;")
    wait_until(lambda: api.eval(f"Backend.projectBinModel.itemIdForPath({FILE})") != "", 30, "import")
    item = api.eval(f"Backend.projectBinModel.itemIdForPath({FILE})")
    wait_until(lambda: "25" in str(api.eval(f"Backend.projectBinModel.getItemMetadata({J(item)}).frameRate")), 60, "metadata")

    p = lambda n, what: api.eval(f"{inside(PN, n)}.{what}")  # noqa: E731
    push = lambda n: (click(api, inside(PN, n)), settle())  # noqa: E731

    def quick(n):                                   # (without waiting for calm: a small model is done by then)
        xdo("mousemove", "--sync", *point(api, inside(PN, n)))
        xdo("click", 1)
    note = lambda: p("objectNote", "text")  # noqa: E731
    objs = lambda: api.eval(f"{O}.of({FILE})")  # noqa: E731
    cur = lambda: api.eval(f"{PN}.objectId")  # noqa: E731
    ranges = lambda: [(round(r["from"], 2), round(r["to"], 2)) for r in api.eval(f"{O}.ranges({PN}.object)")]  # noqa: E731
    near = lambda a, b: len(a) == len(b) and all(abs(x - y) < 0.07 for q, r in zip(a, b) for x, y in zip(q, r))  # noqa: E731
    tracks = lambda: api.eval(f"{O}.tracks({PN}.object)")  # noqa: E731

    def seek(t):
        api.exec(f"{PN}.seekRequested({t}); return true;")
        wait_until(lambda: abs(api.eval(f"{PN}.position") - t) < 0.03 and api.eval(f"{E}.isBusy()") is False, 20, "the picture")
        settle()

    def idle():
        wait_until(lambda: api.eval("ObjectMask.asked.length") == 0, 60, "the model")
        settle()

    def on_picture(x, y):
        click(api, MON, 1, x / W, y / H)
        idle()

    def ball(t, dx=0):
        seek(t)
        x, y = centre(t)
        on_picture(x + dx, y)

    def look(t):
        name = api.eval(f"{S}.nameAt({FILE}, {J(cur())}, {t})")
        return api.eval(f"ObjectMask.extent({J(name)})") if name else None

    def on_ball(*times):
        bad = {}
        for t in times:
            e, (cx, cy) = look(t) or {}, centre(t)
            x, y = (e.get("x", 0) + e.get("w", 0) / 2) * W, (e.get("y", 0) + e.get("h", 0) / 2) * H
            if abs(e.get("share", 0) * W * H / (math.pi * RADIUS ** 2) - 1) > 0.12 or math.hypot(x - cx, y - cy) > 3:
                bad[t] = {"mask": e, "ball": (cx, round(cy, 1))}
        return bad

    def track(button="objectTrack", during=None):
        n = api.eval(f"{S}.done")
        quick(button)
        if during:
            during()
        wait_until(lambda: api.eval(f"{S}.done") > n, 120, "the end of the tracking")
        settle()

    def stop():
        wait_until(lambda: api.eval("MaskTracker.progress") > 0.05, 60, "some progress")
        quick("objectStop")

    # ---- the tab
    api.exec(f"root.openInLogging({J(item)}, 2, 0); return true;")
    wait_until(lambda: api.eval(f"{PN}.file") == MOVIE and api.eval(f"{PN}.seconds") > 7, 30, "the clip in Logging")
    settle()
    check("the tab is there, without a model it says what to do", api.eval(LW + ".infoTab") == 2 and "Download a model first" in note() and p("objectTrack", "enabled") is False
          and p("objectModel", "displayText") == "No model is downloaded", {"note": note()})
    on_picture(300, 150)
    check("a click without a model makes nothing", objs() == [], {})
    api.exec("AiModels.download('sam21-tiny'); return true;")
    check("the model is there", F.wait_state(api, "sam21-tiny", "ready", "failed") == "ready", {"error": F.item(api, "sam21-tiny", "error")})
    settle()
    ball(1.6)
    o = objs()
    check("one click on the picture: an object, found", len(o) == 1 and o[0]["name"] == "Object 1" and len(o[0]["points"]) == 1 and on_ball(1.6) == {} and p("objectStatus", "text") == "not tracked", {"o": o, "bad": on_ball(1.6)})
    src = api.eval(inside(MON, "maskOverlayImage") + ".source")
    check("over the picture it has the object's colour", src.endswith("/0-" + o[0]["colour"][1:]), {"source": src})
    check("before the start: the number of pictures; the time after the first tracking", p("objectEstimate", "text").startswith("200 frames to track, ") and "first tracking" in p("objectEstimate", "text"), {"text": p("objectEstimate", "text")})
    snap("objects_clicked.png")

    # ---- In - Out, one after the other
    api.exec(f"Backend.setBinMarks({J(item)}, 30, 49); {PN}.inOut = true; return true;"); settle()
    check("In - Out: only that part is counted", p("objectEstimate", "text").startswith("20 frames"), {"text": p("objectEstimate", "text")})
    track()
    check("In - Out: exactly that part is tracked", near(ranges(), [(1.2, 2.0)]) and on_ball(1.2, 1.4, 1.6, 1.8, 1.96) == {} and p("objectEstimate", "text") == "This part is tracked.",
          {"r": ranges(), "bad": on_ball(1.2, 1.96), "text": p("objectEstimate", "text")})
    first = tracks()
    api.exec(f"Backend.setBinMarks({J(item)}, 60, 69); return true;"); settle()
    push("objectTrack")
    check("a part that nothing leads into: it asks for a click there", "Nothing leads into" in note() and api.eval("MaskTracker.running") is False, {"note": note()})
    ball(2.6)
    track()
    check("a second part, apart from the first", near(ranges(), [(1.2, 2.0), (2.4, 2.8)]) and tracks()[:1] == first, {"r": ranges(), "tracks": tracks()})
    check("the time is known now", api.eval(f"{S}.msPerFrame") > 0, {})

    # ---- the whole clip: what is there stays, only the rest is made
    api.exec(f"{PN}.inOut = false; return true;"); settle()
    text = p("objectEstimate", "text")
    before, times = tracks(), {}
    check("whole clip: what is missing is counted, with a time", text.startswith("170 frames to track, about "), {"text": text})
    seek(1.6)
    track("objectForward", lambda: snap("objects_tracking.png"))
    check("forward only: nothing before the first part; it says from where the ball is gone", near(ranges(), [(1.2, 6.4)]) and "not seen any more from 3.40 s" in note(), {"r": ranges(), "note": note()})
    track()
    check("Track: the rest, back to the start", near(ranges(), [(0, 6.4)]), {"r": ranges()})
    now = tracks()
    check("the finished parts are the same files as before", now[:2] == before and len(now) > 2, {"before": before, "now": now})
    bounds = [[(round(r["from"], 2), round(r["to"], 2)) for r in api.eval(f"ObjectMask.ranges([{J(f)}])")] for f in now]
    print("  parts:", bounds, flush=True)
    made = sum(b - a for one in bounds for a, b in one)
    check("no part was made twice (one picture where they meet)", made < 6.4 + 0.3, {"parts": bounds})
    bad = on_ball(0.0, 0.8, 1.2, 1.96, 2.0, 2.04, 2.4, 2.8, 3.32)
    check("the masks are on the ball everywhere, also where the parts meet", bad == {}, bad)
    snap("objects_tracked.png")
    # while it plays, the mask over the picture is that of the picture
    seek(0.2)
    api.exec("var p = Qt.createQmlObject('import QtQuick; Item { id: pr; property var got: []; property var tick: null; property alias running: fa.running; FrameAnimation { id: fa; onTriggered: pr.tick() } }', root.contentItem); p.objectName = 'lateProbe';"
             f"var e = {E}, o = {inside(MON, 'maskOverlayImage')};"
             "p.tick = function() { var n = decodeURIComponent(o.painted).split('#')[1]; if (n && e.playing) p.got = p.got.concat([e.positionNow() - parseInt(n) / 1000]) }; p.running = true; return true;")
    probe = inside("root.contentItem", "lateProbe")
    api.exec(f"{E}.play(); return true;")
    wait_until(lambda: api.eval(f"{E}.position") > 2600, 20, "playing")
    late = sorted(api.eval(f"{probe}.got"))
    api.exec(f"{probe}.running = false; return true;")
    api.exec(f"{E}.pause(); return true;"); settle()
    mid, most = (late[len(late) // 2], late[int(len(late) * 0.9)]) if late else (999, 999)
    print("  playing: mask behind the picture, ms: median", mid, "90 %", most, "of", len(late), flush=True)
    check("while it plays the mask is that of the picture (one lasts 40 ms)", len(late) > 40 and -5 <= mid <= 45 and most <= 85, {"median": mid, "90 %": most, "n": len(late)})
    push("objectTrack")
    check("once more: where it was lost it does not go on by itself", "Nothing leads into" in note(), {"note": note()})

    # ---- Undo: one step for a tracking, whatever the number of its parts
    push("objectUndo")
    check("undo: the last tracking", near(ranges(), [(1.2, 6.4)]), {"r": ranges()})
    push("objectUndo")
    check("undo: both parts of the one before", near(ranges(), [(1.2, 2.0), (2.4, 2.8)]), {"r": ranges()})
    check("the timeline's undo knows nothing of it", api.eval(f"{P}.canUndo === true") is False, {})

    # ---- stop, and on from there
    track(during=stop)
    part = ranges()
    check("stop: what is done stays", note() == "Stopped." and len(tracks()) >= 2, {"note": note(), "r": part})
    seek(0.4)
    track()
    check("and on: the whole of it", near(ranges(), [(0, 6.4)]) and on_ball(0.0, 1.0, 2.2, 3.0) == {}, {"r": ranges(), "bad": on_ball(0.0, 1.0, 2.2, 3.0)})

    # ---- a corrected picture
    seek(1.0)
    check("on a tracked picture: how to correct it", note().startswith("Tracked.") and p("objectAgainForward", "visible") is False, {"note": note()})
    push("objectSubtract")
    x, y = centre(1.0)
    on_picture(x - 12, y)
    half = look(1.0)["share"] / (math.pi * RADIUS ** 2 / W / H)
    check("minus: a part of it goes, on this picture only", 0.3 < half < 0.7 and on_ball(0.96, 1.04) == {} and p("objectAgainForward", "visible") is True, {"half": half})
    n = len(tracks())
    push("objectTrack")
    check("Track does not touch the finished part", api.eval("MaskTracker.running") is False and len(tracks()) == n, {"note": note()})
    push("objectAdd")
    api.exec(f"{PN}.inOut = true; Backend.setBinMarks({J(item)}, 0, 40); return true;"); settle()
    track("objectAgainForward")
    check("Track Again: from the corrected picture, up to Out", len(tracks()) == n + 1 and near([(r["from"], r["to"]) for r in api.eval(f"ObjectMask.ranges([{J(tracks()[-1])}])")], [(1.0, 1.64)]),
          {"n": n, "tracks": tracks()})
    api.exec(f"{PN}.inOut = false; return true;")

    # ---- more objects: names, colours, delete
    push("objectNew")
    check("a second object, chosen, with a colour of its own", len(objs()) == 2 and cur() == objs()[1]["id"] and objs()[0]["colour"] != objs()[1]["colour"] and "Click the object" in note(), objs()[1])
    api.exec(f"{O}.rename({FILE}, {J(cur())}, '  Red   car '); {O}.setColour({FILE}, {J(cur())}, '#6fdc6f'); return true;"); settle()
    check("renamed, another colour", (objs()[1]["name"], objs()[1]["colour"]) == ("Red car", "#6fdc6f"), objs()[1])
    snap("objects_two.png")
    api.exec(f"{PN}.choose({J(objs()[0]['id'])}); return true;"); settle()
    push("objectDelete")
    text = api.eval(inside(f"{inside(PN, 'objectNote')}.Window.window.contentItem.parent", "objectDeletingText") + ".text")
    check("delete asks first, with what is lost", '"Object 1"' in text and "6.4 s of it are tracked" in text and "No clip uses it" in text and len(objs()) == 2, {"text": text})
    api.exec(inside(f"{inside(PN, 'objectNote')}.Window.window.contentItem.parent", "objectDeletingYes") + ".clicked(); return true;"); settle()
    check("deleted", [x["name"] for x in objs()] == ["Red car"], {})
    push("objectUndo")
    check("undo brings it back, tracked", [x["name"] for x in objs()] == ["Object 1", "Red car"] and near([(round(r["from"], 2), round(r["to"], 2)) for r in api.eval(f"{O}.ranges({O}.of({FILE})[0])")], [(0, 6.4)]), {})

    # ---- fine edges: after the last part of a tracking
    api.exec(f"AiModels.download('vitmatte-small'); {PN}.choose({J(objs()[1]['id'])}); {PN}.inOut = true; Backend.setBinMarks({J(item)}, 35, 44); return true;")
    F.wait_state(api, "vitmatte-small", "ready", "failed")
    ball(1.6)
    fine_done = lambda: wait_until(lambda: api.eval(f"{S}.working || {S}.rough({FILE}, {J(cur())}).length > 0") is False, 90, "the edges")  # noqa: E731
    push("objectFine"); fine_done()
    track(); fine_done()
    api.exec(f"Backend.setBinMarks({J(item)}, 30, 49); return true;"); settle()
    track(); fine_done()
    layers = objs()[1]["layers"]
    check("fine edges: every part has them, also those of a tracking in two parts", near(ranges(), [(1.2, 2.0)]) and len([x for x in layers if "t" not in x]) == 3 and all(x.get("fine") for x in layers), {"layers": layers, "r": ranges()})
    api.exec(f"{PN}.inOut = false; return true;")

    # ---- the clips on the timeline, the bins, the list of files
    api.exec(f"{PN}.choose({J(objs()[0]['id'])}); {PN}.readClips(); return true;"); settle()
    check("a timeline clip that shows an untracked part is named", p("objectClips", "visible") is True and p("objectClips", "text").count("not tracked") == 1, {"text": p("objectClips", "text")})
    marks = {}
    for page, name in (("Logging", "loggingHasObjects"), ("Editing", "binHasObjects")):
        api.exec(f"root.currentWorkspace = '{page}'; return true;"); settle()
        marks[page] = api.eval("(function(){var n=0; function F(o){if(!o)return; if(o.objectName===" + J(name) + "&&o.visible&&o.file===" + FILE + ")n++; var c=o.children||[]; for(var i=0;i<c.length;i++)F(c[i])} F(root.contentItem); return n})()")
    check("both bins show that the file has objects", marks["Logging"] == 1 and marks["Editing"] == 1, marks)
    api.exec("root.currentWorkspace = 'Logging'; return true;"); settle()
    used = api.eval(f"{O}.usedText()")
    check("its files count as used in the list of files", all(f in used for f in tracks()) and api.eval("newProjectWindow.timelineStore !== null") is True, {})

    # ---- the media file is found again at another place
    there = "/tmp/elsewhere/ball.mp4"
    api.exec(f"{O}.relink(new Map([[{FILE}, {J(there)}]])); return true;")
    moved = (len(objs()), len(api.eval(f"{O}.of({J(there)})")), api.eval(f"{O}.undoLabel({J(there)})") != "")
    api.exec(f"{O}.relink(new Map([[{J(there)}, {FILE}]])); return true;"); settle()
    check("a relinked file takes its objects and their undo with it", moved == (0, 2, True) and len(objs()) == 2, {"moved": moved})

    # ---- saved by themselves, in a file of their own
    was = objs()
    path = api.eval("Backend.getSetting('project/location','') + '/' + Backend.getSetting('project/fileName','')")
    home = os.path.dirname(path)
    kept = lambda d=home: json.load(open(d + "/masks/objects.json"))  # noqa: E731
    check("every change is in masks/objects.json, without saving the project", kept()["objects"] == was and "tracking" not in kept(), {})
    api.exec("root.saveProject(); return true;"); settle()
    linked = json.loads(api.eval(f"Backend.readProjectTimelines({J(path)}).objects || '[]'"))
    check("a project that links to this one gets them", linked == was, {"n": len(linked)})
    check("the project file has nothing of them", "objects" not in json.load(open(path)), {})

    def load(p, n):
        api.exec(f"root.loadProject({J(p)}); return true;")
        wait_until(lambda: api.eval("!loadingDialog.visible") is True and api.eval("Backend.getSetting('project/location','')") == os.path.dirname(p) and len(objs()) == n, 60, "the project")
        api.exec(f"root.openInLogging(Backend.projectBinModel.itemIdForPath({FILE}), 2, 0); return true;")
        wait_until(lambda: api.eval(f"{PN}.file") == MOVIE and api.eval(f"{PN}.seconds") > 7, 30, "the clip in Logging")
        settle()

    def copy(name):
        d = os.path.join(R.WORK, name)
        shutil.rmtree(d, ignore_errors=True)
        shutil.copytree(home, d)
        return d, os.path.join(d, os.path.basename(path))
    api.exec(f"{O}.rename({FILE}, {J(was[1]['id'])}, 'Not saved'); return true;"); settle()
    d_old, p_old = copy("objects_old")
    d_bad, p_bad = copy("objects_bad")
    load(path, 2)
    check("opened again without saving the project: the same objects and masks, no steps", [x["name"] for x in objs()] == ["Object 1", "Not saved"] and objs()[0] == was[0] and api.eval(f"{O}.undoLabel({FILE})") == ""
          and api.eval(f"{O}.ranges({O}.of({FILE})[0]).length") == 1, {"names": [x["name"] for x in objs()]})

    # ---- the program ends while it tracks: what was done so far is there. (Its folder as it is then.)
    api.exec(f"MaskTracker.saveEveryForTests(100); {PN}.choose({J(objs()[1]['id'])}); return true;"); settle()
    before, dead = ranges(), []

    def die():
        wait_until(lambda: api.eval("MaskTracker.progress") > 0.4, 60, "some progress")
        dead.append(copy("objects_dead"))
    fine_done()
    track(during=die); fine_done()
    api.exec("MaskTracker.saveEveryForTests(20000); return true;")
    d_dead, p_dead = dead[0]
    t = kept(d_dead).get("tracking") or {}
    check("while it tracks: noted, with its mask file", t.get("media") == MOVIE and t.get("id") == cur() and os.path.exists(os.path.join(d_dead, t.get("file", "-"))), {"t": t})
    check("at the end it is no longer noted", "tracking" not in kept() and near(ranges(), [(0, 6.4)]), {"r": ranges()})
    load(p_dead, 2)
    api.exec(f"{PN}.choose({J(t['id'])}); return true;"); settle()
    long = sum(b - a for a, b in ranges())
    check("after such an end: the object has what was done", sum(b - a for a, b in before) + 0.3 < long < 6.3 and "tracking" not in kept(d_dead), {"before": before, "now": ranges()})
    push("objectFineGoOn"); fine_done()
    check("its fine edges go on with the button", all(x.get("fine") for x in objs()[1]["layers"] if "t" not in x) and p("objectFineGoOn", "visible") is False, {"layers": objs()[1]["layers"]})

    # ---- a project of before (they were in the project file); a file that cannot be read
    before_file = json.load(open(p_old))
    before_file["objects"] = kept(d_old)["objects"]
    json.dump(before_file, open(p_old, "w"))
    os.remove(d_old + "/masks/objects.json")
    load(p_old, 2)
    check("objects of a project file of before are taken over", [x["name"] for x in kept(d_old)["objects"]] == ["Object 1", "Not saved"], {})
    open(d_bad + "/masks/objects.json", "w").write("{ broken")
    load(p_bad, 0)
    aside = [f for f in os.listdir(d_bad + "/masks") if f.startswith("objects-damaged-")]
    check("a damaged file is kept and said", len(aside) == 1 and open(f"{d_bad}/masks/{aside[0]}").read() == "{ broken" and "cannot be read" in note(), {"aside": aside, "note": note()})

    # ---- masks that belong to no object: brought back
    wait_until(lambda: p("objectLost", "visible") is True, 20, "Bring Back")
    rows = api.eval(f"{PN}.lost")
    big = max(rows, key=lambda r: r["frames"])      # (what was tracked in parts is as many files)
    check("the tracked masks without an object are found, the clicks are not", len(rows) >= 2 and big["frames"] > 60 and all(r["frames"] > 1 for r in rows), {"rows": [(r["from"], r["to"], r["frames"]) for r in rows]})
    mid = round(big["from"] * FPS + 5) / FPS        # (later the ball is gone for a while)
    push("objectLost")
    snap("objects_bring_back.png")
    api.exec(f"{PN}.bringBack({J(big)}); return true;"); settle()
    check("brought back: an object, tracked, saved", len(objs()) == 1 and near(ranges(), [(big["from"], big["to"])]) and on_ball(mid) == {} and [o["id"] for o in kept(d_bad)["objects"]] == [cur()]
          and len(api.eval(f"{PN}.lost")) == len(rows) - 1 and api.eval(f"{O}.undoLabel({FILE})") == "Bring Back", {"r": ranges(), "bad": on_ball(mid)})
    api.exec(inside(f"{inside(PN, 'objectNote')}.Window.window.contentItem.parent", "objectBringBack") + ".clicked(); return true;"); settle()
    check("the button in the list does the same", len(objs()) == 2, {})
    api.exec(inside(f"{inside(PN, 'objectNote')}.Window.window.contentItem.parent", "objectLostClose") + ".clicked(); return true;"); settle()
    load(path, 2)
    item = api.eval(f"Backend.projectBinModel.itemIdForPath({FILE})")

    # ---- the video memory is full on the way
    if not api.eval("AiModels.cpuMode"):
        full = os.path.join(R.WORK, "full")
        os.makedirs(full + "/next")
        api.exec(f"root.openInLogging({J(item)}, 2, 0); return true;")
        wait_until(lambda: api.eval(f"{PN}.file") == MOVIE and api.eval(f"{PN}.seconds") > 7, 30, "the clip in Logging")
        push("objectNew")
        ball(1.6)
        api.exec(f"AiWorker.setForTests(60000, {{GCS_AI_TEST_FULL: {J(full)}}}); return true;")

        def fill():
            wait_until(lambda: api.eval("MaskTracker.progress") > 0.1, 60, "some progress")
            for i in range(20):
                open(f"{full}/next/{i}", "w").close()
        track(during=fill)
        w = api.eval(f"{S}.warning")
        check("memory full: a warning, what is done stays", bool(w) and "video memory is full" in w["text"] and note().startswith("The tracking broke off.") and len(ranges()) == 1, {"w": w, "note": note(), "r": ranges()})
        snap("objects_warning.png")
        api.exec("AiWorker.setForTests(60000, {}); return true;")
        n = api.eval(f"{S}.done")
        check("its button goes on", api.eval(f"{S}.goOn({S}.warning, '')") == "", {})
        wait_until(lambda: api.eval(f"{S}.done") > n, 120, "the end of the tracking"); settle()
        check("to the end, only what was missing; the warning is gone", near(ranges(), [(0, 6.4)]) and api.eval(f"{S}.warning") is None and len(tracks()) >= 2, {"r": ranges()})

    print("PASS" if not R.fails else "FAIL: " + ", ".join(R.fails), flush=True)
    return 0 if not R.fails else 1


if __name__ == "__main__":
    sys.exit(main())
