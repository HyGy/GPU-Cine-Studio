#!/usr/bin/env python3
"""Fixture projects for test_mcp_audio.py: sound with known measures (made
with numpy, quiet where it may be played).

audioA (25 fps):
    V1  vv [0,4) av.mp4 (picture of a linked pair)
    A1  t1 [2,8) tone.wav from 3 s        c1 [10,20) click97.wav from 2 s
        x1 [22,26) =crossfade 1 s= x2 [25,29)   (tone.wav / tone440.wav)
    A2  p1 [30,32) loud.wav               av [0,4) av.mp4, linked to vv
    A3  p2 [30,32) loud.wav               m1 [34,44) marks.wav from 5 s

audioL (25 fps): `long.wav` / `long.mp4` (10 minutes), clips over 10 minutes on 4 tracks
"""
import json
import os
import subprocess
import sys

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

from read_fixture import _clip, _project, _src, _track  # noqa: E402

RATE = 48000


def sine(sec, db, hz=1000.0, rate=RATE):
    t = np.arange(int(round(sec * rate))) / rate
    return 10 ** (db / 20) * np.sin(2 * np.pi * hz * t)


def wav(path, x, rate=RATE):
    """x: mono (put on both channels) or (n, channels); 16 bit."""
    if os.path.exists(path):
        return
    x = np.column_stack([x, x]) if x.ndim == 1 else x
    pcm = np.clip(np.round(x * 32768), -32768, 32767).astype("<i2")
    subprocess.run(["ffmpeg", "-v", "error", "-y", "-f", "s16le", "-ar", str(rate), "-ac", str(x.shape[1]), "-i", "-", path],
                   input=pcm.tobytes(), check=True)


def clicks(sec, bpm, first, rate=RATE):
    x = np.zeros(int(sec * rate))
    k = np.arange(rate // 50)
    c = 0.3 * np.exp(-k / (rate * 0.005)) * np.sin(2 * np.pi * 1500 * k / rate)
    t = first
    while t < sec - 0.1:
        a = int(round(t * rate))
        x[a:a + len(c)] += c
        t += 60.0 / bpm
    return x


def media(d):
    p = lambda n: os.path.join(d, n)   # noqa: E731
    wav(p("tone.wav"), sine(20, -20))
    wav(p("tone440.wav"), sine(20, -20, 440))
    loud = sine(4, -3)
    wav(p("loud.wav"), loud)
    # clean 2 s, clipped 1 s (right channel only), clean 2 s, silence 1.5 s, clean 1.5 s
    r = np.concatenate([sine(2, -12), sine(1, 8, 300), sine(2, -12), np.zeros(int(1.5 * RATE)), sine(1.5, -12)])
    left = np.concatenate([sine(2, -12), sine(1, -12, 300), sine(2, -12), np.zeros(int(1.5 * RATE)), sine(1.5, -12)])
    wav(p("clipped.wav"), np.column_stack([left, r]))
    # a tone with gaps at 6 - 7 and 11 - 13 s
    m = sine(20, -20)
    m[6 * RATE:7 * RATE] = 0
    m[11 * RATE:13 * RATE] = 0
    wav(p("marks.wav"), m)
    wav(p("click97.wav"), clicks(40, 97, 0.4))
    if not os.path.exists(p("click140.m4a")):
        wav(p("click140.wav"), clicks(40, 140, 0.5, 44100), 44100)
        subprocess.run(["ffmpeg", "-v", "error", "-y", "-i", p("click140.wav"), "-c:a", "aac", "-b:a", "192k", p("click140.m4a")], check=True)
    rng = np.random.default_rng(1)
    wav(p("gone.wav"), np.zeros(RATE))       # the test deletes it once the project is open
    wav(p("noise.wav"), rng.normal(0, 0.05, 30 * RATE))
    # moving levels, to compare with another meter
    env = 0.02 + 0.3 * np.abs(np.sin(np.arange(30 * RATE) / RATE * 0.7)) ** 3
    wav(p("moving.wav"), np.column_stack([env * rng.normal(0, 0.5, 30 * RATE), env * sine(30, -6, 200)]))
    if not os.path.exists(p("av.mp4")):
        subprocess.run(["ffmpeg", "-v", "error", "-y", "-f", "lavfi", "-i", "testsrc=size=320x180:rate=25:duration=6", "-i", p("tone.wav"),
                        "-t", "6", "-c:v", "libx264", "-pix_fmt", "yuv420p", "-c:a", "aac", "-b:a", "192k", p("av.mp4")], check=True)
    if not os.path.exists(p("mute.mp4")):
        subprocess.run(["ffmpeg", "-v", "error", "-y", "-i", p("av.mp4"), "-an", "-c:v", "copy", p("mute.mp4")], check=True)


def long_media(d):
    if os.path.exists(os.path.join(d, "long.mp4")):
        return
    rng = np.random.default_rng(2)
    n = 600 * RATE
    x = (0.02 * rng.normal(0, 1, n) + np.resize(clicks(60, 120, 0.25), n)).astype(np.float32)
    wav(os.path.join(d, "long.wav"), x)
    subprocess.run(["ffmpeg", "-v", "error", "-y", "-f", "lavfi", "-i", "testsrc=size=1280x720:rate=25:duration=600", "-i",
                    os.path.join(d, "long.wav"), "-c:v", "libx264", "-preset", "ultrafast", "-pix_fmt", "yuv420p", "-c:a", "aac",
                    "-b:a", "192k", os.path.join(d, "long.mp4")], check=True)


ITEMS = {n: "item_%d" % i for i, n in enumerate(
    ("tone.wav", "tone440.wav", "loud.wav", "clipped.wav", "marks.wav", "click97.wav", "click140.m4a", "noise.wav", "moving.wav",
     "av.mp4", "mute.mp4", "gone.wav", "long.wav", "long.mp4"), 1)}
LENGTH = {"tone.wav": 20, "tone440.wav": 20, "loud.wav": 4, "clipped.wav": 8, "marks.wav": 20, "click97.wav": 40, "click140.m4a": 40,
          "noise.wav": 30, "moving.wav": 30, "av.mp4": 6, "mute.mp4": 6, "gone.wav": 10, "long.wav": 600, "long.mp4": 600}


def _bin(d, names):
    out = []
    for n in names:
        e = _src(d, ITEMS[n], n, "video" if n.endswith(".mp4") else "audio", n.endswith(".mp4"))
        e["duration"] = "00:%02d:%02d.00" % divmod(LENGTH[n], 60)
        e["audioChannels"] = 0 if n == "mute.mp4" else 2
        out.append(e)
    return out


def make(d):
    d = os.path.abspath(d)
    os.makedirs(d, exist_ok=True)
    media(d)
    C = lambda *a, **k: _clip(d, ITEMS, *a, **k)   # noqa: E731
    tr = dict(hasTransition=True, transitionDuration=1.0, transitionType="crossfade", transitionCutOffset=0.5,
              transitionOriginalBId="x2", transitionOriginalStartB=25.5)
    clips = [
        C("vv", "V1", "av.mp4", 0.0, 4.0, 0.0, "av", "link_1"), C("av", "A2", "av.mp4", 0.0, 4.0, 0.0, "vv", "link_1"),
        C("t1", "A1", "tone.wav", 2.0, 6.0, 3.0), C("c1", "A1", "click97.wav", 10.0, 10.0, 2.0),
        C("x1", "A1", "tone.wav", 22.0, 4.0, 0.0, **tr), C("x2", "A1", "tone440.wav", 25.0, 4.0, 0.0),
        C("p1", "A2", "loud.wav", 30.0, 2.0, 0.0), C("p2", "A3", "loud.wav", 30.0, 2.0, 0.0),
        C("m1", "A3", "marks.wav", 34.0, 10.0, 5.0),
    ]
    tracks = [_track("V1", "video"), _track("A1", "audio"), _track("A2", "audio"), _track("A3", "audio")]
    bins = _bin(d, [n for n in ITEMS if not n.startswith("long")])
    bins += [{"id": "folder_1", "type": "folder", "name": "Empty"},
             {"id": "title_1", "type": "title", "name": "Hello", "titleParams": "{\"text\": \"Hello\"}", "duration": "00:00:05.00"}]
    pa = os.path.join(d, "audioA.gpucs")
    with open(pa, "w") as f:
        json.dump(_project(d, "audioA", "25.00", bins, clips, tracks), f, indent=2)
    return pa, len(clips)


def make_long(d):
    d = os.path.abspath(d)
    os.makedirs(d, exist_ok=True)
    long_media(d)
    clips = []
    for t in range(4):
        for i in range(60):          # 10 s pieces out of order
            clips.append(_clip(d, ITEMS, f"k{t}_{i}", f"A{t + 1}", "long.wav", i * 10.0, 10.0, float((i * 7 + t * 13) % 59) * 10,
                               effects=json.dumps([{"id": f"fx{t}_{i}", "type": "volume", "name": "Volume", "enabled": True,
                                                    "params": {"volume": 0.5}}])))
    p = os.path.join(d, "audioL.gpucs")
    with open(p, "w") as f:
        json.dump(_project(d, "audioL", "25.00", _bin(d, ["long.wav", "long.mp4"]), clips,
                           [_track("V1", "video")] + [_track(f"A{t}", "audio") for t in range(1, 5)]), f, indent=2)
    return p, len(clips)
