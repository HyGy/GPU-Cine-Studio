#!/usr/bin/env python3
"""Fixture projects for test_mcp_edits.py (silent, generated media).

    edits_fixture.py DIR      writes DIR/edits24.gpucs, DIR/edits2997.gpucs

edits24 (24 fps, 320x180) - the user's scenario: a long music clip with a
volume effect, keyframes around 108 s:

    V1  v1 [0,8) pic, fx brightness 0.6     v2 [8,10) bars
    A1  m1 [1,116) music.wav (sourceOffset 3), fx volume 0.8 (static)
    A2  s1 [0,10) sil

edits2997 (30000/1001 fps):

    V1  x1 [0,10) pic
    A1  y1 [0,10) sil, fx volume 1.0
"""
import json
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.dirname(HERE))

import read_fixture  # noqa: E402
import common_project  # noqa: E402
from read_fixture import _clip, _project, _src, _track  # noqa: E402


def _music(d):
    # 130 s of silence, mono 22.05 kHz (small): "music" for the scenario.
    out = os.path.join(d, "music.wav")
    if not os.path.exists(out):
        subprocess.run(["ffmpeg", "-v", "error", "-y", "-f", "lavfi", "-i", "anullsrc=r=22050:cl=mono",
                        "-t", "130", "-c:a", "pcm_s16le", out], check=True)


def make(d):
    d = os.path.abspath(d)
    os.makedirs(d, exist_ok=True)
    read_fixture.golden_fixture._media(d)
    _music(d)
    items = {"pic.mp4": "item_1_1", "bars.mp4": "item_2_2", "sil.wav": "item_3_3", "music.wav": "item_4_4"}
    bin_files = [_src(d, "item_1_1", "pic.mp4", "video", True), _src(d, "item_2_2", "bars.mp4", "video", True),
                 _src(d, "item_3_3", "sil.wav", "audio", False), _src(d, "item_4_4", "music.wav", "audio", False)]
    bin_files[3]["duration"] = "00:02:10.00"

    fx_br = json.dumps([{"id": "fx_br_1", "type": "brightness", "name": "Brightness (frei0r)", "enabled": True,
                         "params": {"brightness": 0.6}}])
    fx_vol = json.dumps([{"id": "fx_vol_1", "type": "volume", "name": "Volume", "enabled": True,
                          "params": {"volume": 0.8}}])
    clips = [
        _clip(d, items, "v1", "V1", "pic.mp4", 0.0, 8.0, 0.0, effects=fx_br),
        _clip(d, items, "v2", "V1", "bars.mp4", 8.0, 2.0, 0.0),
        _clip(d, items, "m1", "A1", "music.wav", 1.0, 115.0, 3.0, effects=fx_vol),
        _clip(d, items, "s1", "A2", "sil.wav", 0.0, 10.0, 0.0),
    ]
    tracks = [_track("V1", "video"), _track("A1", "audio"), _track("A2", "audio")]
    p24 = os.path.join(d, "edits24.gpucs")
    prj = _project(d, "edits24", "24.00", bin_files, clips, tracks)
    common_project.active_state(prj)["totalSeconds"] = 130
    with open(p24, "w") as f:
        json.dump(prj, f, indent=2)

    fx_vol2 = json.dumps([{"id": "fx_vol_2", "type": "volume", "name": "Volume", "enabled": True,
                           "params": {"volume": 1.0}}])
    clips_b = [
        _clip(d, items, "x1", "V1", "pic.mp4", 0.0, 10.0, 0.0),
        _clip(d, items, "y1", "A1", "sil.wav", 0.0, 10.0, 0.0, effects=fx_vol2),
    ]
    p2997 = os.path.join(d, "edits2997.gpucs")
    with open(p2997, "w") as f:
        json.dump(_project(d, "edits2997", "30000/1001", bin_files[:3], clips_b,
                           [_track("V1", "video"), _track("A1", "audio")]), f, indent=2)
    return p24, p2997


if __name__ == "__main__":
    if len(sys.argv) != 2:
        print(__doc__)
        sys.exit(2)
    print(make(sys.argv[1]))
