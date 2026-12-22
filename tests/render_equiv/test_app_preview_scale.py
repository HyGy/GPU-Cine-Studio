#!/usr/bin/env python3
"""In-app check of the early preview downscale (Full / Half / Quarter combo,
TimelineEngine::setPreviewScale, GESTrack preview-divisor). Run through
run_app.sh (own Xephyr display, throwaway config, null audio):

    RE_FX_MEDIA=DIR RE_TEST_SCRIPT=$PWD/tests/render_equiv/test_app_preview_scale.py \
        tests/render_equiv/run_app.sh pvscale

RE_FX_MEDIA holds a.mp4 and b.mp4 (any two videos of 8 s or more; give them
a higher resolution than the 1280x720 project to exercise the downscale).

Every scene (plain clip, dissolve, wipe, transform, image overlay with pixel
offsets, title) is grabbed at Full, Half, Quarter, Full again, switching live:
the reduced frames must match the shrunk Full frame (loose limits: sharp
footage far above the project size aliases differently at each size), and Full must be
byte-identical before and after. Also switches while playing and rebuilds.
"""
import json
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, ".."))
import test_app_overlay as T  # noqa: E402
from gcs_api import settle  # noqa: E402
import common_project  # noqa: E402

E, P, WORK, MEDIA, W, H = T.E, T.P, T.WORK, T.MEDIA, T.W, T.H
SCENES = {"clip": 20, "dissolve": 80, "wipe": 180, "transform": 240, "overlay": 300, "title": 350}


def clip(cid, name, start, dur, offset=0.0, track="V1", effects=None, **kw):
    c = {"clipId": cid, "trackId": track, "itemName": name, "itemPath": "file://" + os.path.join(MEDIA, name),
         "startTime": start, "durationSeconds": dur, "sourceOffset": offset, "hasVideo": True, "hasAudio": False,
         "hasTransition": False, "transitionDuration": 0, "transitionType": "", "transitionCutOffset": 0,
         "transitionOriginalBId": "", "transitionOriginalStartB": 0, "transitionAudioTrimA": 0,
         "linkGroupId": "", "linkedClipId": "", "isLinked": False, "sourceItemId": "item_" + name,
         "waveformPath": "", "effects": json.dumps(effects or []), "clipKind": "", "titleParams": ""}
    c.update(kw)
    return c


def main():
    import numpy as np
    from PIL import Image
    d = os.path.join(WORK, "proj")
    os.makedirs(d, exist_ok=True)
    png = os.path.join(d, "ov.png")
    T.write_png(png, 400, 240, True)
    path, _ = T.make_project(d, {"a": png, "b": png, "c": png})
    proj = json.load(open(path))
    st = common_project.active_state(proj)
    tr = lambda nick, b, cut: dict(hasTransition=True, transitionDuration=1.6, transitionType=nick,
                                   transitionCutOffset=0.8, transitionOriginalBId=b, transitionOriginalStartB=cut)
    fx = lambda t, p: [{"id": "fx_" + t, "type": t, "name": t, "enabled": True, "params": p}]
    title = json.dumps({"text": "Proba felirat", "font-desc": "Sans Bold 36", "color": 4294967295,
                        "outline-color": 4278190080, "foreground-color": 0, "draw-shadow": True,
                        "shaded-background": False, "halignment": "position", "valignment": "position",
                        "xpos": 0.5, "ypos": 0.5})
    st["clips"] = [
        clip("c1", "a.mp4", 0.0, 4.0, **tr("crossfade", "c2", 3.2)),
        clip("c2", "b.mp4", 2.4, 5.6, **tr("clock-cw12", "c3", 7.2)),
        clip("c3", "a.mp4", 6.4, 5.0, 2.0),
        clip("c4", "b.mp4", 11.4, 5.0, 1.0, effects=fx("imageoverlay", {
            "location": png, "alpha": 1.0, "offset-x": -60, "offset-y": 40,
            "overlay-width": 300, "overlay-height": 180})),
        clip("c5", "b.mp4", 9.0, 2.0, 0.0, "V2", fx("transform", {
            "fposx": W * 0.4, "fposy": -H * 0.1, "fwidth": W * 0.5, "fheight": H * 0.5})),
        clip("c6", "", 13.4, 2.0, 0.0, "V2", clipKind="title", titleParams=title, itemPath="", sourceItemId=""),
    ]
    t0 = st["tracks"][0]
    st["tracks"].insert(0, dict(t0, trackId="V2"))
    proj["projectSettings"]["videoTracks"] = 2
    s0 = proj["projectBin"]["sourceFiles"][0]
    proj["projectBin"]["sourceFiles"] = [dict(s0, id="item_" + n, name=n, type="video",
                                              path="file://" + os.path.join(MEDIA, n)) for n in ("a.mp4", "b.mp4")]
    json.dump(proj, open(path, "w"), indent=1)

    api = T.GcsApi(timeout=90)
    T.load(api, path, 6)
    T.check("GL mode", api.eval(f"{E}.glMode") is True)
    gdir = os.path.join(WORK, "grabs")
    os.makedirs(gdir, exist_ok=True)
    shots = {}

    def grab_all(tag):
        for s, fr in SCENES.items():
            p = os.path.join(gdir, f"{s}_{tag}.rgba")
            T.grab(api, fr, p)
            j = json.loads(api.eval(f"{E}.grabCanvasFrame({json.dumps(p)})"))
            w, h = j.get("width") or j.get("w"), j.get("height") or j.get("h")
            shots[s, tag] = np.fromfile(p, np.uint8).reshape(h, w, 4)[..., :3].astype(int)

    def scale(n):
        api.exec(f"{E}.setPreviewScale({n}); return true;")
        T.idle(api)

    grab_all("full")
    for n, tag in ((2, "half"), (4, "quarter"), (1, "full2"), (2, "half2")):
        scale(n)
        grab_all(tag)
    for s in SCENES:
        full = shots[s, "full"]
        T.check(f"{s}: not an empty picture", full.std() > 10 and full.mean() > 10,
                {"mean": round(float(full.mean()), 1)})
        T.check(f"{s}: Full identical after switching", np.array_equal(full, shots[s, "full2"]))
        T.check(f"{s}: Half repeats", np.array_equal(shots[s, "half"], shots[s, "half2"]))
        for tag, n, limit in (("half", 2, 7.0), ("quarter", 4, 13.0)):
            a = shots[s, tag]
            T.check(f"{s}: {tag} size", a.shape[:2] == (H // n, W // n), {"shape": a.shape})
            ref = np.asarray(Image.fromarray(full.astype(np.uint8)).resize((a.shape[1], a.shape[0]), Image.BOX))
            x = np.abs(ref.astype(int) - a)
            T.check(f"{s}: {tag} matches Full", x.mean() < limit,
                    {"mean": round(float(x.mean()), 2), "over32pct": round(float(100 * (x.max(2) > 32).mean()), 2)})
    tags = ("full", "half", "quarter")
    sheet = np.vstack([np.hstack([np.asarray(Image.fromarray(shots[s, t].astype(np.uint8)).resize((320, 180)))
                                  for s in SCENES]) for t in tags])
    Image.fromarray(sheet).save(os.path.join(WORK, "sheet.png"))

    # switching while playing: the playhead goes on from where it was
    scale(1)
    api.exec(f"{E}.seek(500); return true;")
    T.idle(api)
    api.exec(f"{E}.play(); return true;")
    time.sleep(1)
    for i, n in enumerate((2, 4, 1, 2, 1, 4, 2, 1, 2)):
        if i == 4:   # stay clear of the end of the timeline
            api.exec(f"{E}.seek(500); return true;")
            time.sleep(1.5)
        p0 = api.eval(f"{E}.position")
        api.exec(f"{E}.setPreviewScale({n}); return true;")
        if i == 4:   # changed again before the first change is through
            continue
        time.sleep(2.5)
        p1 = api.eval(f"{E}.position")
        T.check(f"playing: switch {i} to 1/{n} keeps going", p0 < p1 < p0 + 8000 and api.eval(f"{E}.playing") is True,
                {"before": p0, "after": p1})
    api.exec(f"{E}.pause(); return true;")
    T.idle(api)
    # a full rebuild keeps the scale
    api.exec("root.updateTimelineEngine && root.updateTimelineEngine(); return true;")
    settle(f"{E}.previewSettled()", 10)
    p = os.path.join(gdir, "rebuild.rgba")
    T.grab(api, SCENES["overlay"], p)
    T.check("overlay at Half after a rebuild", os.path.getsize(p) == W * H
            and np.array_equal(np.fromfile(p, np.uint8).reshape(H // 2, W // 2, 4)[..., :3], shots["overlay", "half"]))
    text = open(T.APP_LOG, errors="replace").read() if T.APP_LOG else ""
    bad = [l for l in text.splitlines() if "negotiat" in l or "timed out" in l or "HANG" in l or "GStreamer error" in l]
    T.check("no pipeline errors in the log", not bad, {"lines": bad[:5]})
    print(json.dumps({"failed": T.fails}))
    return 1 if T.fails else 0


if __name__ == "__main__":
    sys.exit(main())
