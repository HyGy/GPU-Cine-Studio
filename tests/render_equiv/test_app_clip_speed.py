#!/usr/bin/env python3
"""The speed of a clip (Clip Speed... in the clip menu), in the running app.

A file whose every frame has a brightness of its own and whose sound is a 440 Hz
tone that gets louder with the time, so that both say where in the file they are
from: 2x, 0.5x and 1.25x in the preview and in the render, trim, split, fades,
keyframes, transitions, Ripple, a timeline inside another, undo, save and open, AI.

Run through tests/render_equiv/run_app.sh (RE_TEST_SCRIPT).
"""
import json
import math
import os
import subprocess
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from clip_common import GcsApi, R, T, drag, settle, snap  # noqa: E402
import test_app_nested as N  # noqa: E402
from test_app_grade_keyframes import click, ready, seek, undo_count  # noqa: E402

check, wait_until, P, E, J = R.check, R.wait_until, R.P, R.E, json.dumps
FPS, FILE_FRAMES, RATE = 25, 200, 48000
FILE = os.path.join(R.WORK, "counted.mkv")
W, H = 640, 360


def media():
    v = subprocess.Popen(["ffmpeg", "-v", "error", "-y", "-f", "rawvideo", "-pix_fmt", "gray", "-s", f"{W}x{H}", "-r", str(FPS), "-i", "-",
                          "-f", "lavfi", "-i", f"aevalsrc=0.1*t*sin(2*PI*440*t):s={RATE}:d={FILE_FRAMES / FPS}",
                          "-c:v", "libx264", "-qp", "0", "-pix_fmt", "yuv420p", "-g", "25", "-c:a", "pcm_s16le", FILE], stdin=subprocess.PIPE)
    for n in range(FILE_FRAMES):
        v.stdin.write(np.full((H, W), 20 + n, np.uint8).tobytes())
    v.stdin.close()
    assert v.wait() == 0


def pair(cid, start, dur, off, speed=1, **kw):
    a = T.clip(cid, "V1", "pic.mp4", start, dur, off, link=cid + "a", group="g" + cid, **kw)
    b = T.clip(cid + "a", "A1", "pic.mp4", start, dur, off, link=cid, group="g" + cid, hasA=True, vid=False)
    for c in (a, b):
        c.update(itemPath="file://" + FILE, itemName="counted.mkv", sourceItemId="")
        if speed != 1:
            c["speed"] = speed
    a["hasAudio"] = False
    return [a, b]


def edit(rows):
    def f(text):
        proj = json.loads(text)
        s = proj["timelines"]["items"][0]["state"]
        s["clips"] = rows
        return json.dumps(proj, indent=2)
    return f


LOOK = [[], []]        # the level a frame of the file has on this path, frame number (measured at 100%)


def levels(frames):
    """Middle of the picture -> frame number of the file (from its brightness)."""
    out = {}
    for n, a in frames.items():
        p = a.reshape(-1, 4)
        g = float(np.median(p[:, 0]))
        out[n] = round(float(np.interp(g, *LOOK)), 1) if g > 1 else None
    return out


def shows(tag, frames, want, tol=1.3):
    got = levels(frames)
    bad = {n: [got[n], want(n)] for n in got if (got[n] is None) != (want(n) is None) or (got[n] is not None and abs(got[n] - want(n)) > tol)}
    check(tag, not bad and len(got) > 0, {"off": bad, "of": len(got)})


def heard(tag, s, t0, t1, media_at, hz=440):
    """s: mono sound of the timeline from 0; between t0 and t1 it is the file's from media_at(t)."""
    s = s.reshape(-1) if s.ndim == 1 else s.mean(1)
    off, step = [], 0.1
    for t in np.arange(t0 + 0.15, t1 - 0.25, step):
        x = s[int(t * RATE):int((t + step) * RATE)]
        # the loudest point of a rising tone: its end
        off.append(round(float(np.abs(x).max() / 0.1 - media_at(t + step)), 3))
    x = s[int((t0 + 0.2) * RATE):int((t1 - 0.2) * RATE)]
    f = float(np.sum((x[:-1] < 0) & (x[1:] >= 0)) / (len(x) / RATE))
    # (the pitch keeper moves pieces of the sound a little, differently from run to run: 0.118 .. 0.126 at 0.5x)
    check(tag, max(map(abs, off)) < 0.15 and abs(f - hz) < 3, {"seconds off": off, "Hz": round(f, 1)})


def row(api, cid):
    return api.eval(f"{P}.clipsArray().filter(function(c){{return c.clipId==={J(cid)}}})[0]")


def sample(a, b, k=14):
    a, b = int(round(a * FPS)), int(round(b * FPS))
    return sorted(set([a, a + 1, a + 2, b - 2, b - 1] + [int(x) for x in np.linspace(a, b - 1, k)]))


def main():
    media()
    api = GcsApi(timeout=90)
    wait_until(lambda: api.eval(f"!!(editingWorkspaceLoader.item && {P})") is True, 60, "workspace")
    cpu = not api.eval(f"{E}.glMode")
    rows = pair("a", 1.0, 4.0, 2.0) + pair("b", 5.0, 1.0, 0.0)
    path, _, _ = load(api, rows)
    ready(api)

    # --- which level is which frame (a colour conversion of the CPU path moves them a little)
    cal = {n: float(np.median(p.reshape(-1, 4)[:, 0])) for n, p in N.preview(api, list(range(25, 125, 9)) + [124] + list(range(125, 150, 6)), "cal").items()}
    pts = sorted((g, n + 25 if n < 125 else n - 125) for n, g in cal.items())
    LOOK[0][:], LOOK[1][:] = [g for g, _ in pts], [f for _, f in pts]
    check("100%: the levels of the frames", all(abs(g - f - 20) < 4 for g, f in pts) and all(a[0] < b[0] for a, b in zip(pts, pts[1:])), {"pts": pts})

    # --- the dialog
    api.exec(f"{P}.rippleEditEnabled = true; {P}.selectOnly('a'); {P}.menuClipId = 'a'; {P}.speedDialog.present({P}.speedClips('a')); return true;"); settle()
    D = P + ".speedDialog"
    check("the dialog opens with the clip's speed", api.eval(f"{D}.visible") is True and abs(api.eval(f"{D}.speed") - 1) < 1e-9, {})
    u = undo_count(api)
    sl = dlg("speedSlider")
    at = lambda v: api.eval(f"(function(){{var s={sl}, p=s.mapToGlobal(s.leftPadding + s.handle.width/2 + (s.availableWidth - s.handle.width)*{(v + 1) / 2}, s.height/2); return [p.x,p.y]}})()")

    drag(at(0), at(math.log10(0.5) + 0.004)); settle()
    check("the slider: its middle is 100%, it stops at 50%", api.eval(f"{dlg('speedPercent')}.text") == "50" and abs(api.eval(f"{D}.speed") - 0.5) < 1e-9, {"text": api.eval(f"{dlg('speedPercent')}.text")})
    api.exec(f"{dlg('speedPercent')}.text = '200'; return true;"); settle()
    check("a typed value moves the slider", abs(api.eval(f"{sl}.value") - math.log10(2)) < 1e-6, {"value": api.eval(f"{sl}.value")})
    text = api.eval(f"{dlg('speedResult')}.text")
    snap("clip_speed_dialog.png")
    check("it says the new length", "2:00" in text or "02:00" in text, {"text": text})
    click(api, dlg("speedApply")); ready(api)
    a, s, b = row(api, "a"), row(api, "aa"), row(api, "b")
    check("200%: half as long, its sound too, what is behind comes along, one undo step",
          a["speed"] == 2 and s["speed"] == 2 and abs(a["durationSeconds"] - 2) < 1e-6 and abs(s["durationSeconds"] - 2) < 1e-6
          and abs(b["startTime"] - 3) < 1e-6 and a["sourceOffset"] == 2 and undo_count(api) == u + 1, {"a": a, "b": b["startTime"]})
    snap("clip_speed_clip.png")

    # --- the picture and the sound
    fr = sample(1, 3) + sample(3, 4, 4)
    want = lambda n: 50 + (n - 25) * 2 if n < 75 else n - 75  # noqa: E731
    pre = N.preview(api, fr, "x2")
    shows("2x: the right pictures in the preview", pre, want)
    ren, snd = N.render(api, api.eval(f"{P}.clipsArray()"), 4.0, "x2")
    N.same("2x: render == preview", pre, ren, limit=0 if not cpu else 1)
    heard("2x: the right sound, at its own pitch", snd, 1.0, 3.0, lambda t: 2 + (t - 1) * 2)

    # --- trim, split
    api.exec(f"{E}.seek(2000); return true;"); ready(api)
    r = api.tool("split_clips", {"clipIds": ["a"], "at_s": 2.0}, source="ai", client="claude"); ready(api)
    parts = sorted((c for c in api.eval(f"{P}.clipsArray()") if c["hasVideo"] and c["startTime"] < 2.9), key=lambda c: c["startTime"])
    check("split: the right half begins where the left one ends in the file", len(parts) == 2 and abs(parts[1]["sourceOffset"] - 4) < 1e-6
          and parts[1]["speed"] == 2, {"parts": parts, "r": str(r)[:200]})
    shows("... and no picture changes", N.preview(api, fr, "split"), want)
    api.tool("undo", {}, source="ai", client="claude"); ready(api)
    seek(api, 1.4)
    api.exec(f"{P}.selectOnly('a'); {P}.trimToPlayhead(true); return true;"); ready(api)
    t = [c for c in api.eval(f"{P}.clipsArray()") if c["hasVideo"]][0:2]
    head = [c for c in t if c.get("speed") == 2][0]
    check("the head trimmed at the playhead: 0.4 s of the timeline are 0.8 s of the file", abs(head["sourceOffset"] - 2.8) < 1e-6
          and abs(head["durationSeconds"] - 1.6) < 1e-6, {"head": head})
    api.tool("undo", {}, source="ai", client="claude"); ready(api)

    # --- keyframes and fades stay on their pictures
    kf = [{"id": "fx1", "type": "brightness", "name": "brightness", "enabled": True, "params": {"brightness": {"kf": [{"t": 2.4, "v": 0.0}, {"t": 5.0, "v": 0.3}]}}}]
    api.exec(f"{P}.setClipEffects('a', {J(kf)}, 'keys'); return true;"); ready(api)
    fast = levels(N.preview(api, list(range(25, 75, 4)), "kf2"))
    api.exec(f"{P}.setClipsSpeed(['a'], 1, true); return true;"); ready(api)
    slow = levels(N.preview(api, [25 + (n - 25) * 2 for n in range(25, 75, 4)], "kf1"))
    d = {n: [fast[n], slow[25 + (n - 25) * 2]] for n in fast}
    check("keyframes stay on their pictures", all(x == y or (x is not None and y is not None and abs(x - y) <= 2) for x, y in d.values())
          and max(x or 0 for x, _ in d.values()) - min(x or 0 for x, _ in d.values()) > 50, {"2x, 1x": d})
    back = row(api, "a")
    check("100% again: as long as it was", abs(back["durationSeconds"] - 4) < 1e-6 and "speed" not in back and abs(row(api, "b")["startTime"] - 5) < 1e-6, {"a": back})
    fade = [{"id": "fd", "type": "fade", "name": "fade", "enabled": True, "params": {"in": 0.4, "out": 0.8}}]
    api.exec(f"{P}.setClipEffects('a', {J(fade)}, 'fade'); {P}.setClipsSpeed(['a'], 2, true); return true;"); ready(api)
    f = N.preview(api, [25, 30, 35, 54, 55, 65, 74], "fade")
    lum = {n: float(np.median(a.reshape(-1, 4)[:, 0])) for n, a in f.items()}
    full = lambda n: 20 + 50 + (n - 25) * 2  # noqa: E731
    part = {n: round(lum[n] / full(n), 2) for n in lum}
    check("fades are as long as they say on the timeline", part[25] < 0.03 and abs(part[30] - 0.5) < 0.06 and part[35] > 0.97 and part[54] > 0.97
          and abs(part[65] - 0.5) < 0.06 and part[74] < 0.08, {"part": part})
    api.exec(f"{P}.setClipEffects('a', [], 'none'); return true;"); ready(api)

    # --- slow, with and without room
    api.exec(f"{P}.setClipsSpeed(['a'], 1, true); return true;"); ready(api)
    u = undo_count(api)
    why = api.eval(f"{P}.setClipsSpeed(['a'], 0.5, false)")
    check("slower without Ripple and without room: refused, nothing changes", "no room" in why and undo_count(api) == u and abs(row(api, "a")["durationSeconds"] - 4) < 1e-6, {"why": why})
    why = api.eval(f"{P}.setClipsSpeed(['a'], 0.5, true)"); ready(api)
    a, b = row(api, "a"), row(api, "b")
    check("50% with Ripple: twice as long", why == "" and abs(a["durationSeconds"] - 8) < 1e-6 and abs(b["startTime"] - 9) < 1e-6, {"a": a, "b": b["startTime"]})
    fr = sample(1, 9)
    pre = N.preview(api, fr, "x05")
    shows("0.5x: the right pictures", pre, lambda n: 50 + (n - 25) / 2)
    ren, snd = N.render(api, api.eval(f"{P}.clipsArray()"), 10.0, "x05")
    N.same("0.5x: render == preview", pre, ren, limit=0 if not cpu else 1)
    heard("0.5x: the right sound, at its own pitch", snd, 1.0, 9.0, lambda t: 2 + (t - 1) / 2)
    api.exec(f"{E}.seek(8900); return true;"); ready(api)

    # --- saved and opened again
    api.exec("root.saveProject(); return true;"); settle()
    api.exec(f"root.loadProject({J(path)}); return true;")
    wait_until(lambda: api.eval(f"!!({P} && !loadingDialog.visible && {P}.clipsModel.count === 4)") is True, 60, "opened again")
    ready(api)
    check("saved and opened again", row(api, "a").get("speed") == 0.5 and "speed" not in row(api, "b"), {})
    shows("... with the same pictures", N.preview(api, fr[::4], "again"), lambda n: 50 + (n - 25) / 2)

    # --- an odd speed, a transition
    x = pair("a", 0.0, 2.0, 1.0, 1.25, hasTransition=True, transitionDuration=0.8, transitionType="crossfade", transitionCutOffset=0.4,
             transitionOriginalBId="b", transitionOriginalStartB=1.6) + pair("b", 1.2, 2.0, 2.0, 2)
    load(api, x); ready(api)
    fr = list(range(0, 30, 3)) + list(range(50, 80, 3))
    shows("1.25x and 2x beside a transition", N.preview(api, fr, "tr"), lambda n: 25 + n * 1.25 if n < 40 else 50 + (n - 30) * 2)
    # the same dissolve of the same two pictures at 100%
    N.put(api, pair("a", 0.0, 2.0, 1.4, 1, hasTransition=True, transitionDuration=0.8, transitionType="crossfade", transitionCutOffset=0.4,
                    transitionOriginalBId="b", transitionOriginalStartB=1.6) + pair("b", 1.2, 2.0, 2.4, 1))
    plain = levels(N.preview(api, [40], "mid1"))[40]
    N.put(api, x)
    mid = levels(N.preview(api, [40], "mid"))[40]
    check("... and the same mixture inside it as at 100%", abs(mid - plain) < 1.3 and abs(plain - 72.5) < 4.5, {"mid": mid, "at 100%": plain})
    why = api.eval(f"{P}.setClipsSpeed(['a'], 5, true)")
    check("too short for its transition: refused", "transition" in why, {"why": why})
    why = api.eval(f"{P}.setClipsSpeed(['a'], 1, true)"); ready(api)
    a, b = row(api, "a"), row(api, "b")
    check("a new speed keeps the transition", why == "" and abs(a["startTime"] + a["durationSeconds"] - b["startTime"] - 0.8) < 1e-6, {"why": why, "a": a, "b": b["startTime"]})

    # --- AI
    api.tool("undo", {}, source="ai", client="claude"); ready(api)
    r = api.tool("set_clip_speed", {"clipIds": ["b"], "speed": 1.0, "ripple": True}, source="ai", client="claude"); ready(api)
    c = api.tool("get_clip", {"clipId": "b"}, source="ai", client="claude")["clip"]
    check("set_clip_speed", r["ok"] and r["applied"] and c["speed"] == 1 and abs(c["duration_s"] - 4) < 1e-6 and abs(c["sourceOut_s"] - 6) < 1e-6, {"r": r, "c": c})
    c = api.tool("get_timeline", {}, source="ai", client="claude")
    check("get_timeline has a column for it", "speed" in str(c["columns"]["clips"][-1]) and "1.25" in J(c["tracks"]), {"c": c["columns"]["clips"]})
    bad = [api.tool("set_clip_speed", dict({"clipIds": ["b"], "speed": 2}, **k), source="ai", client="claude")["error"]["code"]
           for k in ({"clipIds": ["zz"]}, {"speed": 0}, {"speed": 50}, {"clipIds": []})]
    check("what does not fit is refused", bad == ["not_found"] + ["invalid_argument"] * 3, {"codes": bad})
    b = [pair("c", 0.0, 1.0, 2.0, 2)[0]]
    load(api, b + pair("d", 1.0, 1.0, 0.0)); ready(api)
    seek(api, 0.5); api.exec("root.currentWorkspace = 'Colour'; return true;"); ready(api)
    api.exec(f"{P}.selectOnly('c'); return true;"); ready(api)
    t = api.eval("(function(){var k=editingWorkspaceLoader.item.colourLayout.gradeKeyframes; return [k.time, k.duration, k.timelineAt(3)]})()")
    check("the keyframe editor of the Colour tab reads media time", abs(t[1] - 2) < 1e-6 and abs(t[0] - 3) < 0.09 and abs(t[2] - 0.5) < 1e-6, {"t": t})
    api.exec("root.currentWorkspace = 'Editing'; return true;"); ready(api)

    # --- a timeline as a clip: slowed itself, with a fast clip inside
    N.put(api, N.nested(pair("i", 0.0, 2.0, 2.0, 2), 0.0, 4.0, 0.0, speed=0.5))
    fr = list(range(0, 100, 7))
    pre = N.preview(api, fr, "nest")
    shows("50% of a timeline with a clip at 200%: the clip at its own speed again", pre, lambda n: 50 + n // 2 * 2, tol=2)
    ren, snd = N.render(api, N.nested(pair("i", 0.0, 2.0, 2.0, 2), 0.0, 4.0, 0.0, speed=0.5), 4.0, "nest")
    # between two inner frames a jump may take the next frame of the file: one level
    N.same("... render == preview", pre, ren, limit=1)
    heard("... and the sound", snd, 0.0, 4.0, lambda t: 2 + t)

    print("PASS" if not R.fails else "FAIL: " + ", ".join(R.fails), flush=True)
    return 0 if not R.fails else 1


def dlg(name):
    return ("(function(){function F(o){if(!o)return null; if(o.objectName===" + J(name) + ")return o; var c=o.children||[];"
            "for(var i=0;i<c.length;i++){var r=F(c[i]);if(r)return r} return null} return F(" + P + ".speedDialog.contentItem)})()")


def load(api, rows):
    path, _, _ = T.make_project(os.path.join(R.WORK, "speed%d" % len(os.listdir(R.WORK))))      # (a changed file would lose its undo history)
    with open(path) as f:
        text = edit(rows)(f.read())
    with open(path, "w") as f:
        f.write(text)
    api.exec(f"root.loadProject({J(path)}); return true;")
    wait_until(lambda: api.eval(f"!!(root.isProjectOpen && {P} && !loadingDialog.visible && {P}.clipsModel.count === {len(rows)})") is True, 90, "load")
    api.exec('root.currentWorkspace = "Editing"; root.autosaveEnabled = false; return true;')
    settle()
    return path, len(rows), 0


if __name__ == "__main__":
    sys.exit(main())
