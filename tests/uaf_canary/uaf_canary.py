#!/usr/bin/env python3
"""
GES use-after-free canary - helper for tests/uaf_canary/uaf_canary.sh.

  uaf_canary.py mkproj DIR        generate test media + DIR/uafcanary.gpucs
  uaf_canary.py drive DIR OPS     connect to the running app (GCS_TEST_API),
                                  load the project and run OPS paused
                                  scrub+edit operations (seek, then delete or
                                  split the clip under the playhead)
  uaf_canary.py classify APPLOG   print CRASH-GES / CRASH-OTHER / NOCRASH

The edit pattern is the "F1" family of the 2026-12 UAF investigation: with
GCS_RETAIN_SOURCES=0 on GStreamer/GES 1.28.8 it crashed 7 of 8 runs in
libges _pad_added_cb / _no_more_pads_cb (see TimelineEngine.h,
"GESSource keep-alive").
"""
import json
import os
import random
import re
import subprocess
import sys
import time

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "ui"))
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))

import common_project  # noqa: E402

E = "editingWorkspaceLoader.item.timelineEngine"
PROJ = "uafcanary"


def mkproj(d):
    os.makedirs(d, exist_ok=True)
    media = {
        "under.mp4": ["-f", "lavfi", "-i", "testsrc=size=640x512:rate=25:duration=10",
                      "-c:v", "libx264", "-pix_fmt", "yuv444p", "-g", "25"],
        "bg.mp4": ["-f", "lavfi", "-i", "smptebars=size=640x512:rate=25:duration=10",
                   "-c:v", "libx264", "-pix_fmt", "yuv444p", "-g", "25"],
        # Silent: tests must never make noise, even if the null sink is missing.
        "sil.wav": ["-f", "lavfi", "-i", "anullsrc=r=48000:cl=stereo", "-t", "10",
                    "-c:a", "pcm_s16le"],
    }
    for name, args in media.items():
        out = os.path.join(d, name)
        if not os.path.exists(out):
            subprocess.run(["ffmpeg", "-v", "error", "-y", *args, out], check=True)

    def src(i, name, typ, video):
        e = {"audioChannels": 0 if video else 2, "duration": "00:00:10.00", "id": i,
             "metadata": {"duration": "00:00:10.00", "hasAudioStream": not video},
             "name": name, "path": "file://" + os.path.join(d, name), "type": typ}
        if video:
            e["metadata"].update({"frameRate": "25.00 fps", "resolution": "640x512",
                                  "videoCodec": "H.264"})
        return e

    def clip(cid, tr, item, name, start, dur, audio, effects=""):
        return {"clipId": cid, "trackId": tr, "itemName": name,
                "itemPath": "file://" + os.path.join(d, name),
                "startTime": round(start, 3), "durationSeconds": dur, "sourceOffset": 0,
                "hasVideo": not audio, "hasAudio": audio, "hasTransition": False,
                "transitionDuration": 0, "transitionType": "", "transitionCutOffset": 0,
                "transitionOriginalBId": "", "transitionOriginalStartB": 0,
                "transitionAudioTrimA": 0, "linkGroupId": "", "linkedClipId": "",
                "isLinked": False, "sourceItemId": item, "waveformPath": "",
                "effects": effects, "clipKind": "", "titleParams": ""}

    chroma = json.dumps([{"id": "fx_ck_1", "type": "colorkey", "name": "Chroma Key",
                          "enabled": True, "params": {
                              "color-to-select-r": 0.0, "color-to-select-g": 0.0,
                              "color-to-select-b": 0.0, "invert-selection": True,
                              "selection-subspace": 0.0, "subspace-shape": 0.5,
                              "edge-mode": 0.0, "operation": 0.0,
                              "delta-r---a---hue": 0.2, "delta-g---b---chroma": 0.2,
                              "delta-b---i---i": 0.2, "slope": 0.0}}])
    clips = []
    n = 1
    for i in range(15):                     # V1/V2: 15 x 2.5 s
        clips.append(clip(f"c{n}", "V1", "item_2_2", "under.mp4", i * 2.5, 2.5, False)); n += 1
        clips.append(clip("clip_top" if i == 0 else f"c{n}", "V2", "item_1_1", "bg.mp4",
                          i * 2.5, 2.5, False, chroma if i == 0 else "")); n += 1
    for i in range(10):                     # A1-A3: 10 x 3 s, 0.7 s gaps
        for tr in ("A1", "A2", "A3"):
            clips.append(clip(f"a{n}", tr, "item_3_3", "sil.wav", i * 3.7, 3.0, True)); n += 1

    def track(tid, typ):
        return {"trackId": tid, "type": typ, "name": "", "disabled": False, "hidden": False,
                "muted": False, "volume": 1, "solo": False, "pan": 0, "locked": False}

    proj = {
        "version": "1.0",
        "projectSettings": {
            "fileName": PROJ + ".gpucs", "location": d, "name": PROJ, "description": "",
            "profile": {"width": 640, "height": 512, "fps": "25.00"},
            "videoTracks": 2, "audioTracks": 3,
            "thumbnails": {"video": True, "audio": True}, "decoder": "nvdec_h264",
            "proxy": {"enabled": False, "targetResolution": "960x540",
                      "activeResolution": "Original (no proxy)", "format": "h264_intra",
                      "pauseDuringPlayback": False, "computeDevice": ""},
            "clipFitting": {"scaling": "fit", "anchorH": "center", "anchorV": "center"},
            "renderQuality": {}, "currentWorkspace": "Editing"},
        "projectBin": {"sourceFiles": [src("item_1_1", "bg.mp4", "video", True),
                                       src("item_2_2", "under.mp4", "video", True),
                                       src("item_3_3", "sil.wav", "audio", False)]},
        "editing": {"clips": clips,
                    "tracks": [track("V2", "video"), track("V1", "video"),
                               track("A1", "audio"), track("A2", "audio"),
                               track("A3", "audio")],
                    "pixelsPerSecond": 18.5, "totalSeconds": 40, "masterVolume": 1,
                    "rippleAllTracks": False},
        "audio": {}, "effects": {}}
    with open(os.path.join(d, PROJ + ".gpucs"), "w") as f:
        json.dump(common_project.to_timelines(proj), f, indent=2)


CLIPAT = ('(function(t,tr){var tp=root.timelinePanelRef;for(var i=0;i<tp.clipsModel.count;i++)'
          '{var c=tp.clipsModel.get(i);if(c.trackId===tr&&c.startTime<=t+1e-6&&'
          't<c.startTime+c.durationSeconds-1e-6)return [c.clipId,c.startTime,c.durationSeconds];}'
          'return null;})')


def drive(d, ops):
    from gcs_api import GcsApi
    path = os.path.join(d, PROJ + ".gpucs")
    api = None
    for _ in range(40):
        try:
            api = GcsApi(socket_path=os.environ.get("GCS_TEST_API_SOCKET"), timeout=60)
            break
        except Exception:
            time.sleep(1)
    if api is None:
        print("HARNESS ERROR: cannot connect to the test API")
        return 2

    def load(wait):
        api.exec(f'root.loadProject("{path}"); return true;')
        api.wait_for("root.isProjectOpen === true", timeout=40)
        api.exec('root.currentWorkspace = "Editing"; return true;')
        api.wait_for("!!(editingWorkspaceLoader && editingWorkspaceLoader.item && "
                     "root.timelinePanelRef)", timeout=40)
        time.sleep(wait)

    random.seed(os.getpid())
    load(4)
    done = 0
    try:
        total = api.eval(f"{E}.totalDuration")
        for k in range(ops):
            if k and k % 50 == 0:
                load(3)
                total = api.eval(f"{E}.totalDuration")
            t = random.randint(0, max(1000, int(total) - 500))
            api.exec(f"{E}.seek({t}, true); return true;")
            time.sleep(random.uniform(0, 0.35))
            c = api.eval(f'{CLIPAT}({t / 1000.0},"{random.choice(["V1", "V2"])}")')
            if c:
                cid, st, du = c
                if random.random() < 0.5 or du < 0.3:
                    api.exec(f'root.timelinePanelRef.deleteClipById("{cid}", true); return true;')
                else:
                    T = round(st + du * random.uniform(0.25, 0.75), 3)
                    api.exec('var tp=root.timelinePanelRef; var i=tp.findClipRowById("%s"); '
                             'if(i>=0) tp.splitClipTargets([{index:i,data:tp.clipsModel.get(i)}],'
                             '%s,true); return true;' % (cid, T))
            done = k + 1
            time.sleep(random.uniform(0.03, 0.15))
    except Exception as e:                  # the app died under us: expected on a crash
        print(f"API lost after {done} ops: {e}")
        return 1
    print(f"ops done {done}")
    return 0


def classify(log):
    text = open(log, errors="replace").read()
    m = re.search(r"=== GPU Cine Studio crashed: (\w+).*?===\n(.*?)=== end of backtrace", text, re.S)
    if not m:
        print("NOCRASH")
        return
    top = m.group(2).strip().splitlines()[:6]
    ges = any("libges-1.0" in f for f in top)
    print(("CRASH-GES " if ges else "CRASH-OTHER ") + m.group(1))
    for f in top:
        print("    " + re.sub(r"^.*/", "", f))


if __name__ == "__main__":
    cmd = sys.argv[1] if len(sys.argv) > 1 else ""
    if cmd == "mkproj":
        mkproj(os.path.abspath(sys.argv[2]))
    elif cmd == "drive":
        sys.exit(drive(os.path.abspath(sys.argv[2]), int(sys.argv[3])))
    elif cmd == "classify":
        classify(sys.argv[2])
    else:
        print(__doc__)
        sys.exit(2)
