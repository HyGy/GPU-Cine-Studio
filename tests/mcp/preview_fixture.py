#!/usr/bin/env python3
"""Fixture projects for test_mcp_preview.py (silent, generated media).

    preview_fixture.py DIR      writes DIR/previewA.gpucs, DIR/previewB.gpucs

previewA (25 fps, 320x180, video only):

    V1  r1 [0,2.5) red  =dissolve 1s= b1 [1.5,4) blue      (cut at 2.0)
        k1 [5,9) green, brightness keyframes (clip time 0 s: 0.2, 4 s: 0.8)

previewB (30000/1001 fps, 320x180): V1  x1 [0,10) red
"""
import json
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

from read_fixture import _clip, _project, _src, _track  # noqa: E402

COLORS = {"red.mp4": "0xFF0000", "blue.mp4": "0x0000FF", "green.mp4": "0x00C800"}
ITEMS = {"red.mp4": "item_1_1", "blue.mp4": "item_2_2", "green.mp4": "item_3_3"}


def media(d):
    for name, col in COLORS.items():
        out = os.path.join(d, name)
        if os.path.exists(out):
            continue
        subprocess.run(["ffmpeg", "-v", "error", "-y", "-f", "lavfi", "-i",
                        f"color=c={col}:s=320x180:r=25:d=10", "-an", "-c:v", "libx264", "-pix_fmt", "yuv420p",
                        "-g", "25", "-bf", "0", "-color_primaries", "bt709", "-color_trc", "bt709",
                        "-colorspace", "bt709", out], check=True)


def make(d):
    d = os.path.abspath(d)
    os.makedirs(d, exist_ok=True)
    media(d)
    bin_files = [_src(d, ITEMS[n], n, "video", True) for n in COLORS]
    fx = json.dumps([{"id": "fx_br_1", "type": "brightness", "name": "Brightness (frei0r)", "enabled": True,
                      "params": {"brightness": {"kf": [{"t": 0.0, "v": 0.2}, {"t": 4.0, "v": 0.8}]}}}])
    tr = dict(hasTransition=True, transitionDuration=1.0, transitionType="dissolve", transitionCutOffset=0.5,
              transitionOriginalBId="b1", transitionOriginalStartB=2.0)
    clips = [
        _clip(d, ITEMS, "r1", "V1", "red.mp4", 0.0, 2.5, 0.0, **tr),
        _clip(d, ITEMS, "b1", "V1", "blue.mp4", 1.5, 2.5, 0.0),
        _clip(d, ITEMS, "k1", "V1", "green.mp4", 5.0, 4.0, 0.0, effects=fx),
    ]
    pa = os.path.join(d, "previewA.gpucs")
    with open(pa, "w") as f:
        json.dump(_project(d, "previewA", "25.00", bin_files, clips, [_track("V1", "video")]), f, indent=2)
    pb = os.path.join(d, "previewB.gpucs")
    with open(pb, "w") as f:
        json.dump(_project(d, "previewB", "30000/1001", bin_files[:1],
                           [_clip(d, ITEMS, "x1", "V1", "red.mp4", 0.0, 10.0, 0.0)], [_track("V1", "video")]),
                  f, indent=2)
    return pa, pb


if __name__ == "__main__":
    if len(sys.argv) != 2:
        print(__doc__)
        sys.exit(2)
    print(make(sys.argv[1]))
