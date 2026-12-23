#!/usr/bin/env python3
"""PROTOTYPE measurements: timeline in timeline, flattened vs. nested.
  run.py WORKDIR BIN GROUP [gl|cpu]     (GCS_GST_PREFIX set)"""
import json, os, subprocess, sys
import numpy as np
HERE = os.path.dirname(os.path.abspath(__file__))
WORK, BIN = sys.argv[1], sys.argv[2]
MEDIA = os.path.join(os.path.dirname(WORK.rstrip("/")), "media") if not os.path.isdir(WORK + "/media") else WORK + "/media"
W, H, FPS = 640, 360, 25


def clip(cid, trk, name, start, dur, off=0.0, effects="", trans=0, ttype="dissolve", **kw):
    c = {"clipId": cid, "trackId": trk, "itemPath": "file://" + os.path.join(MEDIA, name) if name else "",
         "startTime": start, "durationSeconds": dur, "sourceOffset": off, "hasTransition": trans > 0,
         "transitionDuration": trans, "transitionType": ttype, "effects": json.dumps(effects) if effects else "",
         "clipKind": "", "titleParams": ""}
    c.update(kw)
    return c


def nest(cid, trk, ref, start, dur, off=0.0, **kw):
    return clip(cid, trk, "", start, dur, off, clipKind="timeline", timelineRef=ref, **kw)


def fx(t, **params):
    return [{"id": "fx_" + t, "type": t, "name": t, "enabled": True, "params": params}]


GRADE = [{"id": "grade", "type": "grade", "enabled": True, "nodes": [
    {"id": "n1", "type": "corrector", "enabled": True, "label": "", "params": {"saturation": 0.3}}]}]
KF = fx("transform", fposx={"kf": [{"t": 0, "v": 0}, {"t": 2, "v": 200}]}, fposy=40, fwidth=320, fheight=180)
TITLE = json.dumps({"text": "Nested title", "font-desc": "Sans Bold 40", "color": 4294967295, "foreground-color": 0})

PIP = fx("transform", fposx=60, fposy=30, fwidth=320, fheight=180)
HOLES2 = [clip("a", "V1", "pic.mp4", 0, 2, trans=1, effects=PIP), clip("b", "V1", "full.mp4", 1, 2, effects=KF, trans=0.8, ttype="clock-cw12"),
          clip("c", "V1", "bars.mp4", 2.2, 1.4, effects=PIP)]

INNER = [
    clip("a", "V1", "pic.mp4", 0, 3, trans=1, ttype="dissolve"), clip("b", "V1", "bars.mp4", 2, 3, trans=1, ttype="clock-cw12"),
    clip("c", "V1", "full.mp4", 4, 3, effects=GRADE),
    clip("k", "V2", "small.mp4", 1, 3, effects=KF),
    clip("t", "V3", "", 4.4, 2, clipKind="title", titleParams=TITLE),
    clip("au", "A1", "tone.mov", 0, 4), clip("av", "A2", "tone2.mov", 2, 4),
]
HOLES = [clip("s", "V2", "small.mp4", 0, 3, effects=KF), clip("t", "V3", "", 0.4, 3, clipKind="title", titleParams=TITLE),
         clip("f", "V1", "pic.mp4", 1, 2, effects=fx("transform", fposx=320, fposy=180, fwidth=320, fheight=180) + fx("fade", **{"in": 0.8, "out": 0.4}))]


def project(name, tls, w=W, h=H, fps=FPS):
    p = os.path.join(WORK, name + ".json")
    json.dump({"projectSettings": {"profile": {"width": w, "height": h, "fps": str(fps)}},
               "timelines": {"items": [{"id": k, "state": {"clips": v}} for k, v in tls.items()]}}, open(p, "w"))
    return p


CPU_ENV = {"GST_PLUGIN_FEATURE_RANK": ",".join(f"{d}:NONE" for d in ("nvh264dec", "nvh264sldec", "nvh265dec", "nvh265sldec", "nvav1dec",
           "vah264dec", "vah265dec", "vaav1dec", "vulkanh264dec", "vulkanh265dec"))}


def run(args, timeout=120, env=None):
    env = dict(env or {}, **(CPU_ENV if "--cpu" in args else {}))
    try:
        r = subprocess.run([BIN] + args, capture_output=True, text=True, timeout=timeout, env=dict(os.environ, **(env or {})))
    except subprocess.TimeoutExpired as e:
        return [f"TIMEOUT after {timeout}s: " + str(e.stdout or b"")[-300:]], ""
    out = [l for l in r.stdout.splitlines() if l.startswith(("RESULT", "LOST", "REFUSED"))]
    bad = [l for l in r.stderr.splitlines() if any(k in l for k in ("nested:", "CRITICAL", "WARNING", "GLib", "error", "ERROR"))]
    if r.returncode:
        out.append(f"EXIT {r.returncode}")
    return out, "\n".join(sorted(set(bad))[:6])


def dump(proj, tl, tag, *opts, what="--dump"):
    d = os.path.join(WORK, tag)
    os.makedirs(d, exist_ok=True)
    out, bad = run(["--project", proj, "--timeline", tl, "--out", d, what, *opts])
    print("  ", tag, " | ".join(out), bad)
    v = np.fromfile(d + "/v.raw", np.uint8)
    v = v[: len(v) // (W * H * 4) * (W * H * 4)].reshape(-1, H, W, 4)
    a = np.fromfile(d + "/a.raw", np.float32).reshape(-1, 2) if os.path.exists(d + "/a.raw") else None
    return v, a


def cmp(name, x, y, detail=True):
    n = min(len(x), len(y))
    d = np.abs(x[:n, ..., :3].astype(np.int16) - y[:n, ..., :3])
    mx = d.reshape(n, -1).max(1) if n else np.array([999])
    mean = d.reshape(n, -1).mean(1) if n else np.array([999])
    bad = np.nonzero(mx > 3)[0]
    print(f"CMP {name}: frames {len(x)}/{len(y)} max {mx.max()} worst-mean {mean.max():.2f} frames>3: {len(bad)}"
          + (f" {bad[:3]}..{bad[-3:]}" if len(bad) else ""))


def cmpa(name, x, y):
    n = min(len(x), len(y))
    if not n:
        return print("CMPA", name, "NO DATA")
    # best shift within 4 samples (each resampler start may round differently)
    n -= 4
    sh = min(range(5), key=lambda k: np.abs(x[k:n + k] - y[:n]).max() if len(x) >= n + k else 9)
    x = x[sh:]; n = min(len(x), n); name += f" (shift {sh})"
    print(f"CMPA {name}: samples {len(x)}/{len(y)} max diff {np.abs(x[:n]-y[:n]).max():.5f} peak {np.abs(y[:n]).max():.3f}")


def g_picture(m):
    """nested alone == the inner timeline on its own; flat likewise"""
    p = project("pic", {"in": INNER, "out": [nest("n", "V1", "in", 0, 7), nest("na", "A1", "in", 0, 7)]})
    ref, ra = dump(p, "in", "ref", *m)
    for t, o in (("nested", []), ("flat", ["--flat"])):
        v, a = dump(p, "out", t, *o, *m)
        cmp(t + " vs inner alone", v, ref); cmpa(t, a, ra)


def g_trim(m):
    p = project("trim", {"in": INNER, "out": [nest("n", "V1", "in", 1, 3, 2.48), nest("na", "A1", "in", 1, 3, 2.48), clip("z", "V1", "bars.mp4", 0, 1)]})
    ref, ra = dump(p, "in", "ref", *m)
    for t, o in (("nested", []), ("flat", ["--flat"])):
        v, a = dump(p, "out", t + "-trim", *o, *m)
        cmp(t + " trimmed (in the middle of transitions)", v[25:100], ref[62:137])
        cmpa(t + " trimmed", a[48000:4 * 48000], ra[int(2.48 * 48000):int(5.48 * 48000)])


def g_holes2(m):
    g_holes(m, HOLES2)


def g_holes(m, HOLES=HOLES):
    """What lies under the inner timeline's empty / half transparent areas shows through"""
    under = clip("u", "V1", "bars.mp4", 0, 3.4)
    flat = [under] + [dict(c, trackId="V" + str(int(c["trackId"][1:]) + 1)) for c in HOLES]
    p = project("holes", {"in": HOLES, "out": [under, nest("n", "V2", "in", 0, 3.4)], "same": flat})
    ref, _ = dump(p, "same", "ref-holes", *m)
    for t, o in (("nested", []), ("flat", ["--flat"]), ("nested-premul", ["--premul"]), ("nested-opaque", ["--opaque"])):
        v, _ = dump(p, "out", t + "-holes", *o, *m)
        cmp(t, v, ref)


def g_whole(m):
    """An effect, a transform and an outer dissolve of the nested clip as a whole, against the
    rendered inner timeline used as an ordinary clip"""
    p0 = project("whole0", {"in": INNER})
    ref, _ = dump(p0, "in", "ref", *m)
    ref.tofile(WORK + "/in.rgba")
    subprocess.run(["ffmpeg", "-v", "error", "-y", "-f", "rawvideo", "-pix_fmt", "rgba", "-s", f"{W}x{H}", "-r", str(FPS), "-i", WORK + "/in.rgba",
                    "-c:v", "qtrle", "-pix_fmt", "argb", WORK + "/inner.mov"], check=True)
    for name, e in (("grade", GRADE), ("transform", KF), ("fade", fx("fade", **{"in": 1.0, "out": 1.0}))):
        kw = dict(effects=json.dumps(e))
        p = project("whole-" + name, {"in": INNER, "out": [nest("n", "V1", "in", 0, 7, **kw)],
                                      "same": [clip("n", "V1", "", 0, 7, itemPath="file://" + WORK + "/inner.mov", **kw)]})
        r, _ = dump(p, "same", "ref-w" + name, *m)
        v, _ = dump(p, "out", "nested-w" + name, *m)
        cmp("nested, whole-clip " + name, v, r)
    kw = dict(trans=1, ttype="dissolve")
    tail = clip("z", "V1", "bars.mp4", 6, 3)
    p = project("whole-dis", {"in": INNER, "out": [nest("n", "V1", "in", 0, 7, **kw), tail],
                              "same": [clip("n", "V1", "", 0, 7, itemPath="file://" + WORK + "/inner.mov", **kw), tail]})
    r, _ = dump(p, "same", "ref-wdis", *m)
    v, _ = dump(p, "out", "nested-wdis", *m)
    cmp("nested, dissolve to the next clip", v, r)
    f, _ = dump(p, "out", "flat-wdis", "--flat", *m)
    cmp("flat, dissolve to the next clip", f, r)


def g_match(m):
    """Preview played == render graph == seeking in pause; two levels deep"""
    p = project("match", {"in": INNER, "mid": [nest("n", "V1", "in", 0.48, 5, 1), nest("na", "A1", "in", 0.48, 5, 1)],
                          "out": [nest("m", "V1", "mid", 0, 5.48), nest("ma", "A1", "mid", 0, 5.48)]})
    v, a = dump(p, "out", "deep", *m)
    f, fa = dump(p, "out", "deep-flat", "--flat", *m)
    cmp("two levels: nested vs flat", v, f); cmpa("two levels", a, fa)
    r, _ = dump(p, "out", "deep-render", *m, what="--render")
    cmp("render == preview", r, v)
    fr = [3, 20, 30, 45, 61, 62, 77, 90, 101, 118, 130, 40, 12]
    for t, o in (("nested", []), ("flat", ["--flat"])):
        out, bad = run(["--project", p, "--timeline", "out", "--out", WORK + "/deep", "--frames", ",".join(map(str, fr)), *o, *m])
        s = np.fromfile(WORK + "/deep/seek.raw", np.uint8).reshape(-1, H, W, 4)
        cmp(t + ": seek in pause == played", s, v[fr])
        for q, k in enumerate(fr):
            d = np.abs(v[..., :3].astype(np.int16) - s[q, ..., :3]).reshape(len(v), -1).mean(1)
            if d[k] > 0:
                print("    frame", k, "shows", int(d.argmin()), "diff", round(float(d[k]), 2), "best", round(float(d.min()), 2))


def g_edit(m):
    p = project("edit", {"in": INNER, "in2": [c for c in INNER if c["clipId"] != "k"], "out": [nest("n", "V1", "in", 0, 7), nest("na", "A1", "in", 0, 7)],
                         "out2": [nest("n", "V1", "in2", 0, 7)]})
    v, _ = dump(p, "out", "nested", *m)
    v2, _ = dump(p, "out2", "edited", *m)
    for how in ("replace", "inner", "inner+outer"):
        out, bad = run(["--project", p, "--timeline", "out", "--out", WORK + "/edited", "--edit", "n:k:40:" + how, *m])
        print("  ", how, " | ".join(out), bad)
        e = np.fromfile(WORK + "/edited/edit.raw", np.uint8).reshape(-1, H, W, 4)
        cmp("before", e[:1], v[40:41])
        print("   live alpha changes the picture:", int(np.abs(e[1].astype(int) - e[0]).max()))
        if len(e) > 2:
            cmp(how + ": clip removed == built that way", e[2:3], v2[40:41])


def g_life(m):
    p = project("life", {"in": INNER, "out": [nest("n", "V1", "in", 0, 7), nest("na", "A1", "in", 0, 7)]})
    for t, o in (("nested", []), ("flat", ["--flat"])):
        out, bad = run(["--project", p, "--timeline", "out", "--cycles", "28", *o, *m], 150)
        print("  ", t, out, bad)


def g_many(m):
    """One 40-clip inner timeline used 1 / 10 / 30 times in the outer one"""
    inner = [clip(f"c{i}", "V1", ("pic.mp4", "bars.mp4", "full.mp4")[i % 3], i * 1.5, 1.5) for i in range(40)]
    inner += [clip(f"a{i}", "A1", "tone.mov", i * 3, 3) for i in range(20)]
    for n in (1, 10, 30):
        L = 60.0 / n
        out = [nest(f"n{i}", "V1", "in", i * 2.0 if n > 1 else 0, 2.0 if n > 1 else 60, (i * 2.0) % 58) for i in range(n)]
        out += [dict(c, clipId="a" + c["clipId"], trackId="A1") for c in out]
        p = project(f"many{n}", {"in": inner, "out": out})
        for t, o in (("nested", []), ("flat", ["--flat"])):
            a, _ = run(["--project", p, "--timeline", "out", "--seeks", "30", *o, *m])
            b, bad = run(["--project", p, "--timeline", "out", "--play", "5", *o, *m])
            c, _ = run(["--project", p, "--timeline", "out", "--speed", *o, *m])
            print(n, t, "|", " | ".join(a + b + c), bad)


def g_perf(m, only=None):
    """4K: ten 2 s cuts with a dissolve at every second one, a graded clip, a title; queue length of the inner source"""
    import threading, time
    big = "big.mp4"
    inner, t = [], 0.0
    for i in range(10):
        tr = 0.4 if i % 2 == 0 else 0
        inner.append(clip(f"c{i}", "V1", big, t, 2.0, off=(i * 7) % 17, trans=tr, effects=GRADE if i % 3 == 0 else ""))
        t += 2.0 - tr
    inner.append(clip("t", "V2", "", 1, 6, clipKind="title", titleParams=TITLE))
    p = project("perf", {"in": inner, "out": [nest("n", "V1", "in", 0, t)],
                         "out2": [nest("n", "V1", "in", 0, t / 2), nest("n2", "V1", "in", t / 2, t / 2, t / 2)]}, 3840, 2160, 25)
    cases = {"alone": ["--timeline", "in"], "flat": ["--timeline", "out", "--flat"], "nested120": ["--timeline", "out"], "nested480": ["--timeline", "out", "--queue-ms", "480"], "nested1000": ["--timeline", "out", "--queue-ms", "1000"],
             "nested200": ["--timeline", "out", "--queue-ms", "200"], "nested80": ["--timeline", "out", "--queue-ms", "80"],
             "two200": ["--timeline", "out2", "--queue-ms", "200"], "twoflat": ["--timeline", "out2", "--flat"], "two480": ["--timeline", "out2", "--queue-ms", "480"], "gessrc200": ["--timeline", "out", "--gessrc", "--queue-ms", "200"]}
    for name, a in cases.items():
        if only and name not in only:
            continue
        vram, stop = [0], threading.Event()
        def watch():
            while not stop.is_set():
                q = subprocess.run(["nvidia-smi", "--query-compute-apps=pid,name,used_memory", "--format=csv,noheader,nounits"], capture_output=True, text=True,
                                   env={"PATH": "/usr/bin"}).stdout
                g_ = subprocess.run(["nvidia-smi"], capture_output=True, text=True, env={"PATH": "/usr/bin"}).stdout
                for l in (q + g_).splitlines():
                    if "nested_proto" in l:
                        n = [int(x.replace("MiB", "")) for x in l.replace(",", " ").split() if x.endswith("MiB")]
                        vram[0] = max([vram[0]] + n)
                time.sleep(0.7)
        th = threading.Thread(target=watch); th.start()
        o1, _ = run(["--project", p, *a, "--speed", *m])
        o2, _ = run(["--project", p, *a, "--seeks", "40", *m])
        o3, bad = run(["--project", p, *a, "--play", "8", *m])
        stop.set(); th.join()
        print(name, "|", " | ".join(o1 + o2 + o3), "| VRAM peak MB", vram[0], bad)


g = globals()
print("==", *sys.argv[3:])
os.makedirs(WORK, exist_ok=True)
kw = {"only": sys.argv[5].split(",")} if len(sys.argv) > 5 else {}
g["g_" + sys.argv[3]](["--cpu"] if "cpu" in sys.argv[4:] else [], **kw)
