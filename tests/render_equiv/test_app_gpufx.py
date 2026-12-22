#!/usr/bin/env python3
"""In-app check of the GPU colorbalance/gamma path (gccbalance/gccgamma).
Run through run_app.sh (own Xephyr display, throwaway config, null audio):

    RE_TEST_SCRIPT=tests/render_equiv/test_app_gpufx.py \
        [GCS_GPU_EFFECTS=+colorbalance,+gamma] [GCS_GL_TIMELINE=0] \
        tests/render_equiv/run_app.sh gpufx --expect gpu|wrapped|cpu [--nofx]

--expect gpu      GL mode with the GPU chains: every colorbalance/gamma effect
                  must report path=gpu and gldownloadCount==0; live edits
                  (inspector slider / keyframes through setClipEffects) must be
                  applied in place (fullRebuilds unchanged) and keyframes must
                  read back identically going backwards in time.
--expect wrapped  GL mode, GPU chains off (gpuDefault): path=cpu-wrapped.
--expect cpu      CPU timeline mode: path=cpu, never a GL element.
--nofx            same project without effects (baseline for the canvas diff).

Grabs of the preview canvas (TimelineEngine::grabCanvasFrame) at fixed frames
are written to $RE_APP_WORK/grabs/<frame>.rgba for compare_gpufx.py.
Every check prints a JSON line; exit 0 only if all pass.
"""
import json
import os
import re
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.append(os.path.join(HERE, "..", "ui"))  # after stdlib: tests/ui has an inspect.py
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, ".."))
from gcs_api import GcsApi, settle  # noqa: E402
import common_project  # noqa: E402

WORK = os.environ["RE_APP_WORK"]
MEDIA = os.environ["RE_FX_MEDIA"]       # dji.mp4 autel.mp4 sd_untagged.mp4 still.png
APP_LOG = os.environ.get("GCS_APP_LOG", "")
W, H, FPS = 1280, 720, 25
P = "root.timelinePanelRef"
E = "editingWorkspaceLoader.item.timelineEngine"
fails = []

# (clipId, file, start, duration, type, effects)
KF_SAT = {"kf": [{"t": 0.0, "v": 0.2}, {"t": 3.0, "v": 1.8}]}


def effects_for(cid):
    fx = lambda i, t, p: {"id": f"fx_{t}_{cid}_{i}", "type": t, "name": t, "enabled": True, "params": p}
    return {
        "c1": [fx(0, "colorbalance", {"hue": 0.15, "saturation": 1.3, "brightness": 0.05}), fx(1, "gamma", {"gamma": 1.4})],
        "c2": [fx(0, "colorbalance", {"brightness": 0.1, "saturation": 0.8, "contrast": 1.1}), fx(1, "gamma", {"gamma": 0.8})],
        "c3": [fx(0, "colorbalance", {"hue": 0.2, "saturation": 1.5})],
        "c4": [fx(0, "colorbalance", {"saturation": 1.5, "hue": -0.1}), fx(1, "gamma", {"gamma": 1.5})],
        "c5": [fx(0, "colorbalance", {"saturation": KF_SAT, "contrast": 1.2})],
    }[cid]


CLIPS = [("c1", "dji.mp4", 0.0, 4.0, "video"), ("c2", "autel.mp4", 4.0, 4.0, "video"),
         ("c3", "sd_untagged.mp4", 8.0, 4.0, "video"), ("c4", "still.png", 12.0, 3.0, "image"),
         ("c5", "dji.mp4", 15.0, 4.0, "video")]
# frames to grab (25 fps slots)
FRAMES = [20, 80, 125, 180, 225, 280, 320, 355, 385, 425, 465]


def check(name, cond, info=None):
    info = dict(info or {}, check=name, ok=bool(cond))
    print(json.dumps(info), flush=True)
    if not cond:
        fails.append(name)


def wait_until(pred, timeout, what):
    end = time.time() + timeout
    while time.time() < end:
        try:
            if pred():
                return
        except Exception:
            pass
        time.sleep(0.2)
    raise TimeoutError(what)


def make_project(d, nofx):
    os.makedirs(d, exist_ok=True)
    for f in os.listdir(d):
        if ".autosave" in f:
            os.remove(os.path.join(d, f))

    def clip(cid, name, start, dur, typ):
        return {"clipId": cid, "trackId": "V1", "itemName": name,
                "itemPath": "file://" + os.path.join(MEDIA, name),
                "startTime": start, "durationSeconds": dur, "sourceOffset": 0.0,
                "hasVideo": True, "hasAudio": False, "hasTransition": False,
                "transitionDuration": 0, "transitionType": "", "transitionCutOffset": 0,
                "transitionOriginalBId": "", "transitionOriginalStartB": 0,
                "transitionAudioTrimA": 0, "linkGroupId": "", "linkedClipId": "",
                "isLinked": False, "sourceItemId": "item_" + name, "waveformPath": "",
                "effects": "" if nofx else json.dumps(effects_for(cid)), "clipKind": "", "titleParams": ""}

    clips = [clip(*c) for c in CLIPS]
    names = {c[1]: c[4] for c in CLIPS}
    src = [{"audioChannels": 0, "duration": "00:00:06.00", "id": "item_" + n,
            "metadata": {"duration": "00:00:06.00", "hasAudioStream": False, "frameRate": "25.00 fps",
                         "resolution": "1280x720", "videoCodec": "H.264"},
            "name": n, "path": "file://" + os.path.join(MEDIA, n), "type": t}
           for n, t in names.items()]
    tr = lambda tid, typ: {"trackId": tid, "type": typ, "name": "", "disabled": False, "hidden": False,
                           "muted": False, "volume": 1, "solo": False, "pan": 0, "locked": False}
    proj = {"version": "1.0",
            "projectSettings": {"fileName": "fx.gpucs", "location": d, "name": "fx", "description": "",
                                "profile": {"width": W, "height": H, "fps": "25.00"},
                                "videoTracks": 1, "audioTracks": 1,
                                "thumbnails": {"video": False, "audio": False}, "decoder": "auto",
                                "proxy": {"enabled": False, "targetResolution": "960x540",
                                          "activeResolution": "Original (no proxy)", "format": "h264_intra",
                                          "pauseDuringPlayback": False, "computeDevice": ""},
                                "clipFitting": {"scaling": "fit", "anchorH": "center", "anchorV": "center"},
                                "renderQuality": {}, "currentWorkspace": "Editing"},
            "projectBin": {"sourceFiles": src},
            "editing": {"clips": clips, "tracks": [tr("V1", "video"), tr("A1", "audio")],
                        "pixelsPerSecond": 40, "totalSeconds": 20, "masterVolume": 1,
                        "rippleAllTracks": False},
            "audio": {}, "effects": {}}
    path = os.path.join(d, "fx.gpucs")
    with open(path, "w") as f:
        json.dump(common_project.to_timelines(proj), f, indent=2)
    return path, len(clips)


def load(api, path, nclips):
    wait_until(lambda: api.eval(f"!!(editingWorkspaceLoader.item && {P})") is True, 60, "workspace")
    api.exec(f"root.loadProject({json.dumps(path)}); return true;")
    wait_until(lambda: api.eval(f"!!(root.isProjectOpen && {P} && !loadingDialog.visible"
                                f" && {P}.clipsModel.count === {nclips})") is True, 90, "project load")
    if api.eval("root.currentWorkspace") != "Editing":
        api.exec('root.currentWorkspace = "Editing"; return true;')
    api.exec("root.autosaveEnabled = false; return true;")
    wait_until(lambda: api.eval(f"{E}.canvasWidth") == W, 60, "timeline built")
    settle(f"{E}.previewSettled()", 10)


def grab(api, n, path):
    """Accurate seek to the middle of frame n, then wait for that frame."""
    api.exec(f"{E}.seek({(2 * n + 1) * 1000 // (2 * FPS)}); return true;")

    def ok():
        j = api.eval(f"{E}.grabCanvasFrame({json.dumps(path)})")
        if not j:
            return False
        return json.loads(j)["pts"] * FPS // 1000000000 == n
    wait_until(ok, 30, f"preview frame {n}")
    settle(f"{E}.previewSettled()", 10)
    api.eval(f"{E}.grabCanvasFrame({json.dumps(path)})")


def stats(api):
    return api.eval(f"{E}.commitStats()")


def idle(api):
    wait_until(lambda: api.eval(f"{E}.commitStats().inFlight === false && !{E}.isSeeking()"), 30, "idle")


def pdebug(api, cid, eff, param, times):
    return api.eval(f"{E}.clipEffectParamDebug({json.dumps(cid)}, {json.dumps(eff)}, {json.dumps(param)}, "
                    f"{json.dumps(times)})")


def read_rgba(path):
    import numpy as np
    return np.fromfile(path, np.uint8).reshape(H, W, 4)


def main(argv):
    expect = argv[argv.index("--expect") + 1] if "--expect" in argv else "gpu"
    nofx = "--nofx" in argv
    api = GcsApi(timeout=90)
    path, n = make_project(os.path.join(WORK, "proj"), nofx)
    load(api, path, n)
    gl = api.eval(f"{E}.glMode")
    print(json.dumps({"glMode": gl, "expect": expect, "nofx": nofx,
                      "GCS_GPU_EFFECTS": os.environ.get("GCS_GPU_EFFECTS", "")}), flush=True)
    if nofx:
        expect = None
    else:
        check("glMode matches expectation", gl == (expect != "cpu"), {"glMode": gl})

    # ---- effect chains actually built
    if expect:
        want = {"gpu": "gpu", "wrapped": "cpu-wrapped", "cpu": "cpu"}[expect]
        for cid, *_ in CLIPS:
            dbg = api.eval(f"{E}.clipEffectsDebug({json.dumps(cid)})")
            ok = bool(dbg) and len(dbg) == len(effects_for(cid))
            for d in dbg or []:
                ok = ok and d["path"] == want and d["active"] is True
                if expect == "gpu":
                    ok = ok and d["gldownloadCount"] == 0
                if expect == "cpu":
                    ok = ok and d["gldownloadCount"] == 0
            check(f"effect chains {cid} path={want}", ok, {"debug": dbg})
        if expect == "gpu":
            text = open(APP_LOG, errors="replace").read() if APP_LOG else ""
            m = re.findall(r"GL-mode GPU effects on: (.*)", text)
            check("GPU effects enabled in log", bool(m) and "colorbalance" in m[-1] and "gamma" in m[-1],
                  {"log": m[-1:] if m else None})
        if expect == "cpu":
            text = open(APP_LOG, errors="replace").read() if APP_LOG else ""
            bad = [l for l in text.splitlines() if re.search(r"gccbalance|gccgamma|glupload|glcolorconvert", l)]
            check("CPU mode: no GL element mentioned", not bad, {"lines": bad[:3]})

    # ---- grabs
    os.makedirs(os.path.join(WORK, "grabs"), exist_ok=True)
    for fr in FRAMES:
        grab(api, fr, os.path.join(WORK, "grabs", f"{fr}.rgba"))
    print(json.dumps({"grabbed": FRAMES}), flush=True)

    if expect == "gpu":
        s0 = stats(api)
        # keyframes read back: forward then backward in time (same values)
        times = [15.0, 16.0, 17.5, 15.5, 18.5, 15.0]
        d = pdebug(api, "c5", effects_for("c5")[0]["id"], "saturation", times)
        vals = d.get("values", [])
        exp = [0.2 + min(max(t - 15.0, 0.0), 3.0) / 3.0 * 1.6 for t in times]
        check("keyframes on gccbalance (forward/backward)", d.get("animated") is True and len(vals) == len(exp)
              and all(abs(a - b) < 1e-3 for a, b in zip(vals, exp)), {"values": vals, "expected": exp})
        # keyframed grabs forward, then the same frames backward: identical output
        kf_frames = [385, 425, 465, 425, 385]
        outs = []
        for i, fr in enumerate(kf_frames):
            p = os.path.join(WORK, "grabs", f"kf_{i}_{fr}.rgba")
            grab(api, fr, p)
            outs.append(read_rgba(p))
        import numpy as np
        same = int(np.abs(outs[1].astype(int) - outs[3].astype(int)).max()) <= 1 and \
            int(np.abs(outs[0].astype(int) - outs[4].astype(int)).max()) <= 1
        diff = int(np.abs(outs[0].astype(int) - outs[2].astype(int)).max())
        check("keyframed frames repeat going backwards, and differ over time", same and diff > 20,
              {"max_diff_385_vs_465": diff})
        # inspector-slider style edit: in place
        before = read_rgba(os.path.join(WORK, "grabs", "20.rgba"))
        api.exec(f"""var p = {P}; p.setClipEffectParams("c1", {json.dumps(effects_for("c1")[0]["id"])},
            {{saturation: 0.3, hue: -0.2}}, "Adjust"); return true;""")
        idle(api)
        s1 = stats(api)
        check("live param edit applied in place", s1["fullRebuilds"] == s0["fullRebuilds"]
              and s1["liveEffectUpdates"] == s0["liveEffectUpdates"] + 1, {"before": s0, "after": s1})
        d = pdebug(api, "c1", effects_for("c1")[0]["id"], "saturation", [0.5])
        check("live edit value reached the gpu element", abs((d.get("value") or -1) - 0.3) < 1e-6, d)
        grab(api, 20, os.path.join(WORK, "grabs", "live_20.rgba"))
        after = read_rgba(os.path.join(WORK, "grabs", "live_20.rgba"))
        ad = np.abs(after[..., :3].astype(int) - before[..., :3].astype(int))
        check("live edit changed the picture", ad.mean() > 1.0, {"mean_abs_change": float(ad.mean())})
        # keyframe edit in place
        new_kf = {"kf": [{"t": 0.0, "v": 1.0}, {"t": 3.0, "v": 0.0}]}
        eid = effects_for("c5")[0]["id"]
        api.exec(f"""var p = {P}; p.setClipEffectParams("c5", {json.dumps(eid)},
            {{saturation: {json.dumps(new_kf)}}}, "Keyframes"); return true;""")
        idle(api)
        s2 = stats(api)
        d = pdebug(api, "c5", eid, "saturation", [15.0, 16.5, 18.0])
        vals = d.get("values", [])
        check("live keyframe edit applied in place", s2["fullRebuilds"] == s1["fullRebuilds"]
              and s2["liveEffectUpdates"] == s1["liveEffectUpdates"] + 1
              and len(vals) == 3 and abs(vals[0] - 1.0) < 1e-3 and abs(vals[1] - 0.5) < 1e-3
              and abs(vals[2] - 0.0) < 1e-3, {"values": vals, "stats": s2})
        # disable / enable (set active) in place and result restored
        api.exec(f"""var p = {P}; p.setClipEffectEnabled("c3", {json.dumps(effects_for("c3")[0]["id"])}, false);
            return true;""")
        idle(api)
        grab(api, 225, os.path.join(WORK, "grabs", "off_225.rgba"))
        api.exec(f"""var p = {P}; p.setClipEffectEnabled("c3", {json.dumps(effects_for("c3")[0]["id"])}, true);
            return true;""")
        idle(api)
        grab(api, 225, os.path.join(WORK, "grabs", "on_225.rgba"))
        a = read_rgba(os.path.join(WORK, "grabs", "225.rgba")).astype(int)
        b = read_rgba(os.path.join(WORK, "grabs", "on_225.rgba")).astype(int)
        o = read_rgba(os.path.join(WORK, "grabs", "off_225.rgba")).astype(int)
        check("disable/enable round trip", np.abs(a - b).max() <= 1 and np.abs(a - o).mean() > 1.0,
              {"roundtrip_max": int(np.abs(a - b).max()), "off_vs_on_mean": float(np.abs(a - o).mean())})

    # ---- log sanity
    time.sleep(1)
    if APP_LOG and os.path.exists(APP_LOG):
        text = open(APP_LOG, errors="replace").read()
        bad = [l for l in text.splitlines() if re.search(
            r"not-negotiated|CRITICAL|GL error|GLib-CRITICAL|GStreamer-CRITICAL|failed to compile|GES-CRITICAL|"
            r"ges_effect_new failed|GPU chain unavailable", l)]
        check("no GL/GStreamer errors in app log", not bad, {"lines": bad[:6]})
    check("app alive", api.eval("1+1") == 2)
    print("PASS" if not fails else "FAIL: " + ", ".join(fails), flush=True)
    return 0 if not fails else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
