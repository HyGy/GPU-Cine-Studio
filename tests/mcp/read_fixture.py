#!/usr/bin/env python3
"""Fixture projects for test_mcp_read.py (silent, generated media - the
golden fixture's media, tests/ui/golden_fixture.py).

    read_fixture.py DIR      writes DIR/readA.gpucs, DIR/readB.gpucs

readA (25 fps, 320x180) - transitions, links, effects, a title, bin folders:

    V2  v2a [2,6) bars, fx brightness + contrast(off)     title1 [10,13)
    V1  v1a [0,4.5) ~a1a =dissolve 1s= v1b [3.5,8) ~a1b    v1c [10,13)
    A1  a1a [0,4.5)      =crossfade 1s= a1b [3.5,8)        a1c [10,13)
    A2  a2a [0,5)
    (the transitions sit on the LEFT clips v1a / a1a, cut at 4.0)

    bin: Footage/ {pic.mp4, bars.mp4}, Empty/ {}, sil.wav, title "Hello"

readB (30000/1001 fps) - frame / timecode conversion at 29.97:

    V1  x1 [0,10) pic   x2 [12.5,13.3) bars
    A1  y1 [1.001,2.002) sil
"""
import json
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
UI_DIR = os.path.join(os.path.dirname(HERE), "ui")
if UI_DIR not in sys.path:
    sys.path.append(UI_DIR)
TESTS_DIR = os.path.dirname(HERE)
if TESTS_DIR not in sys.path:
    sys.path.append(TESTS_DIR)

import golden_fixture  # noqa: E402
import common_project  # noqa: E402

TITLE_PARAMS = json.dumps({"text": "Hello", "font-desc": "Sans Bold 36", "color": 4294967295.0,
                           "outline-color": 4278190080.0, "foreground-color": 0.0, "draw-shadow": True,
                           "shaded-background": False, "halignment": "position", "valignment": "position",
                           "xpos": 0.5, "ypos": 0.3}, separators=(",", ":"))


def _src(d, i, name, typ, video):
    e = {"audioChannels": 0 if video else 2, "duration": "00:00:10.00", "id": i, "name": name,
         "path": "file://" + os.path.join(d, name), "type": typ}
    return e


def _clip(d, items, cid, tr, name, start, dur, off=0.0, linked="", group="", effects="", **kw):
    audio = tr.startswith("A")
    c = {"clipId": cid, "trackId": tr, "itemName": name,
         "itemPath": "file://" + os.path.join(d, name) if name in items else "",
         "startTime": start, "durationSeconds": dur, "sourceOffset": off,
         "hasVideo": not audio, "hasAudio": audio, "hasTransition": False,
         "transitionDuration": 0, "transitionType": "", "transitionCutOffset": 0,
         "transitionOriginalBId": "", "transitionOriginalStartB": 0,
         "transitionAudioTrimA": 0, "linkGroupId": group, "linkedClipId": linked,
         "isLinked": linked != "", "sourceItemId": items.get(name, ""), "waveformPath": "",
         "effects": effects, "clipKind": "", "titleParams": ""}
    c.update(kw)
    return c


def _track(tid, typ):
    return {"trackId": tid, "type": typ, "name": "", "disabled": False, "hidden": False,
            "muted": False, "volume": 1, "solo": False, "pan": 0, "locked": False}


def _project(d, name, fps, bin_files, clips, tracks):
    proj = {
        "version": "1.0",
        "projectSettings": {
            "fileName": name + ".gpucs", "location": d, "name": name, "description": "mcp read fixture",
            "profile": {"width": 320, "height": 180, "fps": fps},
            "videoTracks": sum(1 for t in tracks if t["type"] == "video"),
            "audioTracks": sum(1 for t in tracks if t["type"] == "audio"),
            "thumbnails": {"video": False, "audio": False}, "decoder": "nvdec_h264",
            "proxy": {"enabled": False, "targetResolution": "960x540",
                      "activeResolution": "Original (no proxy)", "format": "h264_intra",
                      "pauseDuringPlayback": False, "computeDevice": ""},
            "clipFitting": {"scaling": "fit", "anchorH": "center", "anchorV": "center"},
            "renderQuality": {}, "currentWorkspace": "Editing"},
        "projectBin": {"sourceFiles": bin_files},
        "editing": {"clips": clips, "tracks": tracks, "pixelsPerSecond": 60, "totalSeconds": 20,
                    "masterVolume": 1, "rippleAllTracks": False},
        "audio": {}, "effects": {}}
    return common_project.to_timelines(proj)


def make(d):
    d = os.path.abspath(d)
    os.makedirs(d, exist_ok=True)
    golden_fixture._media(d)
    items = {"pic.mp4": "item_1_1", "bars.mp4": "item_2_2", "sil.wav": "item_3_3"}

    # ---- A
    fx = json.dumps([
        {"id": "fx_br_1", "type": "brightness", "name": "Brightness (frei0r)", "enabled": True,
         "params": {"brightness": 0.6}},
        {"id": "fx_ct_1", "type": "contrast", "name": "Contrast (frei0r)", "enabled": False,
         "params": {"contrast": 0.4}}])
    tr_v = dict(hasTransition=True, transitionDuration=1.0, transitionType="dissolve", transitionCutOffset=0.5,
                transitionOriginalBId="v1b", transitionOriginalStartB=4.0)
    tr_a = dict(hasTransition=True, transitionDuration=1.0, transitionType="crossfade", transitionCutOffset=0.5,
                transitionOriginalBId="a1b", transitionOriginalStartB=4.0)
    clips = [
        _clip(d, items, "v1a", "V1", "pic.mp4", 0.0, 4.5, 1.0, "a1a", "link_g1", **tr_v),
        _clip(d, items, "a1a", "A1", "sil.wav", 0.0, 4.5, 1.0, "v1a", "link_g1", **tr_a),
        _clip(d, items, "v1b", "V1", "pic.mp4", 3.5, 4.5, 1.5, "a1b", "link_g2"),
        _clip(d, items, "a1b", "A1", "sil.wav", 3.5, 4.5, 1.5, "v1b", "link_g2"),
        _clip(d, items, "v1c", "V1", "bars.mp4", 10.0, 3.0, 1.0),
        _clip(d, items, "a1c", "A1", "sil.wav", 10.0, 3.0, 1.0),
        _clip(d, items, "v2a", "V2", "bars.mp4", 2.0, 4.0, 0.0, effects=fx),
        _clip(d, items, "title1", "V2", "Hello", 10.0, 3.0, 0.0, clipKind="title", titleParams=TITLE_PARAMS),
        _clip(d, items, "a2a", "A2", "sil.wav", 0.0, 5.0, 0.0),
    ]
    bin_files = [
        {"id": "folder_1", "type": "folder", "name": "Footage", "children": [
            _src(d, "item_1_1", "pic.mp4", "video", True),
            _src(d, "item_2_2", "bars.mp4", "video", True)]},
        {"id": "folder_2", "type": "folder", "name": "Empty"},
        _src(d, "item_3_3", "sil.wav", "audio", False),
        {"id": "item_t1", "type": "title", "name": "Hello", "titleParams": TITLE_PARAMS,
         "duration": "00:00:05.00"},
    ]
    tracks = [_track("V2", "video"), _track("V1", "video"), _track("A1", "audio"), _track("A2", "audio")]
    pa = os.path.join(d, "readA.gpucs")
    with open(pa, "w") as f:
        json.dump(_project(d, "readA", "25.00", bin_files, clips, tracks), f, indent=2)

    # ---- B
    clips_b = [
        _clip(d, items, "x1", "V1", "pic.mp4", 0.0, 10.0, 0.0),
        _clip(d, items, "x2", "V1", "bars.mp4", 12.5, 0.8, 2.0),
        _clip(d, items, "y1", "A1", "sil.wav", 1.001, 1.001, 0.0),
    ]
    bin_b = [_src(d, "item_1_1", "pic.mp4", "video", True), _src(d, "item_2_2", "bars.mp4", "video", True),
             _src(d, "item_3_3", "sil.wav", "audio", False)]
    pb = os.path.join(d, "readB.gpucs")
    with open(pb, "w") as f:
        json.dump(_project(d, "readB", "30000/1001", bin_b, clips_b, [_track("V1", "video"), _track("A1", "audio")]),
                  f, indent=2)
    return pa, pb


if __name__ == "__main__":
    if len(sys.argv) != 2:
        print(__doc__)
        sys.exit(2)
    print(make(sys.argv[1]))
