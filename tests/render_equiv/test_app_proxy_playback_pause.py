#!/usr/bin/env python3
"""'Pause proxy generation during playback' (per project) + its interplay with the
manual 'Pause proxy generation' (silent, video-only synthetic media).

  setting off + play    generation continues while the timeline plays
  setting on  + play    the running encode is suspended (progress frozen), nothing new starts
  stop                  the SAME encode continues (no restart from 0), the queue completes
  manual + playback     both flags are separate: playback stop alone does not start the
                        queue while the manual pause is on; the running encode only
                        resumes (and finishes) after the playback hold ends

Run through tests/ui/run_ui_test.sh (via the render_equiv wrapper).
"""
import json
import os
import shutil
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.append(os.path.join(HERE, "..", "ui"))   # tests/ui has an inspect.py: append, never insert
sys.path.insert(0, HERE)
from gcs_api import GcsApi  # noqa: E402
import test_app_render as R  # noqa: E402
from test_app_timelines import clip, tr  # noqa: E402

WORK, MEDIA = R.WORK, R.MEDIA
W, H = R.W, R.H
check = R.check
wait_until = R.wait_until
E = R.E
NAMES = ("long1.mp4", "long2.mp4", "long3.mp4")
RES, FMT = "320x180", "h264_intra"
SECS = int(os.environ.get("PP_SECS", "400"))


def make_media():
    d = os.environ.get("PP_MEDIA", "/tmp/claude-1000/pp_longmedia")
    os.makedirs(d, exist_ok=True)
    first = os.path.join(d, NAMES[0])
    if not os.path.exists(first):
        subprocess.run(["/usr/bin/ffmpeg", "-v", "error", "-y", "-f", "lavfi", "-i",
                        f"testsrc2=size=1920x1080:rate=25:duration={SECS}", "-c:v", "libx264",
                        "-preset", "ultrafast", "-crf", "28", "-g", "25", "-bf", "0",
                        "-pix_fmt", "yuv420p", "-an", first], check=True)
    for n in NAMES[1:]:
        p = os.path.join(d, n)
        if not os.path.exists(p):
            subprocess.run(["/usr/bin/cp", first, p], check=True)
    return d


def make_project(d, media):
    os.makedirs(d, exist_ok=True)
    clips = [clip(f"p{i}", "V1", n, i * 4.0, 4.0, itemPath="file://" + os.path.join(media, n)) for i, n in enumerate(NAMES)]
    dur = "00:%02d:%02d.00" % (SECS // 60, SECS % 60)
    src = [{"audioChannels": 0, "duration": dur, "id": "item_" + n,
            "metadata": {"duration": dur, "hasAudioStream": False, "frameRate": "25.00 fps",
                         "resolution": "1920x1080", "videoCodec": "H.264"},
            "name": n, "path": "file://" + os.path.join(media, n), "type": "video"} for n in NAMES]
    proj = {
        "version": "1.0",
        "projectSettings": {"fileName": "pp.gpucs", "location": d, "name": "pp", "description": "",
                            "profile": {"width": W, "height": H, "fps": "25.00"},
                            "videoTracks": 1, "audioTracks": 1,
                            "thumbnails": {"video": False, "audio": False}, "decoder": "auto",
                            "proxy": {"enabled": False, "targetResolution": RES,
                                      "activeResolution": "Original (no proxy)", "format": FMT,
                                      "pauseDuringPlayback": False, "computeDevice": "cpu"},
                            "clipFitting": {"scaling": "fit", "anchorH": "center", "anchorV": "center"},
                            "renderQuality": {}, "currentWorkspace": "Editing"},
        "projectBin": {"sourceFiles": src},
        "timelines": {"count": 1, "active": "tl1", "nextId": 2, "items": [
            {"id": "tl1", "name": "Timeline 1", "settings": {"width": W, "height": H, "fps": "25.00"},
             "view": {"playhead_s": 0, "pps": 60, "contentX": 0, "contentY": 0, "trackHeight": 121},
             "state": {"clips": clips, "tracks": [tr("V1", "video"), tr("A1", "audio")],
                       "pixelsPerSecond": 60, "totalSeconds": 12, "masterVolume": 1,
                       "rippleAllTracks": False}}]},
        "audio": {}, "effects": {},
    }
    path = os.path.join(d, "pp.gpucs")
    with open(path, "w") as f:
        json.dump(proj, f, indent=2)
    return path


CM = "Backend.cacheManager"


def prog(api, n):
    return api.eval(f"{CM}.getProxyProgress('item_{n}', '{RES}', '{FMT}')")


def status(api, n):
    return api.eval(f"{CM}.getProxyStatus('item_{n}', '{RES}', '{FMT}')")


def snap(api):
    return {"st": [status(api, n) for n in NAMES], "pr": [prog(api, n) for n in NAMES],
            "gen": api.eval(f"{CM}.generatingProxyCount"), "pend": api.eval(f"{CM}.pendingProxyCount()"),
            "hold": api.eval(f"{CM}.proxyPlaybackHold")}


def running(api):
    for n in NAMES:
        if status(api, n) == "generating":
            return n
    return None


def set_setting(api, on):
    api.exec(f"Backend.setSetting('project/proxyPauseDuringPlayback', {str(on).lower()}); "
             f"{CM}.setProxyPauseDuringPlayback({str(on).lower()}); return true;")


def start_all(api):
    api.exec("(function(){ var names=%s; for (var i=0;i<names.length;i++) "
             "%s.requestProxyGeneration('item_'+names[i], '%s', '%s', 'cpu'); })(); return true;"
             % (json.dumps(list(NAMES)), CM, RES, FMT))


def is_playing(api):
    return api.eval(f"{E}.playing") is True


def fresh_project(api, path):
    shutil.rmtree(os.path.join(os.path.dirname(path), ".cache"), ignore_errors=True)
    R.load(api, path, len(NAMES))
    api.exec(f"{CM}.setProxyQueuePaused(false); return true;")


def main():
    api = GcsApi(timeout=90)
    media = make_media()
    path = make_project(os.path.join(WORK, "ppproj"), media)
    wait_until(lambda: api.eval("!!editingWorkspaceLoader.item") is True, 60, "workspace")
    api.exec("root.autosaveEnabled = false; return true;")
    R.load(api, path, len(NAMES))
    api.exec(f"{CM}.setProxyQueuePaused(false); return true;")

    # --- A. setting OFF: generation continues while playing ---
    set_setting(api, False)
    start_all(api)
    wait_until(lambda: (running(api) is not None and prog(api, running(api)) >= 2), 60, "encode running")
    api.exec(f"{E}.play(); return true;")
    wait_until(lambda: is_playing(api), 20, "playback starts")
    r = running(api)
    p1 = prog(api, r)
    time.sleep(2.5)
    p2 = prog(api, running(api) or r)
    check("setting off + play: generation continues during playback",
          p2 > p1 or status(api, r) == "ready", {"before": p1, "after": p2, "snap": snap(api)})
    api.exec(f"{E}.pause(); return true;")
    wait_until(lambda: not is_playing(api), 20, "playback stops")
    api.exec(f"{CM}.cancelAllProxyGeneration(); return true;")
    time.sleep(2)

    # --- B. setting ON: play suspends, stop continues from the same point ---
    fresh_project(api, path)   # cancelAll leaves the cancelled items "pending": start clean
    start_all(api)
    wait_until(lambda: (running(api) is not None and prog(api, running(api)) >= 3), 60, "encode running (B)")
    set_setting(api, True)
    r = running(api)
    api.exec(f"{E}.play(); return true;")
    wait_until(lambda: is_playing(api), 20, "playback starts (B)")
    time.sleep(1.5)   # worker poll latency 300 ms + in-flight frames
    s1 = snap(api)
    time.sleep(3.5)
    s2 = snap(api)
    check("setting on + play: hold engaged", s1["hold"] is True, s1)
    check("setting on + play: running encode suspended (progress frozen), nothing new starts",
          s1["pr"] == s2["pr"] and s2["st"][NAMES.index(r)] == "generating" and
          s2["gen"] == 1 and s2["pend"] == s1["pend"] and s2["st"] == s1["st"], {"s1": s1, "s2": s2})
    frozen = s2["pr"][NAMES.index(r)]
    api.exec(f"{E}.pause(); return true;")
    wait_until(lambda: not is_playing(api), 20, "playback stops (B)")
    wait_until(lambda: prog(api, r) > frozen or status(api, r) == "ready", 30, "encode continues after stop")
    after = prog(api, r)
    check("stop: the same encode continues from where it was (no restart from 0)",
          status(api, r) == "ready" or after >= frozen, {"frozen": frozen, "after": after})
    wait_until(lambda: all(status(api, n) == "ready" for n in NAMES), 240, "queue completes")
    check("stop: the queue completes", all(status(api, n) == "ready" for n in NAMES), snap(api))

    # --- C. manual pause + playback hold at the same time ---
    fresh_project(api, path)
    set_setting(api, True)
    start_all(api)
    wait_until(lambda: (running(api) is not None and prog(api, running(api)) >= 3), 60, "encode running (C)")
    r = running(api)
    api.exec(f"{CM}.setProxyQueuePaused(true); {E}.play(); return true;")
    wait_until(lambda: is_playing(api), 20, "playback starts (C)")
    time.sleep(1.5)
    c1 = snap(api)
    time.sleep(2.5)
    c2 = snap(api)
    check("manual pause + playback: the running encode is suspended (not finishing)",
          c1["pr"] == c2["pr"] and c2["st"][NAMES.index(r)] == "generating", {"c1": c1, "c2": c2})
    api.exec(f"{E}.pause(); return true;")
    wait_until(lambda: not is_playing(api), 20, "playback stops (C)")
    wait_until(lambda: status(api, r) == "ready", 120, "running encode finishes after the hold")
    time.sleep(3)
    c3 = snap(api)
    others = [c3["st"][i] for i, n in enumerate(NAMES) if n != r]
    check("manual pause stays: the running one finished, the queue does not start",
          c3["gen"] == 0 and c3["pend"] == 2 and all(o == "pending" for o in others), c3)
    api.exec(f"{CM}.setProxyQueuePaused(false); return true;")
    wait_until(lambda: all(status(api, n) == "ready" for n in NAMES), 240, "queue completes after manual resume")
    check("manual resume: the queue completes", True, snap(api))

    print("RESULT: PASS")


if __name__ == "__main__":
    try:
        main()
    except SystemExit:
        raise
    except Exception as e:  # noqa: BLE001
        print(f"RESULT: FAIL {e}")
        sys.exit(1)
