#!/usr/bin/env python3
"""GPU wipe (gccwipe, patched libges) vs the CPU smptealpha bracket (today's
libges), headless, GES level (ges_render --wipe). Compares the canvas frames
entering the render filter (the --tap frames, RGBA, exactly what the
preview shows) of two builds of the same timeline:

    wipe_matrix.py --old OLD_OUT --new NEW_OUT [--prefix-old P] [--prefix-new P]
                   [--backend gpu-nvidia] [--sweep] [--jobs 4] [--only nick,nick]

OLD_OUT / NEW_OUT: GCS_RENDER_EQUIV_OUT dirs of tests/render_equiv/build.sh runs
(ges_render + media/) against the old / new GStreamer prefix (GCS_GST_PREFIX for
--prefix-new; --prefix-old default: the project's gstreamer/install).

Timeline: pic.mp4 [0,4) + bars.mp4 [2.4,6.4) at 25 fps, transition = frames 60..99 (1.6 s).
Taps: 59 (before), 60 (transition position 0), 61 (1 frame), 70 (.25), 80 (.5), 90 (.75),
98 (last-1), 99 (last), 100 (after).

Gates (border 0): rows 0..H-2 must be IDENTICAL (max 0) for every type and both inverts, in the
modes 'app' (auto-transition then vtype, as the app does) and 'explicit' (vtype before add).
The LAST row is excluded: upstream's mask drawing never writes it for 27 of the 64 types, so
smptealpha shows uninitialised heap there (a different line every run); gccwipe defines it (copy
of the neighbour, see src/core/gl/gstglwipe.c). Its difference is reported, not gated.
Border 2000: rows 0..H-2 within 1 level. Dissolve ('crossfade') is part of the matrix.
Prints one JSON line per case and PASS/FAIL.
"""
import argparse
import json
import os
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor

import numpy as np

W, H = 640, 360
FRAMES = [59, 60, 61, 70, 80, 90, 98, 99, 100]
EXPOSED = ["bar-wipe-lr", "bar-wipe-tb", "box-wipe-br", "box-wipe-bl", "four-box-wipe-ci", "barndoor-v",
           "barndoor-h", "box-wipe-rc", "diagonal-tl", "diagonal-tr", "barndoor-dbl", "barndoor-dtl",
           "barnvee-u", "iris-rect", "clock-cw12"]
HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))


def env_for(prefix, out, backend):
    cmd = f'export GCS_GST_PREFIX={prefix!r} GCS_RENDER_EQUIV_OUT={out!r}; . {HERE}/env.sh; ' \
          f'render_equiv_env {backend} && env -0'
    r = subprocess.run(["bash", "-c", cmd], capture_output=True, check=True)
    return dict(kv.split("=", 1) for kv in r.stdout.decode().split("\0") if "=" in kv)


def render(env, out, name, nick, mode, invert, border, b_clip="bars.mp4", canvas=None):
    tap = os.path.join(out, name + ".tap")
    os.makedirs(tap, exist_ok=True)
    m = os.path.join(out, "media")
    args = [os.path.join(out, "ges_render"), "--gl", "1", "--clip", f"file://{m}/pic.mp4", "--clip",
            f"file://{m}/{b_clip}", "--out", os.path.join(out, name + ".mkv"), "--tap", tap, "--tap-frames",
            ",".join(map(str, FRAMES)), "--encoder", "x264enc", "--props", "bitrate=20000;speed-preset=ultrafast",
            "--wipe", nick, "--wipe-mode", mode]
    if invert is not None:
        args += ["--invert", str(invert)]
    if border:
        args += ["--border", str(border)]
    if canvas:
        args += ["--canvas", f"{canvas[0]}x{canvas[1]}", "--size", f"{W}x{H}"]
    p = subprocess.run(args, env=env, capture_output=True, text=True, timeout=300)
    ok = p.returncode == 0 and "RESULT eos" in p.stdout
    return ok, tap


def load(tap, f, size=(W, H)):
    return np.fromfile(os.path.join(tap, f"render_{f}.rgba"), np.uint8).reshape(size[1], size[0], 4).astype(int)


def case(a):
    envo, envn, oo, on, nick, mode, invert, border, tol = a[:9]
    b_clip, canvas = (a[9], a[10]) if len(a) > 9 else ("bars.mp4", None)
    cw, ch = canvas or (W, H)
    # B's own mask line (its last row/column, see the docstring) lands on a few canvas
    # pixels when B is scaled into the canvas: exclude 4 rows/columns then
    skip = 1 if not canvas and b_clip == "bars.mp4" else 4
    name = f"{nick}_{mode}_i{invert}_b{border}" + ("" if b_clip == "bars.mp4" and not canvas else f"_{b_clip}_{cw}x{ch}")
    ok1, t1 = render(envo, oo, name, nick, mode, invert, border, b_clip, canvas)
    ok2, t2 = render(envn, on, name, nick, mode, invert, border, b_clip, canvas)
    res = {"case": name, "old_ok": ok1, "new_ok": ok2}
    if not (ok1 and ok2):
        res["ok"] = False
        return res
    worst, last_row, per = 0, 0, {}
    for f in FRAMES:
        x, y = load(t1, f, (cw, ch)), load(t2, f, (cw, ch))
        d = np.abs(x - y)
        body = int(d[:ch - skip, :cw - (skip if skip > 1 else 0)].max())
        lastr = int(d[ch - skip:].max())
        per[f] = body
        worst = max(worst, body)
        last_row = max(last_row, lastr)
    res.update({"max_rows0_to_H-2": worst, "last_row_max": last_row, "per_frame": per, "ok": worst <= tol})
    return res


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--old", required=True)
    ap.add_argument("--new", required=True)
    ap.add_argument("--prefix-old", default=os.path.join(ROOT, "gstreamer", "install"))
    ap.add_argument("--prefix-new", required=True)
    ap.add_argument("--backend", default="gpu-nvidia")
    ap.add_argument("--sweep", action="store_true", help="all 62 wipe types, not only the 15 exposed")
    ap.add_argument("--only", default="")
    ap.add_argument("--sizes", action="store_true",
                    help="B smaller than the project (320x180), odd (321x181, 4:4:4), odd canvas 641x361")
    ap.add_argument("--jobs", type=int, default=4)
    a = ap.parse_args()
    envo = env_for(a.prefix_old, a.old, a.backend)
    envn = env_for(a.prefix_new, a.new, a.backend)
    nicks = EXPOSED
    if a.sweep:
        lst = subprocess.run([os.path.join(a.old, "ges_render"), "--list-types"], env=envo,
                             capture_output=True, text=True).stdout.split("\n")
        nicks = [l.split()[2] for l in lst if l.startswith("TYPE") and l.split()[2] not in
                 ("none", "crossfade", "fade-in")]
    if a.only:
        nicks = a.only.split(",")
    cases = []
    if a.sizes:
        for n in nicks:
            for b_clip, canvas in (("small.mp4", None), ("odd.mp4", None), ("bars.mp4", (641, 361)),
                                   ("odd.mp4", (641, 361))):
                cases.append((envo, envn, a.old, a.new, n, "app", None, 0, 0, b_clip, canvas))
        nicks = []
    for n in nicks:
        for inv in (None, 0):   # None = GES default (invert TRUE), the app never sets it
            cases.append((envo, envn, a.old, a.new, n, "app", inv, 0, 0))
        if not a.sweep:
            cases.append((envo, envn, a.old, a.new, n, "explicit", None, 0, 0))
            cases.append((envo, envn, a.old, a.new, n, "app", None, 2000, 1))
    if not a.only and not a.sweep and not a.sizes:
        cases.append((envo, envn, a.old, a.new, "crossfade", "app", None, 0, 0))
        cases.append((envo, envn, a.old, a.new, "crossfade", "auto", None, 0, 0))
        cases.append((envo, envn, a.old, a.new, "fade-in", "app", None, 0, 0))
    bad = []
    with ThreadPoolExecutor(a.jobs) as ex:
        for r in ex.map(case, cases):
            print(json.dumps(r), flush=True)
            if not r["ok"]:
                bad.append(r["case"])
    print(f"{len(cases)} cases, worst-case summary above")
    print("PASS" if not bad else "FAIL: " + ", ".join(bad))
    return 0 if not bad else 1


if __name__ == "__main__":
    sys.exit(main())
