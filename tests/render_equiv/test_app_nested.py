#!/usr/bin/env python3
"""A timeline as a clip of another timeline (src/core/NestedSource.*), in the
running app. QML cannot place such clips yet, so the clip lists go straight to
TimelineEngine.setClips() and RenderEngine.startRender().

NESTED_PART:
  match   the nested clip gives exactly the pictures and sound of the inner
          timeline alone, in the preview and in the render: plain, trimmed, two
          levels deep, over another clip (holes let it through), muted inner track
  mix     clips and timelines in any order on one track, with a dissolve at every
          kind of join and a wipe between two timelines, linked sound included:
          the same as with the inner timelines rendered to files first
  live    the window (qml6glsink) plays it; Preview Scale; scrubbing; the nested
          clip replaced while paused and while playing; opening and closing
  replace NESTED_SECONDS (60) of replacing a plain clip list, a jump right after
          each: no jump may be lost
"""
import glob
import json
import os
import shutil
import subprocess
import sys
import time

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import nested_fixture as F  # noqa: E402
from gcs_api import settle  # noqa: E402

R, E, P, S, FPS, LEN = F.R, F.E, F.P, F.S, F.FPS, F.LEN
check = R.check
FRAMES = (0, 10, 30, 49, 52, 60, 74, 90, 99, 101, 112, 120, 140, 160, 174)


def nested(inner, start=0.0, dur=LEN / FPS, off=0.0, v="V1", a="A1", cid="n", **kw):
    """Picture and sound rows of one nested clip."""
    base = {"clipKind": "timeline", "nestedClips": inner, "startTime": start, "durationSeconds": dur,
            "sourceOffset": off, "itemPath": "", "effects": "", "hasTransition": False}
    base.update(kw)
    rows = []
    if v:
        rows.append(dict(base, clipId=cid + "v", trackId=v, hasVideo=True, hasAudio=False))
    if a:
        rows.append(dict(base, clipId=cid + "a", trackId=a, hasVideo=False, hasAudio=True))
    return rows


def up(clips, n=1):
    """The same clips n video tracks higher."""
    return [dict(c, trackId="V%d" % (int(c["trackId"][1:]) + n)) if c["trackId"][0] == "V" else c for c in clips]


def commits(api):
    s = api.eval(f"{E}.commitStats()")
    return json.loads(s) if isinstance(s, str) else s


def put(api, clips):
    api.exec(f"{E}.setClips({json.dumps(clips)}); return true;")
    settle(f"{E}.previewSettled()", 20)


def preview(api, frames, tag):
    """Canvas frames of the paused preview. The seek goes to the start of the
    frame (whole ms at 25 fps), so animated values are those of the export."""
    out = {}
    for n in frames:
        g = os.path.join(R.WORK, f"p_{tag}_{n}.rgba")
        seek_ms(api, n)
        settle(f"{E}.previewSettled()", 10)
        info = json.loads(api.eval(f"{E}.grabCanvasFrame({json.dumps(g)})"))
        assert info["pts"] * FPS // 10**9 == n, (n, info)
        out[n] = np.fromfile(g, np.uint8)
        os.remove(g)
    return out


def render(api, clips, seconds, tag):
    """(canvas frames by number, sound) of an export of the clip list."""
    f = os.path.join(R.WORK, tag + ".mkv")
    shutil.rmtree(R.TAP, ignore_errors=True)
    pos = R.log_pos()
    st = {"format": "MKV", "codec": "H.264", "resolution": f"{R.W}x{R.H}", "framerate": "25 fps", "bitrate": 50,
          "gpuEncoder": "cpu", "quality": "", "projectDir": R.WORK}
    jid = api.exec(f"""var te = {E}; var s = {json.dumps(st)};
        s.canvasWidth = te.canvasWidth; s.canvasHeight = te.canvasHeight; s.glTimeline = te.glMode;
        return Backend.renderEngine.startRender({json.dumps(f)}, {json.dumps(clips)}, {seconds}, s);""")
    R.wait_until(lambda: R.jobs_idle(api) is True, 120, "render " + tag)
    res = R.job_result(R.log_tail_since(pos), jid)
    check(f"{tag}: render ends well", res == "eos", {"result": res})
    frames = {int(p.split("_")[-1][:-5]): np.fromfile(p, np.uint8) for p in glob.glob(R.TAP + "/*.rgba")}
    return frames, F.sound(f)


def same(tag, a, b, frames=None, shift=0, limit=0, cpu_rim=False):
    """Frames of a against frames of b (b[n - shift])."""
    bad, worst, rim = [], 0, 0.0
    ns = sorted(frames if frames is not None else a)
    for n in ns:
        m = n - shift
        if n not in a or m not in b or a[n].size != b[m].size:
            bad.append([n, "missing"])
            continue
        diff = np.abs(a[n].astype(np.int16) - b[m]).reshape(-1, 4).max(1)
        d, share = int(diff.max()), float((diff > 8).mean())
        worst, rim = max(worst, d), max(rim, share)
        # cpu_rim: the plain CPU timeline mixes in NV12 (colour bleeds one pixel
        # at a layer's edge, up to 8 under titles and wipes), a nested one in RGBA:
        # the brightness is the same but for the edges
        luma = np.abs((a[n].astype(np.float32) - b[m]).reshape(-1, 4)[:, :3] @ np.float32([.2126, .7152, .0722]))
        if d > limit and not (cpu_rim and (d <= 8 or (share < 0.04 and float((luma > 8).mean()) < 0.004 and float(luma.mean()) < 1.0))):
            bad.append([n, d])
            if len(bad) == 1:           # to look at: one, the other, the difference
                from PIL import Image
                x, y = (v.reshape(-1, R.W, 4)[..., :3] for v in (a[n], b[m]))
                Image.fromarray(np.vstack([x, y, np.minimum(np.abs(x.astype(int) - y) * 4, 255).astype(np.uint8)])).save(
                    os.path.join(R.WORK, f"differs_{tag.replace(' ', '_').replace(':', '')}_{n}.png"))
    check(tag, not bad and len(ns) > 0, {"frames": len(ns), "max": worst, "share_over_8": round(rim, 5), "bad": bad[:8]})


def same_sound(tag, a, b, limit=2e-3):
    """Up to 5 ms of offset between them is allowed for, and reported."""
    n = min(len(a), len(b)) - 960
    best = min(((float(np.abs(a[240:n] - b[240 + s:n + s]).max()), s) for s in range(-240, 241)), key=lambda x: x[0])
    rms = float((a ** 2).mean() ** .5)
    check(tag, best[0] <= limit and rms > 1e-3 and abs(len(a) - len(b)) <= 1024,
          {"max": best[0], "offset": best[1], "rms": rms, "samples": [len(a), len(b)]})


def part_match(api, inner):
    cpu = not api.eval(f"{E}.glMode")
    end = LEN / FPS
    put(api, inner)
    p_flat = preview(api, FRAMES, "flat")
    r_flat, s_flat = render(api, inner, end, "flat")
    same("inner alone: render == preview", p_flat, r_flat)

    nest = nested(inner)
    put(api, nest)
    p_nest = preview(api, FRAMES, "nest")
    r_nest, s_nest = render(api, nest, end, "nest")
    same("nested preview == inner alone", p_nest, p_flat, cpu_rim=cpu)
    same("nested render == nested preview", p_nest, r_nest)
    same("nested render == inner render, every frame", r_flat, r_nest, cpu_rim=cpu)
    same_sound("nested sound == inner sound (volume and pan inside)", s_flat, s_nest)

    trim = nested(inner, start=1.0, dur=4.0, off=0.6)
    put(api, trim)
    p_trim = preview(api, (25, 40, 77, 100, 124), "trim")
    same("trimmed and moved", p_trim, r_flat, shift=10, cpu_rim=cpu)
    r_trim, _ = render(api, trim, 5.0, "trim")
    same("trimmed: render == preview", p_trim, r_trim)

    # in at 2.4 s, the middle of the inner dissolve; out at 4.4 s, inside the inner wipe
    edge = nested(inner, start=1.0, dur=2.0, off=2.4)
    put(api, edge)
    p_edge = preview(api, (25, 26, 32, 40, 50, 64, 70, 74), "edge")
    same("cut inside inner transitions", p_edge, r_flat, shift=-35, cpu_rim=cpu)
    r_edge, s_edge = render(api, edge, 3.0, "edge")
    same("cut inside inner transitions: render", {n: r_edge[n] for n in range(25, 75)}, r_flat, shift=-35, cpu_rim=cpu)
    same_sound("cut inside inner transitions: sound", s_edge[25 * 1920:75 * 1920], s_flat[60 * 1920:110 * 1920])

    two = nested(nested(inner, cid="m"))
    put(api, two)
    p_two = preview(api, (0, 49, 74, 112, 140, 174), "two")
    same("two levels deep", p_two, p_flat, limit=1, cpu_rim=cpu)

    under = {"clipId": "bg", "trackId": "V1", "itemPath": inner[1]["itemPath"], "startTime": 0, "durationSeconds": 4,
             "sourceOffset": 0, "hasVideo": True, "hasAudio": False, "effects": ""}
    holed = [c for c in inner if c["clipId"] not in ("a", "b") and c["trackId"][0] == "V"]
    put(api, [under] + up(holed))
    p_ref = preview(api, (5, 40, 80), "holes_flat")
    put(api, [under] + nested(holed, v="V2", a=None))
    same("holes let the clip below through", preview(api, (5, 40, 80), "holes"), p_ref, limit=2, cpu_rim=cpu)

    quiet = [c for c in inner if c["trackId"] != "A1"]
    _, s_a = render(api, quiet, end, "mute_flat")
    _, s_b = render(api, nested(quiet), end, "mute_nest")
    same_sound("a muted inner track stays silent", s_a, s_b)


def record_play(api, seconds, tag):
    """Plays from 0 and records what reaches the (null) sink."""
    raw = os.path.join(R.WORK, tag + ".f32")
    with open(raw, "wb") as f:
        rec = subprocess.Popen(["parec", "-d", os.environ.get("PULSE_SINK", "gcs_null") + ".monitor", "--raw",
                                "--format=float32le", "--rate=48000", "--channels=2"], stdout=f)
        time.sleep(0.5)
        n = play(api, seconds)
        rec.terminate()
        rec.wait()
    return n, np.fromfile(raw, np.float32)[: os.path.getsize(raw) // 8 * 2].reshape(-1, 2)


def loudness(x, freqs, win=2400):
    """Level of each tone in 50 ms windows, from the first sound on."""
    on = np.flatnonzero(np.abs(x).max(1) > 1e-3)
    x = x[on[0]:, 0] if len(on) else x[:0, 0]
    k = len(x) // win
    x = x[:k * win].reshape(k, win)
    t = np.arange(win) / 48000
    return np.stack([np.abs(x @ np.exp(-2j * np.pi * f * t)) * 2 / win for f in freqs], 1)


def part_mix(api, inner):
    cpu = not api.eval(f"{E}.glMode")
    def media(cid, trk, name, start, dur, off=0.0, vid=True, join="", **kw):
        d = {"clipId": cid, "trackId": trk, "itemPath": "file://" + os.path.join(R.MEDIA, name), "startTime": start,
             "durationSeconds": dur, "sourceOffset": off, "hasVideo": vid, "hasAudio": not vid, "effects": "",
             "hasTransition": bool(join), "transitionDuration": 0.8, "transitionType": join}
        d.update(kw)
        return d

    tone = {f: F.tone(f"tone{f}.mov", f) for f in (440, 1000, 600, 1500, 2400)}

    def snd(cid, f, start, dur, off=0.0, join=""):
        return media(cid, "A1", "", start, dur, off, False, join, itemPath="file://" + tone[f])
    full = [c for c in inner if c["clipId"] != "t"]
    second = [media("x", "V1", "bars.mp4", 0, 2.0, effects=json.dumps(F.GRADE)), media("y", "V1", "pic.mp4", 2.0, 2.0, 1.0),
              snd("z", 1500, 0, 4.0)]
    # (the plain CPU timeline shows a layer over full-range footage too pale)
    third = [media("x", "V1", "pic.mp4" if cpu else "full.mp4", 0, 4.0), media("y", "V2", "small.mp4", 0.6, 3.0, effects=json.dumps(F.PIP)),
             snd("z", 2400, 0, 4.0)]

    files = {}
    for name, clips, secs in (("one", full, 7.0), ("two", second, 4.0), ("three", third, 4.0)):
        frames, sound = render(api, clips, secs, "pre_" + name)
        frames = {n: frames[n] for n in frames if n < round(secs * FPS)}
        check(f"{name}: every frame there and opaque", len(frames) == round(secs * FPS)
              and all(int(frames[n][3::4].min()) == 255 for n in frames), {"frames": len(frames)})
        sound.tofile(os.path.join(R.WORK, "s.f32"))
        with open(os.path.join(R.WORK, "v.rgba"), "wb") as f:
            for n in sorted(frames):
                frames[n].tofile(f)
        files[name] = os.path.join(R.WORK, name + ".mov"), os.path.join(R.WORK, name + ".wav")
        subprocess.run(["ffmpeg", "-v", "error", "-y", "-f", "rawvideo", "-pix_fmt", "rgba", "-s", f"{R.W}x{R.H}", "-r", str(FPS),
                        "-i", os.path.join(R.WORK, "v.rgba"), "-c:v", "png", "-pix_fmt", "rgb24", files[name][0]], check=True)
        subprocess.run(["ffmpeg", "-v", "error", "-y", "-f", "f32le", "-ar", "48000", "-ac", "2", "-i", os.path.join(R.WORK, "s.f32"),
                        "-c:a", "pcm_f32le", files[name][1]], check=True)

    # clip > timeline > clip > clip > timeline > timeline > timeline
    order = [("clip", "pic.mp4", 440, 2.4, 0.0, "dissolve"), ("tl", "one", full, 3.2, 0.4, "dissolve"),
             ("clip", "bars.mp4", 600, 2.4, 0.0, "dissolve"), ("clip", "full.mp4", 1000, 2.4, 0.4, "dissolve"),
             ("tl", "two", second, 3.2, 0.2, "clock-cw12"), ("tl", "three", third, 3.2, 0.4, "dissolve"),
             ("tl", "two", second, 3.2, 0.0, "")]
    lists, joins = {"files": [], "nested": []}, []
    t = 0.0
    for i, (kind, name, what, dur, off, join) in enumerate(order):
        aj = "dissolve" if join else ""
        for k, out in lists.items():
            if kind == "clip":
                out += [media(f"v{i}", "V1", name, t, dur, off, join=join), snd(f"a{i}", what, t, dur, off, aj)]
            elif k == "files":
                p, w = ("file://" + x for x in files[name])
                out += [media(f"v{i}", "V1", "", t, dur, off, join=join, itemPath=p),
                        media(f"a{i}", "A1", "", t, dur, off, False, aj, itemPath=w)]
            else:
                v, a = nested(what, t, dur, off, cid=f"n{i}", hasTransition=bool(join), transitionDuration=0.8)
                out += [dict(v, transitionType=join), dict(a, transitionType=aj)]
        t = round(t + dur - 0.8, 3)
        joins.append(round((t + 0.4) * FPS))
    end = t + 0.8
    # the middle of each transition, its first and last frame, and between them
    want = sorted({n + d for n in joins[:-1] for d in (-10, -4, 0, 5, 9, 14)} | {3, round(end * FPS) - 3})

    got = {}
    for k in ("files", "nested"):
        put(api, lists[k])
        got[k] = preview(api, want, "mix_" + k), render(api, lists[k], end, "mix_" + k)
        n, rec = record_play(api, end + 0.3, "rec_" + k)
        got[k] += (n, rec)
    (p_f, (r_f, s_f), n_f, rec_f), (p_n, (r_n, s_n), n_n, rec_n) = got["files"], got["nested"]
    check("transitions move", all((r_n[j - 6] != r_n[j + 6]).any() for j in joins[:-1]), {"joins": joins[:-1]})
    if os.environ.get("NESTED_KEEP"):
        for n in (50, 110, 250, 310):
            r_f[n].tofile(os.path.join(R.WORK, f"keep_f{n}.rgba"))
            r_n[n].tofile(os.path.join(R.WORK, f"keep_n{n}.rgba"))
    same("mixed track, preview: nested == files", p_n, p_f, limit=1, cpu_rim=cpu)
    same("mixed track: render == preview", p_n, r_n)
    same("mixed track, render: nested == files, every frame", r_n, r_f, limit=1, cpu_rim=cpu)
    same_sound("mixed track, sound with its crossfades: nested == files", s_f, s_n, 3e-3)
    for j, name in zip(joins[:-1], ("clip>tl", "tl>clip", "clip>clip", "clip>tl", "tl>tl wipe", "tl>tl")):
        a, b = (j - 10) * 1920, (j + 10) * 1920
        same_sound(f"crossfade {name}", s_f[a:b], s_n[a:b])
    check("plays across all joins", n_n >= 0.9 * n_f, {"files": n_f, "nested": n_n, "timeline": round(end * FPS)})
    freqs = (440, 600, 1000, 1500, 2400)
    lf, ln, lr = loudness(rec_f, freqs), loudness(rec_n, freqs), loudness(s_n, freqs)
    k = min(len(lf), len(ln), len(lr), int(end * 20) - 2)
    d = {"files": float(np.abs(lf[:k] - lr[:k]).max()), "nested": float(np.abs(ln[:k] - lr[:k]).max()), "peak": float(lr.max()), "windows": [len(lf), len(ln), len(lr)]}
    check("played sound follows the render's, crossfades included", k > end * 17 and d["nested"] < max(0.02, 1.5 * d["files"]), d)


def rss(pid):
    with open(f"/proc/{pid}/smaps_rollup") as f:
        return next(int(x.split()[1]) // 1024 for x in f if x.startswith("Pss:"))


def median(v):
    return sorted(v)[len(v) // 2] if v else None


def seek_ms(api, n):
    """One paused seek, until the frame of slot n is there."""
    t = time.time()
    api.exec(f"{E}.seek({n * 1000 // FPS}); return true;")
    api.wait_for(f"Math.floor({E}.lastCanvasPtsNs() * {FPS} / 1e9) === {n}", 30)
    return (time.time() - t) * 1000


def play(api, seconds):
    api.exec(f"{E}.seek(0); return true;")
    settle(f"{E}.previewSettled()", 10)
    api.exec(f"{E}.setFrameWatch(true); {E}.play(); return true;")
    time.sleep(seconds)
    log = api.eval(f"{E}.frameWatchLog()")
    api.exec(f"{E}.pause(); {E}.setFrameWatch(false); return true;")
    settle(f"{E}.previewSettled()", 10)
    return len(log or [])


def part_live(api, inner):
    cpu = not api.eval(f"{E}.glMode")
    pid = api.call("ping")["pid"]
    put(api, inner)
    f_flat = play(api, 3)
    put(api, nested(inner))
    f_nest = play(api, 3)
    check("plays as many frames as the inner timeline alone", f_nest >= 0.9 * f_flat, {"flat": f_flat, "nested": f_nest})

    full = preview(api, (30, 90), "full")
    for d in (2, 4, 1):                 # (the CPU timeline keeps its canvas size, plain or nested)
        api.exec(f"{E}.setPreviewScale({d}); return true;")
        settle(f"{E}.previewSettled()", 20)
        api.exec(f"{E}.seek(3600); return true;")
        settle(f"{E}.previewSettled()", 20)
        f = os.path.join(R.WORK, "scale.rgba")
        info = json.loads(api.eval(f"{E}.grabCanvasFrame({json.dumps(f)})"))
        e = 1 if cpu else d
        img, w, h = np.fromfile(f, np.uint8), info.get("width", R.W // e), info.get("height", R.H // e)
        big = full[90].reshape(R.H, R.W, 4)[:h * e, :w * e].reshape(h, e, w, e, 4).mean((1, 3))
        diff = float(np.abs(img.reshape(h, w, 4) - big).mean())
        check(f"Preview Scale 1/{d}", (w, h) == (R.W // e, R.H // e) and diff < (6 if e > 1 else 1e-9),
              {"size": [w, h], "mean_diff": diff})

    t = []
    for n in (10, 100, 30, 160, 60, 5, 120, 90):
        t.append(seek_ms(api, n))
    api.exec("return true;")
    for i in range(60):                 # scrubbing: many seeks, only the last one counts
        api.exec(f"{E}.seek({(i * 97) % 6900}, true); return true;")
        time.sleep(0.02)
    settle(f"{E}.previewSettled()", 20)
    same("exact again after scrubbing", preview(api, (30, 90), "scrub"), full)
    check("paused seeks", max(t) < 5000, {"ms": [round(x) for x in t]})

    # another inner timeline in the same clip
    other = [dict(c, effects="") if c["clipId"] == "c" else c for c in inner if c["trackId"] != "V2"]
    put(api, other)
    want = preview(api, (60, 140), "other")
    p0 = R.log_pos()
    for how in ("paused", "playing"):
        put(api, nested(inner))
        if how == "playing":
            api.exec(f"{E}.seek(0); {E}.play(); return true;")
            time.sleep(0.7)
        t0 = time.time()
        if how == "playing":            # the engine holds a list back until the playback stops
            api.exec(f"{E}.setClips({json.dumps(nested(other))}); return true;")
            time.sleep(0.2)
            api.exec(f"{E}.pause(); return true;")
            settle(f"{E}.previewSettled()", 20)
        else:
            put(api, nested(other))
        ms = (time.time() - t0) * 1000
        api.exec(f"{E}.pause(); return true;")
        settle(f"{E}.previewSettled()", 20)
        same(f"replaced while {how}", preview(api, (60, 140), "repl"), want, cpu_rim=cpu)
        print(json.dumps({"replace_ms": round(ms), "how": how}), flush=True)

    log = R.log_tail_since(p0)
    bad = [x for x in log.splitlines() if "timed out!" in x or "eek failed" in x]
    check("no seek refused or hung", not bad, {"log": bad[:3]})

    mem = []
    for i in range(int(os.environ.get("NESTED_CYCLES", "6"))):
        put(api, [])
        put(api, nested(inner))
        seek_ms(api, 20 + 7 * (i % 20))
        mem.append([rss(pid), R.vram(pid)])
    put(api, [])
    t_end = time.time() + 5
    while time.time() < t_end:
        st = api.eval(f"{E}.retainStats()")
        if not (st or {}).get("count", 0):
            break
        time.sleep(0.1)
    alive = api.eval(f"{E}.nestedStats()")
    check("nothing left after closing", alive["alive"] == 0, dict(alive, mem_mb=[mem[0], mem[-1]], retain=st))


def part_replace(api, inner):
    tone = [F.tone(f"tone{f}.mov", f) for f in (440, 1000)]
    lists = []
    for k in range(2):
        rows, t = [], 0.0
        for i, name in enumerate(("pic.mp4", "bars.mp4", "full.mp4", "bars.mp4", "pic.mp4", "full.mp4", "bars.mp4")):
            c = {"startTime": t, "durationSeconds": 2.4 + 0.4 * (k == i % 2), "sourceOffset": 0.0, "effects": "",
                 "hasTransition": i < 6, "transitionDuration": 0.8, "transitionType": "dissolve"}
            rows.append(dict(c, clipId=f"v{k}{i}", trackId="V1", itemPath="file://" + os.path.join(R.MEDIA, name),
                             hasVideo=True, hasAudio=False))
            rows.append(dict(c, clipId=f"a{k}{i}", trackId="A1", itemPath="file://" + tone[i % 2],
                             hasVideo=False, hasAudio=True))
            t = round(t + c["durationSeconds"] - 0.8, 3)
        lists.append(rows)
    p0, before = R.log_pos(), commits(api)
    ms, lost, i, end = [], [], 0, time.time() + float(os.environ.get("NESTED_SECONDS", "60"))
    while time.time() < end:
        api.exec(f"{E}.setClips({json.dumps(lists[i % 2])}); return true;")
        if i % 3:                       # at once, or when the new list is there
            settle(f"{E}.previewSettled()", 20)
        for n in (3, 60 + i % 80):
            t = time.time()
            api.exec(f"{E}.seek({n * 1000 // FPS}); return true;")
            try:
                api.wait_for(f"Math.floor({E}.lastCanvasPtsNs() * {FPS} / 1e9) === {n}", 8)
                ms.append((time.time() - t) * 1000)
            except Exception:
                lost.append([i, n])
        i += 1
    bad = [x for x in R.log_tail_since(p0).splitlines() if "timed out!" in x or "eek failed" in x]
    print("\n".join(bad))
    check("every jump arrives", not lost and not any("timed out!" in x or "eek failed" in x for x in bad),
          {"replaced": i, "lost": lost[:5], "median_ms": round(median(ms)), "max_ms": round(max(ms)),
           "timeouts": commits(api).get("asyncTimeouts", 0) - before.get("asyncTimeouts", 0)})


def main():
    api = F.connect()
    F.load(api)
    print(json.dumps({"glMode": api.eval(f"{E}.glMode")}), flush=True)
    inner = api.eval('root.getTimelineClipsForRender("tl1")') or api.eval("root.getTimelineClipsForRender()")
    check("inner timeline", len(inner) == 7, {"clips": len(inner)})
    {"match": part_match, "mix": part_mix, "live": part_live, "replace": part_replace}[os.environ.get("NESTED_PART", "match")](api, inner)
    print("FAILS", R.fails)
    return 1 if R.fails else 0


if __name__ == "__main__":
    sys.exit(main())
