#!/usr/bin/env python3
"""Following an object mask through the clip (Object Mask palette of the Colour tab), in the
running app, with the real ONNX Runtime and small networks made here whose object is whatever
is bright (ai_fixture.tracking_model). A bright ball moves over a dark ground in a known way
and is gone after 3.4 s; the masks have to be where it is.

Run through tests/render_equiv/run_app.sh (RE_TEST_SCRIPT).
"""
import json
import math
import os
import signal
import subprocess
import sys
import urllib.parse

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from clip_common import GcsApi, R, T, snap  # noqa: E402
from test_app_grade_keyframes import CL, MID, click, inside, ready, seek  # noqa: E402
from test_app_tracker import grade  # noqa: E402
import ai_fixture as F  # noqa: E402

check, wait_until, P = R.check, R.wait_until, R.P
LIBS = os.path.join(F.ROOT, "external_libs", "onnxruntime")
S, OV = CL + ".maskTask", CL + ".maskOverlay"
W, H, FPS, N, START, OFF, LONG, GONE, RADIUS = 640, 360, 25, 200, 7.0, 0.4, 7.0, 3.4, 30
MOVIE = os.path.join(R.WORK, "ball.mp4")


def centre(t):
    f = round(t * FPS)
    return 120 + 4.0 * f, 180 + 60 * math.sin(f / 12)


def movie():
    yy, xx = np.mgrid[0:H, 0:W].astype(float)
    p = subprocess.Popen(["ffmpeg", "-v", "error", "-y", "-f", "rawvideo", "-pix_fmt", "gray", "-s", f"{W}x{H}", "-r", str(FPS), "-i", "-",
                          "-c:v", "libx264", "-crf", "12", "-pix_fmt", "yuv420p", "-g", "25", MOVIE], stdin=subprocess.PIPE)
    for f in range(N):
        px = 40 + 20 * np.sin(xx / 40)
        if f < GONE * FPS:
            cx, cy = centre(f / FPS)
            px = np.where(np.hypot(xx - cx, yy - cy) < RADIUS, 235, px)
        p.stdin.write(px.astype(np.uint8).tobytes())
    p.stdin.close()
    assert p.wait() == 0


def edit(text):
    proj = json.loads(text)
    for c in proj["timelines"]["items"][0]["state"]["clips"]:
        if c["clipId"] in ("c3", "c4"):
            c.update(linkedClipId="", isLinked=False, linkGroupId="", effects="")
        if c["clipId"] == "c3":
            c.update(itemPath="file://" + MOVIE, itemName="ball.mp4", hasAudio=False, sourceOffset=OFF, durationSeconds=LONG, startTime=START)
    return json.dumps(proj, indent=2)


def main():
    need = [f["name"] for r in json.load(open(os.path.join(F.ROOT, "src/core/ml/models.json")))["runtimes"] for f in r["files"]]
    if any(not os.path.exists(os.path.join(LIBS, n)) for n in need):
        print("SKIP: ONNX Runtime is missing in external_libs/onnxruntime, run scripts/fetch-onnxruntime.sh", flush=True)
        return 3
    movie()
    api = GcsApi(timeout=90)
    wait_until(lambda: api.eval(f"!!(editingWorkspaceLoader.item && {P})") is True, 60, "workspace")
    T.load_fixture(api, "mask_track", edit)
    ready(api)
    srv = F.Files()
    runtimes = F.real_runtimes(srv, LIBS)
    F.set_list(api, runtimes, [F.tracking_model(srv, "sam21-tiny", [r["id"] for r in runtimes])])
    api.exec("AiModels.download('sam21-tiny'); return true;")
    check("the model is there", F.wait_state(api, "sam21-tiny", "ready", "failed") == "ready", {"error": F.item(api, "sam21-tiny", "error")})
    api.exec(f"{P}.selectOnly('c3'); root.currentWorkspace = 'Colour'; return true;"); ready(api)
    g = grade(45); g["nodes"][0]["params"] = {}
    api.exec(f"{P}.setClipGrade('c3', {json.dumps(g)}, 'setup'); return true;"); ready(api)
    api.exec(f"{CL}.nodeEditor.select('n1'); return true;"); ready(api)
    seek(api, START + 1.2)                                          # media 1.6 s
    click(api, inside(CL + ".paletteBar", "paletteTab_mask"))
    api.exec("""var p = Qt.createQmlObject('import QtQuick; Item { id: pr; property bool saved: false; property var ends: []; property alias img: im; width: 640; height: 360; '
        + 'Image { id: im; anchors.fill: parent; cache: false } }', root.contentItem); p.objectName = "maskProbe";
        """ + S + """.trackDone.connect(function(r) { p.ends = p.ends.concat([r]) }); return true;""")
    probe = inside("root.contentItem", "maskProbe")
    pic = inside(OV, "maskOverlayMouse")
    note = lambda: api.eval(inside(MID, "maskNote") + ".text")  # noqa: E731
    enabled = lambda *n: [api.eval(inside(MID, i) + ".enabled") for i in n]  # noqa: E731
    mask = lambda: api.eval(f"{S}.mask('c3', 'n1')")  # noqa: E731
    idle = lambda: wait_until(lambda: api.eval("ObjectMask.asked.length") == 0 and all(s["error"] or api.eval("ObjectMask.has(" + json.dumps(s["file"]) + ")") for s in mask()["shots"]), 60, "the model") or ready(api)  # noqa: E731
    ranges = lambda: [(round(r["from"], 2), round(r["to"], 2)) for r in api.eval(f"ObjectMask.ranges({S}.files('c3', 'n1'))")]  # noqa: E731
    near = lambda a, b: len(a) == len(b) and all(abs(x - y) < 0.07 for p, q in zip(a, b) for x, y in zip(p, q))  # noqa: E731

    def look(t):
        """area and centre (640 x 360) of the mask that counts at media time t; None = there is none"""
        name = api.eval(f"{S}.nameAt('c3', 'n1', {t})")
        if not name:
            return None
        png = os.path.join(R.WORK, "probe.png")
        api.exec(f"var p = {probe}; p.saved = false; p.img.source = 'image://objectmask/' + encodeURIComponent({json.dumps(name)}) + '/0/0/0'; "
                 f"p.img.grabToImage(function(g) {{ g.saveToFile({json.dumps(png)}); p.saved = true }}, Qt.size(640, 360)); return true;")
        wait_until(lambda: api.eval(probe + ".saved") is True, 20, "the mask picture")
        raw = subprocess.run(["convert", png, "-alpha", "extract", "-depth", "8", "gray:-"], capture_output=True, check=True).stdout
        m = np.frombuffer(raw, np.uint8).reshape(360, 640) > 57
        if not m.any():
            return 0, 0, 0
        y, x = np.nonzero(m)
        return int(m.sum()), float(x.mean()), float(y.mean())

    def on_ball(*times):
        bad = {}
        for t in times:
            a, x, y = look(t) or (0, 0, 0)
            cx, cy = centre(t)
            if abs(a / (math.pi * RADIUS ** 2) - 1) > 0.1 or math.hypot(x - cx, y - cy) > 1.5:
                bad[t] = {"area": a, "at": (round(x, 1), round(y, 1)), "ball": (cx, round(cy, 1))}
        return bad

    def track(button, during=None):
        n = api.eval(probe + ".ends.length")
        click(api, inside(MID, button))
        if during:
            during()
        wait_until(lambda: api.eval(probe + ".ends.length") > n, 120, "the end of the tracking"); ready(api)
        return api.eval(f"{probe}.ends[{n}]")

    arrows = ("maskReverse", "maskBoth", "maskForward")
    check("without a mask there is nothing to track", enabled(*arrows, "maskStop") == [False] * 4, {})
    x, y = centre(1.6)
    click(api, pic, 1, x / W, y / H); idle()
    check("a click finds the ball, now it can be tracked", on_ball(1.6) == {} and enabled(*arrows, "maskStop") == [True] * 3 + [False], on_ball(1.6))
    seen = {}

    def running():
        wait_until(lambda: api.eval("MaskTracker.progress") > 0.1, 60, "some progress")
        seen.update(text=api.eval(inside(OV, "maskNoticeText") + ".text"), note=note(), buttons=enabled(*arrows, "maskStop"),
                    click=api.eval(f"{S}.addPoint('c3', 'n1', 1.6, 0.5, 0.5, true)"), live=api.eval(f"{MID}.maskPanel.ranges.length"))
        snap("mask_tracking.png")
    r = track("maskForward", running)
    check("while it runs: how far it is, over the picture; stop is there, clicks wait", seen["text"].startswith("Tracking the object... ") and "%" in seen["text"]
          and seen["buttons"] == [False] * 3 + [True] and "being tracked" in seen["click"] and seen["live"] == 1, seen)
    check("forward: until the ball is gone for 3 s, and says from where", r["ok"] and "not seen any more from 10.00 s" in r["message"] and near(ranges(), [(1.6, 6.44)]), {"r": r, "ranges": ranges()})
    bad = on_ball(1.6, 1.64, 2.0, 2.52, 3.0, 3.36)
    check("the masks are on the ball", bad == {}, bad)
    check("where it is gone the mask is empty, before the track there is none", look(3.6) == (0, 0, 0) and look(1.2) is None, {"gone": look(3.6), "before": look(1.2)})
    track_file = lambda: ([""] + [l["file"] for l in mask()["layers"] if "t" not in l])[-1]  # noqa: E731
    first = track_file()
    seek(api, START + 2.0)                                          # media 2.4 s
    source = lambda: api.eval(inside(OV, "maskOverlayImage") + ".source")  # noqa: E731
    wait_until(lambda: source() != "" and api.eval(inside(OV, "maskOverlayImage") + ".painted") == source(), 10, "the tracked mask over the picture")
    check("another frame shows its own mask", source().startswith("image://objectmask/" + urllib.parse.quote(first, safe="") + "%23") and note().startswith("Tracked."), {"source": source(), "note": note()})
    snap("mask_tracked.png")

    seek(api, START + 1.2)
    r = track("maskReverse")
    check("back to the clip's start; what was tracked forward stays", r["ok"] and r["message"] == "" and near(ranges(), [(OFF, 6.44)]), {"r": r, "ranges": ranges()})
    bad = on_ball(OFF, 0.44, 0.8, 1.2, 1.56, 1.6, 2.52)
    check("the masks are on the ball there too", bad == {}, bad)

    step = lambda w: (api.exec(f"{P}.{w}(); return true;"), idle())  # noqa: E731
    both = ranges()
    step("undo"); a = ranges(); step("undo"); b = track_file()
    step("redo"); step("redo")
    check("undo and redo: one step for each tracking", near(a, [(1.6, 6.44)]) and b == "" and ranges() == both, {"undo": a, "track": b, "redo": ranges()})

    def stop():
        wait_until(lambda: api.eval("MaskTracker.progress") > 0.05, 60, "some progress")
        click(api, inside(MID, "maskStop"))
    r = track("maskBoth", stop)
    check("stop: what is done counts, the rest stays as it was", r["ok"] and r["message"] == "Stopped." and 2 <= r["frames"] < 140 and near(ranges(), both), {"r": r, "ranges": ranges()})

    # stopped on the way: from a frame without a mask it goes on where it had got to
    click(api, inside(MID, "maskClear"))
    seek(api, START + 1.2)
    x, y = centre(1.6)
    click(api, inside(MID, "maskAdd")); click(api, pic, 1, x / W, y / H); idle()
    r = track("maskForward", stop)
    part, kept = ranges(), track_file()
    seam = min(part[0][1] - 0.04, 3.36)                             # (it may have stopped just after the ball was gone)
    seek(api, START + 0.4)                                          # media 0.8 s
    check("a frame without a mask: it says how to go on, and the arrows are there", "No mask on this frame" in note() and enabled(*arrows) == [True] * 3 and len(part) == 1
          and part[0][1] < 6, {"note": note(), "part": part})
    r = track("maskBoth")
    check("both, from there: only what is missing is made, before and after", r["ok"] and near(ranges(), [(OFF, 6.44)]) and any(l["file"] == kept for l in mask()["layers"])
          and near([(round(p["from"], 2), round(p["to"], 2)) for p in api.eval(f"ObjectMask.ranges([{json.dumps(track_file())}])")], [(OFF, 1.64), (seam, 6.44)]),
          {"r": r, "ranges": ranges(), "part": part, "new": api.eval(f"ObjectMask.ranges([{json.dumps(track_file())}])")})
    bad = on_ball(*[t for t in (OFF, 0.8, 1.2, 1.56, 1.6, 1.64, seam - 0.04, seam, seam + 0.04, seam + 0.08, 3.0) if t < GONE - 0.02])
    check("the masks are on the ball, also where the parts meet", bad == {}, bad)
    seek(api, START + 6.8)                                          # media 7.2 s, behind the end of the track
    click(api, inside(MID, "maskForward"))
    check("where the object was lost it does not go on by itself", "click it where it is there again" in note() and api.eval("MaskTracker.running") is False, {"note": note()})

    # a tracked frame is corrected: only the left half (the network's part) goes
    seek(api, START + 2.0)
    x, y = centre(2.4)
    click(api, inside(MID, "maskSubtract")); click(api, pic, 1, (x - 12) / W, y / H); idle()
    a = look(2.4)
    check("minus on a tracked frame takes a part away, there only", 0.35 < a[0] / (math.pi * RADIUS ** 2) < 0.65 and a[1] > x + 5 and on_ball(2.36, 2.44) == {}, {"mask": a, "ball": x})
    click(api, inside(MID, "maskAdd")); click(api, pic, 1, (x - 12) / W, y / H); idle()
    check("plus brings it back", on_ball(2.4) == {}, on_ball(2.4))
    step("undo")
    check("undo: the half again", look(2.4) == a, {"now": look(2.4), "before": a})
    seek(api, START + 1.2)
    old = track_file()
    r = track("maskForward")
    half = track_file() != old
    api.exec(f"{S}.removePoint('c3', 'n1', {len(mask()['points']) - 1}); return true;"); idle()       # (now the track itself is seen there)
    b = look(2.4)
    check("a corrected frame on the way: the tracking goes on from it", half is True and len(mask()["shots"]) == 1 and abs(b[0] - a[0]) < 60 and on_ball(2.44, 3.0) == {}, {"track": b, "corrected": a})

    def kill():
        wait_until(lambda: api.eval("MaskTracker.progress") > 0.1, 60, "some progress")
        os.kill(api.eval("AiWorker.pid"), signal.SIGKILL)
    r = track("maskForward", kill)
    print("  killed:", r, flush=True)
    check("the AI process is gone in the middle: what is done counts, or it goes on", r["ok"] and r["frames"] > 2, r)
    bad = on_ball(1.64, 2.0, 3.0)
    check("and the masks are right", bad == {}, bad)

    if not api.eval("AiModels.cpuMode"):                            # the video memory is full on the way
        full = os.path.join(R.WORK, "full")
        os.makedirs(full + "/next")
        api.exec(f"AiWorker.setForTests(60000, {{GCS_AI_TEST_FULL: {json.dumps(full)}}}); return true;")

        def fill(n):
            def f():
                wait_until(lambda: api.eval("MaskTracker.progress") > 0.1, 60, "some progress")
                for i in range(n):
                    open(f"{full}/next/{i}", "w").close()
            return f
        r = track("maskForward", fill(3))
        check("no video memory three times for one picture: it goes on to the end", r["ok"] and "not seen any more" in r["message"] and not os.listdir(full + "/next"), r)
        click(api, inside(MID, "maskClear"))
        seek(api, START + 1.2)
        x, y = centre(1.6)
        click(api, pic, 1, x / W, y / H); idle()
        warn = lambda n, what: api.eval(inside(CL + ".maskWarning.contentItem", n) + "." + what)  # noqa: E731
        up = lambda: api.eval(CL + ".maskWarning.visible")  # noqa: E731
        before = up()

        def elsewhere():
            fill(20)()
            api.exec("root.currentWorkspace = 'Editing'; return true;")
        r = track("maskForward", elsewhere)
        seen = {"before": before, "up": up(), "title": warn("maskWarningTitle", "text"), "text": warn("maskWarningText", "text")}
        snap("mask_warning.png")
        check("a warning comes up, also on another page", before is False and seen["up"] is True and "did not succeed" in seen["title"] and "video memory is full" in seen["text"], seen)
        api.exec("root.currentWorkspace = 'Colour'; return true;"); ready(api)
        seek(api, START + 0.4)
        check("it stays full: what is done stays, and the reason is said also on another frame", r["ok"] and r["frames"] > 2 and len(ranges()) == 1
              and "video memory is full" in r["message"] and note().startswith("The tracking broke off."), {"r": r, "note": note()})
        api.exec("AiWorker.setForTests(60000, {}); return true;")
        n = api.eval(probe + ".ends.length")
        others = api.eval("AiModels.otherGpus('sam21-tiny')")
        used = lambda: (api.eval("AiModels.item('sam21-tiny').device"), api.eval("AiModels.otherGpus('sam21-tiny')"))  # noqa: E731
        first_choice, during = used(), None
        print("  other GPUs:", others, flush=True)
        click(api, inside(CL + ".maskWarning.contentItem", "maskWarningOther" if others else "maskWarningGoOn"))
        if others:
            wait_until(lambda: api.eval("MaskTracker.running") is True, 20, "tracking on the other GPU")
            during = used()
        wait_until(lambda: api.eval(probe + ".ends.length") > n, 120, "the end of the tracking"); ready(api)
        check("with memory again: its button goes on to the end, and it is gone", up() is False and near(ranges(), [(1.6, 6.44)]), {"ranges": ranges()})
        if others:
            check("on the other GPU for this once, the choice in Settings stays", during[0] == first_choice[0] and all(o["id"] != others[0]["id"] for o in during[1]) and used() == first_choice,
                  {"before": first_choice, "during": during, "after": used()})
        r = track("maskReverse")
        check("the rest too, and nothing is said any more", r["ok"] and near(ranges(), [(OFF, 6.44)]) and "broke off" not in note(), {"r": r, "ranges": ranges(), "note": note()})
        bad = on_ball(OFF, 1.2, 1.64, 2.0, 2.4, 3.0)
        check("and those masks are right too", bad == {}, bad)
    click(api, inside(MID, "maskClear"))
    check("clear: the track goes too", mask()["layers"] == [] and look(2.0) is None and api.eval(inside(OV, "maskOverlayImage") + ".visible") is False, mask())

    print("PASS" if not R.fails else "FAIL: " + ", ".join(R.fails), flush=True)
    return 0 if not R.fails else 1


if __name__ == "__main__":
    sys.exit(main())
