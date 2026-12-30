#!/usr/bin/env python3
"""Following an object through its recording (Objects tab of Logging) when something comes between, in the
running app, with the real ONNX Runtime and small networks made here whose object is whatever
is bright (ai_fixture.tracking_model). A bright ball moves over a dark ground in a known way
and is gone after 3.4 s; the masks have to be where it is. (The usual ways: test_app_objects.py.)

Run through tests/render_equiv/run_app.sh (RE_TEST_SCRIPT).
"""
import json
import math
import os
import signal
import subprocess
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from clip_common import GcsApi, R, T, settle, snap  # noqa: E402
from test_app_grade_keyframes import click, inside, ready  # noqa: E402
import ai_fixture as F  # noqa: E402

check, wait_until, P = R.check, R.wait_until, R.P
LIBS = os.path.join(F.ROOT, "external_libs", "onnxruntime")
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
    from objects_page import MON, S, Page
    pg = Page(api, MOVIE, (W, H))
    pg.open()
    api.exec("""var p = Qt.createQmlObject('import QtQuick; Item { property var ends: [] }', root.contentItem); p.objectName = "endsProbe";
        """ + S + """.trackDone.connect(function(r) { p.ends = p.ends.concat([r]) }); return true;""")
    probe = inside("root.contentItem", "endsProbe")
    note, ranges = pg.note, pg.ranges
    near = lambda a, b: len(a) == len(b) and all(abs(x - y) < 0.07 for p, q in zip(a, b) for x, y in zip(p, q))  # noqa: E731
    off = lambda *times: pg.off_ball(centre, RADIUS, *times)  # noqa: E731
    enabled = lambda: [pg.p(n, "enabled") for n in ("objectReverse", "objectTrack", "objectForward", "objectStop")]  # noqa: E731

    def track(button, during=None):
        """the last part's answer"""
        pg.track(button, during)
        return api.eval(f"{probe}.ends[{probe}.ends.length - 1]")

    def ball(t, dx=0):
        pg.seek(t)
        x, y = centre(t)
        pg.on((x + dx) / W, y / H); pg.idle()

    def on_the_way():
        wait_until(lambda: api.eval("MaskTracker.progress") > 0.1, 60, "some progress")

    check("without a mask there is nothing to track", enabled() == [False] * 4, {"enabled": enabled()})
    ball(1.6)
    check("a click finds the ball, now it can be tracked", off(1.6) == {} and enabled() == [True] * 3 + [False], off(1.6))
    seen = {}

    def running():
        on_the_way()
        seen.update(text=api.eval(inside(MON, "maskNoticeText") + ".text"), buttons=enabled(), click=api.eval(f"{S}.addPoint({pg.file}, {json.dumps(pg.id())}, 1.6, 0.5, 0.5, true)"))
        snap("mask_tracking.png")
    r = track("objectForward", running)
    check("while it runs: how far it is, over the picture; stop is there, clicks wait", seen["text"].startswith("Tracking the object... ") and "%" in seen["text"]
          and seen["buttons"] == [False] * 3 + [True] and "being tracked" in seen["click"], seen)
    check("forward: until the ball is gone for 3 s", r["ok"] and near(ranges(), [(1.6, 6.4)]) and off(1.6, 1.64, 2.0, 2.52, 3.0, 3.36) == {}, {"r": r, "ranges": ranges()})
    gone = pg.extent(3.6)
    check("where it is gone the mask is empty, before the track there is none", (gone or {}).get("share") == 0 and pg.extent(1.2) is None, {"gone": gone, "before": pg.extent(1.2)})

    # ---- a picture corrected on the way: the tracking goes on from it
    pg.push("objectSubtract")
    ball(2.4, -12)
    half = pg.extent(2.4)["share"] / (math.pi * RADIUS ** 2 / W / H)
    check("minus on a tracked picture takes a part away, there only", 0.35 < half < 0.65 and off(2.36, 2.44) == {}, {"half": half})
    pg.push("objectAdd")
    pg.on((centre(2.4)[0] - 12) / W, centre(2.4)[1] / H); pg.idle()
    check("plus brings it back", off(2.4) == {}, off(2.4))
    pg.undo()
    check("undo: the half again", abs(pg.extent(2.4)["share"] / (math.pi * RADIUS ** 2 / W / H) - half) < 0.01, {})
    pg.seek(1.6); pg.push("objectSubtract"); pg.on((centre(1.6)[0] - 12) / W, centre(1.6)[1] / H); pg.idle(); pg.push("objectAdd")
    pg.on((centre(1.6)[0] - 12) / W, centre(1.6)[1] / H); pg.idle()
    r = track("objectAgainForward")
    there = api.eval(f"ObjectMask.extent(ObjectMask.maskAt([{json.dumps(pg.tracks()[-1])}], 2.4))")["share"] / (math.pi * RADIUS ** 2 / W / H)
    check("a corrected picture on the way of a new tracking is kept", r["ok"] and abs(there - half) < 0.05 and off(2.44, 3.0) == {}, {"share there": there, "corrected": half, "r": r})

    # ---- the AI process is gone in the middle
    def kill():
        on_the_way()
        os.kill(api.eval("AiWorker.pid"), signal.SIGKILL)
    pg.push("objectNew"); ball(1.6)
    r = track("objectForward", kill)
    print("  killed:", r, flush=True)
    check("the AI process is gone in the middle: what is done counts, or it goes on", r["ok"] and r["frames"] > 2 and len(ranges()) == 1, r)
    upto = min(ranges()[0][1] - 0.04, 3.0)
    check("and the masks are right", off(1.64, upto) == {}, off(1.64, upto))

    if not api.eval("AiModels.cpuMode"):                            # the video memory is full on the way
        full = os.path.join(R.WORK, "full")
        os.makedirs(full + "/next")
        api.exec(f"AiWorker.setForTests(60000, {{GCS_AI_TEST_FULL: {json.dumps(full)}}}); return true;")

        def fill(n):
            def f():
                on_the_way()
                for i in range(n):
                    open(f"{full}/next/{i}", "w").close()
            return f
        pg.push("objectNew"); ball(1.6)
        r = track("objectForward", fill(3))
        check("no video memory three times for one picture: it goes on to the end", r["ok"] and "not seen any more" in r["message"] and not os.listdir(full + "/next"), r)
        pg.push("objectNew"); ball(1.6)
        warn = lambda n, what: api.eval(inside(inside("root.contentItem.Window.window.contentItem.parent", "maskWarningTitle") + ".parent", n) + "." + what)  # noqa: E731
        up = lambda: api.eval(f"{S}.warning !== null")  # noqa: E731
        before = up()

        def elsewhere():
            fill(20)()
            api.exec("root.currentWorkspace = 'Editing'; return true;")
        r = track("objectForward", elsewhere)
        got = {"before": before, "up": up(), "title": warn("maskWarningTitle", "text"), "text": warn("maskWarningText", "text"), "seen": warn("maskWarningTitle", "visible")}
        snap("mask_warning.png")
        check("a warning comes up, also on another page", before is False and got["up"] is True and got["seen"] is True and "did not succeed" in got["title"] and "video memory is full" in got["text"], got)
        api.exec("root.currentWorkspace = 'Logging'; return true;"); settle()
        pg.seek(0.8)
        check("it stays full: what is done stays, and the reason is said also on another picture", r["ok"] and r["frames"] > 2 and len(ranges()) == 1 and note().startswith("The tracking broke off."), {"r": r, "note": note()})
        api.exec("AiWorker.setForTests(60000, {}); return true;")
        n = api.eval(f"{S}.done")
        others = api.eval("AiModels.otherGpus('sam21-tiny')")
        used = lambda: (api.eval("AiModels.item('sam21-tiny').device"), api.eval("AiModels.otherGpus('sam21-tiny')"))  # noqa: E731
        first_choice, during = used(), None
        print("  other GPUs:", others, flush=True)
        name = "maskWarningOther" if others else "maskWarningGoOn"
        click(api, inside(inside("root.contentItem.Window.window.contentItem.parent", "maskWarningTitle") + ".parent", name))
        if others:
            wait_until(lambda: api.eval("MaskTracker.running") is True, 20, "tracking on the other GPU")
            during = used()
        wait_until(lambda: api.eval(f"{S}.done") > n, 120, "the end of the tracking"); settle()
        check("with memory again: its button goes on to the end, and it is gone", up() is False and near(ranges(), [(1.6, 6.4)]), {"ranges": ranges()})
        if others:
            check("on the other GPU for this once, the choice in Settings stays", during[0] == first_choice[0] and all(o["id"] != others[0]["id"] for o in during[1]) and used() == first_choice,
                  {"before": first_choice, "during": during, "after": used()})
        check("the masks are right, and nothing is said any more", off(1.6, 1.64, 2.0, 2.4, 3.0) == {} and "broke off" not in note(), {"bad": off(1.6, 1.64, 2.0, 2.4, 3.0), "note": note()})

    print("PASS" if not R.fails else "FAIL: " + ", ".join(R.fails), flush=True)
    return 0 if not R.fails else 1


if __name__ == "__main__":
    sys.exit(main())
