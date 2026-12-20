#!/usr/bin/env python3
"""Synthetic, silent fixture project for test_edit_golden.py.

    golden_fixture.py DIR      write DIR/<media> + DIR/golden.gpucs

Everything is generated (ffmpeg lavfi, like tests/uaf_canary/uaf_canary.py
mkproj) so the golden test does not depend on tests/sourceFiles or
tests/testProjects, which are not in git. Media are tiny and SILENT.

Layout (seconds; "~" = linked A/V pair):

    V2  v2a [2,6) fx            v2b [7,9)
    V1  v1a [0,4) ~ a1a   v1b [4,8) ~ a1b        v1c [10,13)
    A1  a1a [0,4)         a1b [4,8)              a1c [10,13)
    A2  a2a [0,5)

Every clip has source handles on both sides where it matters (v1a/v1b for
the transition cases: v1a uses source [1,5), v1b source [2,6) of 10 s).
"""
import json
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
if os.path.dirname(HERE) not in sys.path:
    sys.path.insert(0, os.path.dirname(HERE))

import common_project  # noqa: E402

PROJECT_NAME = "golden"
FPS = 25


def _media(d):
    media = {
        "pic.mp4": ["-f", "lavfi", "-i", f"testsrc=size=320x180:rate={FPS}:duration=10",
                    "-c:v", "libx264", "-pix_fmt", "yuv420p", "-g", str(FPS)],
        "bars.mp4": ["-f", "lavfi", "-i", f"smptebars=size=320x180:rate={FPS}:duration=10",
                     "-c:v", "libx264", "-pix_fmt", "yuv420p", "-g", str(FPS)],
        # Silent: tests must never make noise, even if the null sink is missing.
        "sil.wav": ["-f", "lavfi", "-i", "anullsrc=r=48000:cl=stereo", "-t", "10",
                    "-c:a", "pcm_s16le"],
    }
    for name, args in media.items():
        out = os.path.join(d, name)
        if not os.path.exists(out):
            subprocess.run(["ffmpeg", "-v", "error", "-y", *args, out], check=True)


def make(d):
    d = os.path.abspath(d)
    os.makedirs(d, exist_ok=True)
    _media(d)

    def src(i, name, typ, video):
        e = {"audioChannels": 0 if video else 2, "duration": "00:00:10.00", "id": i,
             "metadata": {"duration": "00:00:10.00", "hasAudioStream": not video},
             "name": name, "path": "file://" + os.path.join(d, name), "type": typ}
        if video:
            e["metadata"].update({"frameRate": "25.00 fps", "resolution": "320x180",
                                  "videoCodec": "H.264"})
        return e

    items = {"pic.mp4": "item_1_1", "bars.mp4": "item_2_2", "sil.wav": "item_3_3"}

    def clip(cid, tr, name, start, dur, off=0.0, linked="", group="", effects=""):
        audio = tr.startswith("A")
        return {"clipId": cid, "trackId": tr, "itemName": name,
                "itemPath": "file://" + os.path.join(d, name),
                "startTime": start, "durationSeconds": dur, "sourceOffset": off,
                "hasVideo": not audio, "hasAudio": audio, "hasTransition": False,
                "transitionDuration": 0, "transitionType": "", "transitionCutOffset": 0,
                "transitionOriginalBId": "", "transitionOriginalStartB": 0,
                "transitionAudioTrimA": 0, "linkGroupId": group, "linkedClipId": linked,
                "isLinked": linked != "", "sourceItemId": items[name], "waveformPath": "",
                "effects": effects, "clipKind": "", "titleParams": ""}

    bc = json.dumps([{"id": "fx_br_1", "type": "brightness", "name": "Brightness (frei0r)",
                      "enabled": True, "params": {"brightness": 0.6}}])
    clips = [
        clip("v1a", "V1", "pic.mp4", 0.0, 4.0, 1.0, "a1a", "link_g1"),
        clip("a1a", "A1", "sil.wav", 0.0, 4.0, 1.0, "v1a", "link_g1"),
        clip("v1b", "V1", "pic.mp4", 4.0, 4.0, 2.0, "a1b", "link_g2"),
        clip("a1b", "A1", "sil.wav", 4.0, 4.0, 2.0, "v1b", "link_g2"),
        clip("v1c", "V1", "bars.mp4", 10.0, 3.0, 1.0),
        clip("a1c", "A1", "sil.wav", 10.0, 3.0, 1.0),
        clip("v2a", "V2", "bars.mp4", 2.0, 4.0, 0.0, effects=bc),
        clip("v2b", "V2", "pic.mp4", 7.0, 2.0, 3.0),
        clip("a2a", "A2", "sil.wav", 0.0, 5.0, 0.0),
    ]

    def track(tid, typ):
        return {"trackId": tid, "type": typ, "name": "", "disabled": False, "hidden": False,
                "muted": False, "volume": 1, "solo": False, "pan": 0, "locked": False}

    proj = {
        "version": "1.0",
        "projectSettings": {
            "fileName": PROJECT_NAME + ".gpucs", "location": d, "name": PROJECT_NAME,
            "description": "",
            "profile": {"width": 320, "height": 180, "fps": "25.00"},
            "videoTracks": 2, "audioTracks": 2,
            "thumbnails": {"video": False, "audio": False}, "decoder": "nvdec_h264",
            "proxy": {"enabled": False, "targetResolution": "960x540",
                      "activeResolution": "Original (no proxy)", "format": "h264_intra",
                      "pauseDuringPlayback": False, "computeDevice": ""},
            "clipFitting": {"scaling": "fit", "anchorH": "center", "anchorV": "center"},
            "renderQuality": {}, "currentWorkspace": "Editing"},
        "projectBin": {"sourceFiles": [src("item_1_1", "pic.mp4", "video", True),
                                       src("item_2_2", "bars.mp4", "video", True),
                                       src("item_3_3", "sil.wav", "audio", False)]},
        "editing": {"clips": clips,
                    "tracks": [track("V2", "video"), track("V1", "video"),
                               track("A1", "audio"), track("A2", "audio")],
                    "pixelsPerSecond": 60, "totalSeconds": 20, "masterVolume": 1,
                    "rippleAllTracks": False},
        "audio": {}, "effects": {}}
    path = os.path.join(d, PROJECT_NAME + ".gpucs")
    with open(path, "w") as f:
        json.dump(common_project.to_timelines(proj), f, indent=2)
    return path


if __name__ == "__main__":
    if len(sys.argv) != 2:
        print(__doc__)
        sys.exit(2)
    print(make(sys.argv[1]))
