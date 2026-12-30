#!/usr/bin/env python3
"""Pausing playback: the picture and the playhead stop, neither of them steps back, and the
playhead is on the frame that is seen (Editing and Colour workspace, short and longer plays).
Then the same picture of the file is still there, also when playing began between two frames or
the clip is cut between two pictures of its file; and the export has the same pictures.

Run through tests/render_equiv/run_app.sh (RE_TEST_SCRIPT).
"""
import json
import os
import subprocess
import sys
import time

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from clip_common import GcsApi, R, T  # noqa: E402
from test_app_grade_keyframes import ready, seek  # noqa: E402
import test_app_nested as N  # noqa: E402

check, wait_until, P, E = R.check, R.wait_until, R.P, R.E
FRAME = 40.0        # ms, 25 fps
PLAYS = (0.35, 0.6, 1.0, 1.7)
STEPS = os.path.join(R.WORK, "steps.mp4")
FRAMES = (180, 195, 210, 230)       # of the timeline, for the export


def steps():
    """200 pictures, a bright square 16 px further to the right on each (70 in a row)."""
    w, h = 1280, 720
    p = subprocess.Popen(["ffmpeg", "-v", "error", "-y", "-f", "rawvideo", "-pix_fmt", "gray", "-s", f"{w}x{h}", "-r", "25", "-i", "-",
                          "-c:v", "libx264", "-crf", "10", "-pix_fmt", "yuv420p", "-g", "25", STEPS], stdin=subprocess.PIPE)
    for f in range(200):
        a = np.full((h, w), 16, np.uint8)
        row, col = divmod(f, 70)
        a[40 + row * 100:104 + row * 100, 16 * col + 16:16 * col + 80] = 235
        p.stdin.write(a.tobytes())
    p.stdin.close()
    assert p.wait() == 0


def stepped(offset):
    def edit(text):
        d = json.loads(text)
        for c in d["timelines"]["items"][0]["state"]["clips"]:
            if c["clipId"] in ("c3", "c4"):
                c.update(linkedClipId="", isLinked=False, linkGroupId="", effects="")
            if c["clipId"] == "c3":
                c.update(itemPath="file://" + STEPS, itemName="steps.mp4", hasAudio=False, sourceOffset=offset, durationSeconds=7.0, startTime=7.0)
            elif c["clipId"] != "c4":
                c["startTime"] += 30
        return json.dumps(d)
    return edit


def number(raw):
    """which picture of the file it is"""
    a = raw.reshape(R.H, R.W, 4)[:, :, :3].max(2) > 120
    y, x = np.nonzero(a)
    return round((x.min() * 1280 / R.W - 16) / 16) + 70 * round((y.min() * 720 / R.H - 40) / 100) if len(x) else -1


def check_speeds(api):
    """Clips with a speed, and a title that begins in the middle of a picture: always the picture
    nearest to the time, in the monitor and in the export."""
    title = {"clipId": "t", "clipKind": "title", "trackId": "V2", "startTime": 7.4, "durationSeconds": 3.0, "itemPath": "", "sourceOffset": 0,
             "hasVideo": True, "hasAudio": False, "hasTransition": False, "effects": "",
             "titleParams": json.dumps({"text": "x", "font-desc": "Sans 8", "color": 4278190080, "foreground-color": 0, "halignment": 4, "valignment": 4, "xpos": 0.9, "ypos": 0.9})}
    clip = [c for c in api.eval(f"{P}.clipsArray()") if c["clipId"] == "c3"][0]
    for speed, offset in ((1.25, 0.0), (1.3, 0.2), (0.5, 0.0)):
        clips = [dict(clip, effects="", speed=speed, sourceOffset=offset, durationSeconds=3.0), title]
        N.put(api, clips)
        tag = f"speed{round(speed * 100)}"
        seen = {f: number(v) for f, v in N.preview(api, FRAMES, tag).items()}
        out = {f: number(v) for f, v in N.render(api, clips, 10.0, tag)[0].items()}
        want = {f: (f - 175) * speed + offset * 25 for f in FRAMES}
        check(f"speed {speed}: the nearest picture of the file, in the monitor and in the export",
              all(abs(seen[f] - want[f]) <= 0.501 and out.get(f) == seen[f] for f in FRAMES), {"want": want, "monitor": seen, "export": out})


def check_start(api):
    """Playing begins with the next picture, and none of the first ones is left out: the picture that
    waited for the start is always "late", the mixer left out the next two or three for it."""
    gl = api.eval(f"{E}.glMode") is True

    def big(text):                                  # (it shows on a large canvas only; too much for the CPU timeline)
        d = json.loads(stepped(0.0)(text))
        if gl:
            d["timelines"]["items"][0]["settings"].update(width=3840, height=1640)
        return json.dumps(d)
    T.load_fixture(api, "pause_start", big)
    ready(api)
    gaps = []
    for start in (7.4, 8.52, 9.2, 10.0, 11.0, 6.96, 6.96):     # the last two: from the gap, the clip begins with the next picture
        seek(api, start)
        api.exec(f"{E}.setFrameWatch(true); {E}.play(); return true;")
        time.sleep(0.6)
        api.exec(f"{E}.pause(); return true;")
        ready(api)
        pts = [f["pts"] / 1e6 for f in api.eval(f"{E}.frameWatchLog()") if "pts" in f]
        api.exec(f"{E}.setFrameWatch(false); return true;")
        first = [start * 1000] + [p for p in pts if p > start * 1000 + 1][:7]
        gaps.append(round(max(b - a for a, b in zip(first, first[1:])) / FRAME) - 1)
    # (one start may stumble on a busy computer)
    check("playing starts without leaving out pictures", sum(g > 0 for g in gaps) <= 1, {"left out": gaps})


def check_pictures(api):
    for offset in (0.4, 0.425):                     # on a picture of the file; in the later half of one
        T.load_fixture(api, f"pause_steps_{round(offset * 1000)}", stepped(offset))
        ready(api)
        for ws in ("Editing", "Colour"):
            api.exec(f"{P}.selectOnly('c3'); root.currentWorkspace = '{ws}'; return true;")
            ready(api)
            bad = []
            for start in (7.32, 7.345, 7.355):      # on a frame of the timeline; in the later half of one
                seek(api, start)
                api.exec(f"{E}.setFrameWatch(true); {E}.play(); return true;")
                time.sleep(0.4)
                api.exec(f"{E}.pause(); return true;")
                ready(api)
                api.exec(f"{E}.seek({E}.position); return true;")
                ready(api)
                log = [f for f in api.eval(f"{E}.frameWatchLog()") if "pts" in f and f["max"] > 100]
                api.exec(f"{E}.setFrameWatch(false); return true;")
                same = [f["bbox"] for f in log if abs(f["pts"] - log[-1]["pts"]) < 2e6]
                if len(log) < 4 or len(same) < 2 or any(b != same[0] for b in same):
                    bad.append({"start": start, "log": [(round(f["pts"] / 1e6), f["bbox"]) for f in log[-4:]]})
            check(f"{ws}, the clip from {offset} s of its file: stopped, the same picture stays when it is drawn again", bad == [], {"bad": bad})
        tag = f"steps{round(offset * 1000)}"
        clips = api.eval("root.getTimelineClipsForRender('')")
        seen = N.preview(api, FRAMES, tag)
        N.same(f"the clip from {offset} s of its file: the export has the pictures of the monitor", seen, N.render(api, clips, 10.0, tag)[0], limit=8)


def main():
    api = GcsApi(timeout=90)
    wait_until(lambda: api.eval(f"!!(editingWorkspaceLoader.item && {P})") is True, 60, "workspace")
    T.load_fixture(api, "pause_pos", lambda text: text)
    ready(api)
    api.exec("""var p = Qt.createQmlObject('import QtQuick; Item { objectName: "pauseProbe"; property var log: []; property var eng: null; '
        + 'Connections { target: eng; function onPositionChanged() { log.push([eng.position, eng.playing]) } } }', root.contentItem);
        p.eng = """ + E + "; return true;")
    probe = "(function(){var c=root.contentItem.children; for(var i=0;i<c.length;i++) if(c[i].objectName==='pauseProbe') return c[i]})()"
    for ws in ("Editing", "Colour"):
        api.exec(f"{P}.selectOnly('c3'); root.currentWorkspace = '{ws}'; return true;")
        ready(api)
        rows = []
        for secs in PLAYS:
            seek(api, 7.32)
            api.exec(f"{probe}.log = []; {E}.setFrameWatch(true); {E}.play(); return true;")
            time.sleep(secs)
            api.exec(f"{E}.pause(); return true;")
            ready(api)
            pos = api.eval(f"{probe}.log")
            pts = [f["pts"] / 1e6 for f in api.eval(f"{E}.frameWatchLog()") if "pts" in f]
            end, seen = api.eval(f"{E}.position"), api.eval(f"{E}.lastCanvasPtsNs()") / 1e6
            api.exec(f"{E}.setFrameWatch(false); return true;")
            top = max([p for p, playing in pos if playing] or [0])
            rows.append({"played_s": secs, "playhead": end, "picture": round(seen, 1), "playhead_back": top - end,
                         "picture_back": round(max(pts) - seen, 1), "frames": len(pts)})
            print("  ", ws, rows[-1], flush=True)
        check(f"{ws}: it did play", all(r["frames"] > 3 for r in rows), {"rows": rows})
        check(f"{ws}: the picture never steps back", all(r["picture_back"] < 1 for r in rows), {"ms": [r["picture_back"] for r in rows]})
        check(f"{ws}: the playhead is on the frame that is seen", all(-1 <= r["playhead"] - r["picture"] < FRAME for r in rows),
              {"ms": [round(r["playhead"] - r["picture"], 1) for r in rows]})
        check(f"{ws}: the playhead does not step back (one frame at most)", all(r["playhead_back"] <= FRAME for r in rows), {"ms": [r["playhead_back"] for r in rows]})
    steps()
    check_start(api)
    check_pictures(api)
    check_speeds(api)
    print("PASS" if not R.fails else "FAIL: " + ", ".join(R.fails), flush=True)
    return 0 if not R.fails else 1


if __name__ == "__main__":
    sys.exit(main())
