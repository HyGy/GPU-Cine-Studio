#!/usr/bin/env python3
"""In-app check of the GPU image overlay (gccoverlay, effect type "imageoverlay").
Run through run_app.sh (own Xephyr display, throwaway config, null audio):

    RE_TEST_SCRIPT=tests/render_equiv/test_app_overlay.py \
        [GCS_GPU_EFFECTS=-imageoverlay] [GCS_GL_TIMELINE=0] \
        tests/render_equiv/run_app.sh overlay --expect gpu|wrapped|cpu

--expect gpu      GL mode, GPU chain: every overlay reports path=gpu and
                  gldownloadCount==0; alpha keyframes read back identically
                  going backwards in time; live edits (alpha, location, enable
                  / disable round trip) change the preview.
--expect wrapped  GL mode with GCS_GPU_EFFECTS=-imageoverlay: path=cpu-wrapped
                  (gdkpixbufoverlay between gldownload/glupload).
--expect cpu      CPU timeline mode: path=cpu.

Grabs of the preview canvas are written to $RE_APP_WORK/grabs/<frame>.rgba;
compare the gpu and wrapped runs with tests/render_equiv/compare_overlay.py
(expected: identical, the GPU port is bit-exact on RGBA frames).
Every check prints a JSON line; exit 0 only if all pass.
"""
import json
import os
import re
import struct
import sys
import time
import zlib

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

KF_ALPHA = {"kf": [{"t": 0.0, "v": 0.0}, {"t": 3.0, "v": 1.0}]}
# frames to grab (25 fps slots)
FRAMES = [20, 80, 125, 180, 225, 280, 320, 355]


def write_png(path, w, h, alpha):
    """RGBA/RGB PNG, coloured diagonal stripes, horizontal alpha ramp if alpha."""
    rows = b""
    for y in range(h):
        row = bytearray([0])
        for x in range(w):
            rgb = [(230, 40, 40), (40, 200, 60), (50, 80, 230)][((x + y) // 7) % 3]
            row += bytes(rgb) + (bytes([x * 255 // (w - 1)]) if alpha else b"")
        rows += bytes(row)

    def chunk(t, data):
        c = struct.pack(">I", len(data)) + t + data
        return c + struct.pack(">I", zlib.crc32(t + data) & 0xffffffff)
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6 if alpha else 2, 0, 0, 0))
                + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))


def effects_for(cid, img):
    fx = lambda p: [{"id": f"fx_ov_{cid}", "type": "imageoverlay", "name": "imageoverlay", "enabled": True,
                     "params": p}]
    return {
        # scaled up, global alpha, positive offsets
        "c1": fx({"location": img["a"], "alpha": 0.8, "offset-x": 40, "offset-y": 30,
                  "overlay-width": 400, "overlay-height": 240}),
        # unscaled, negative offsets (relative to the right/bottom edge)
        "c2": fx({"location": img["a"], "offset-x": -30, "offset-y": -20}),
        # animated alpha, relative position, scaled down
        "c3": fx({"location": img["b"], "alpha": KF_ALPHA, "relative-x": 0.25, "relative-y": 0.5,
                  "overlay-width": 150, "overlay-height": 90}),
        # opaque image, absolute positioning (partly outside the frame)
        "c4": fx({"location": img["b"], "positioning-mode": "pixels-absolute", "offset-x": -40,
                  "offset-y": 100}),
    }[cid]


CLIPS = [("c1", "dji.mp4", 0.0, 4.0, "video"), ("c2", "autel.mp4", 4.0, 4.0, "video"),
         ("c3", "sd_untagged.mp4", 8.0, 4.0, "video"), ("c4", "still.png", 12.0, 3.0, "image")]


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


def make_project(d, img):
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
                "effects": json.dumps(effects_for(cid, img)), "clipKind": "", "titleParams": ""}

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
            "projectSettings": {"fileName": "ov.gpucs", "location": d, "name": "ov", "description": "",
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
    path = os.path.join(d, "ov.gpucs")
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


def idle(api):
    wait_until(lambda: api.eval(f"{E}.commitStats().inFlight === false && !{E}.isSeeking()"), 30, "idle")


def pdebug(api, cid, eff, param, times):
    return api.eval(f"{E}.clipEffectParamDebug({json.dumps(cid)}, {json.dumps(eff)}, {json.dumps(param)}, "
                    f"{json.dumps(times)})")


def read_rgba(path):
    import numpy as np
    return np.fromfile(path, np.uint8).reshape(H, W, 4)


def main(argv):
    import numpy as np
    expect = argv[argv.index("--expect") + 1] if "--expect" in argv else "gpu"
    api = GcsApi(timeout=90)
    d = os.path.join(WORK, "proj")
    os.makedirs(d, exist_ok=True)
    img = {"a": os.path.join(d, "ov_alpha.png"), "b": os.path.join(d, "ov_opaque.png"),
           "c": os.path.join(d, "ov_other.png")}
    write_png(img["a"], 200, 120, True)
    write_png(img["b"], 97, 61, False)
    write_png(img["c"], 120, 80, True)
    path, n = make_project(d, img)
    load(api, path, n)
    gl = api.eval(f"{E}.glMode")
    print(json.dumps({"glMode": gl, "expect": expect, "GCS_GPU_EFFECTS": os.environ.get("GCS_GPU_EFFECTS", "")}),
          flush=True)
    check("glMode matches expectation", gl == (expect != "cpu"), {"glMode": gl})

    want = {"gpu": "gpu", "wrapped": "cpu-wrapped", "cpu": "cpu"}[expect]
    for cid, *_ in CLIPS:
        dbg = api.eval(f"{E}.clipEffectsDebug({json.dumps(cid)})")
        ok = bool(dbg) and len(dbg) == 1
        for e in dbg or []:
            ok = ok and e["path"] == want and e["active"] is True \
                and e["gldownloadCount"] == (1 if expect == "wrapped" else 0)
        check(f"overlay chain {cid} path={want}", ok, {"debug": dbg})
    text = open(APP_LOG, errors="replace").read() if APP_LOG else ""
    if expect == "gpu":
        m = re.findall(r"GL-mode GPU effects on: (.*)", text)
        check("imageoverlay GPU enabled in log", bool(m) and "imageoverlay" in m[-1].split("|")[0], {"log": m[-1:]})
    if expect == "cpu":
        bad = [l for l in text.splitlines() if re.search(r"gccoverlay|glupload|glcolorconvert", l)]
        check("CPU mode: no GL element mentioned", not bad, {"lines": bad[:3]})

    os.makedirs(os.path.join(WORK, "grabs"), exist_ok=True)
    for fr in FRAMES:
        grab(api, fr, os.path.join(WORK, "grabs", f"{fr}.rgba"))
    print(json.dumps({"grabbed": FRAMES}), flush=True)

    if True:
        # alpha keyframes read back, forward and backward in time
        times = [8.0, 9.0, 10.5, 8.5, 11.5, 8.0]
        eid = effects_for("c3", img)[0]["id"]
        dd = pdebug(api, "c3", eid, "alpha", times)
        vals = dd.get("values", [])
        exp = [min(max(t - 8.0, 0.0), 3.0) / 3.0 for t in times]
        check("alpha keyframes on gccoverlay (forward/backward)", dd.get("animated") is True
              and len(vals) == len(exp) and all(abs(a - b) < 1e-3 for a, b in zip(vals, exp)),
              {"values": vals, "expected": exp})
        kf_frames = [215, 250, 285, 250, 215]
        outs = []
        for i, fr in enumerate(kf_frames):
            p = os.path.join(WORK, "grabs", f"kf_{i}_{fr}.rgba")
            grab(api, fr, p)
            outs.append(read_rgba(p).astype(int))
        same = np.abs(outs[1] - outs[3]).max() <= 1 and np.abs(outs[0] - outs[4]).max() <= 1
        diff = int(np.abs(outs[0] - outs[2]).max())
        check("animated alpha repeats going backwards, and differs over time", same and diff > 20,
              {"max_diff_215_vs_285": diff})

        # live edits (in place: liveEffectUpdates +1, no rebuild) of c1's overlay
        eid1 = effects_for("c1", img)[0]["id"]
        stats = lambda: api.eval(f"{E}.commitStats()")
        edit = lambda params, label: api.exec(
            f"""var p = {P}; p.setClipEffectParams("c1", {json.dumps(eid1)}, {json.dumps(params)}, "{label}");
            return true;""")
        grabf = lambda name: (grab(api, 20, os.path.join(WORK, "grabs", name + ".rgba")),
                              read_rgba(os.path.join(WORK, "grabs", name + ".rgba")).astype(int))[1]
        cur = read_rgba(os.path.join(WORK, "grabs", "20.rgba")).astype(int)
        for name, params, prop, val in [
                ("alpha", {"alpha": 0.3}, "alpha", 0.3), ("offx", {"offset-x": 120}, "offset-x", 120),
                ("offy", {"offset-y": 90}, "offset-y", 90), ("width", {"overlay-width": 250}, "overlay-width", 250),
                ("height", {"overlay-height": 150}, "overlay-height", 150),
                ("relx", {"relative-x": 0.1}, "relative-x", 0.1),
                ("mode", {"positioning-mode": "pixels-absolute"}, None, None)]:
            s0 = stats()
            edit(params, "Adjust " + name)
            idle(api)
            s1 = stats()
            check(f"live {name} edit applied in place",
                  s1["fullRebuilds"] == s0["fullRebuilds"] and s1["liveEffectUpdates"] == s0["liveEffectUpdates"] + 1,
                  {"before": s0, "after": s1})
            if prop:
                dd = pdebug(api, "c1", eid1, prop, [0.5])
                check(f"live {name} edit reached the element", abs((dd.get("value") or -1) - val) < 1e-6, dd)
            new = grabf("live_" + name)
            ch = np.abs(new[..., :3] - cur[..., :3])
            check(f"live {name} edit changed the picture", ch.max() > 20, {"max": int(ch.max())})
            cur = new
        # keyframed alpha on c1, in place; reads back
        s0 = stats()
        edit({"alpha": {"kf": [{"t": 0.0, "v": 1.0}, {"t": 3.0, "v": 0.0}]}}, "Alpha keyframes")
        idle(api)
        s1 = stats()
        dd = pdebug(api, "c1", eid1, "alpha", [0.0, 1.5, 3.0])
        vals = dd.get("values", [])
        check("live alpha keyframes applied in place",
              s1["fullRebuilds"] == s0["fullRebuilds"] and s1["liveEffectUpdates"] == s0["liveEffectUpdates"] + 1
              and len(vals) == 3 and abs(vals[0] - 1.0) < 1e-3 and abs(vals[1] - 0.5) < 1e-3
              and abs(vals[2]) < 1e-3, {"values": vals, "stats": s1})
        # a location change rebuilds and shows the new image
        before = grabf("before_loc")
        s0 = stats()
        edit({"location": img["c"], "alpha": 1.0}, "Change image")
        idle(api)
        s1 = stats()
        check("location change rebuilds", s1["fullRebuilds"] == s0["fullRebuilds"] + 1, {"before": s0, "after": s1})
        after2 = grabf("live_loc")
        check("image change changed the picture", np.abs(after2[..., :3] - before[..., :3]).max() > 20)
        dbg = api.eval(f"{E}.clipEffectsDebug(\"c1\")")
        check("overlay on the expected path after the rebuild",
              bool(dbg) and dbg[0]["path"] == want and dbg[0]["gldownloadCount"] == (1 if expect == "wrapped" else 0),
              {"debug": dbg})
        # a bad path never reaches the element nor stalls the pipeline
        edit({"location": os.path.join(d, "does_not_exist.png")}, "Bad image")
        idle(api)
        grabf("bad_loc")
        check("bad location: preview still works", api.eval(f"{E}.glMode") == gl)
        # undo / redo of the bad edit and of the image change
        api.exec(f"{P}.undo(); return true;")
        idle(api)
        und = grabf("undo1")
        check("undo restores the image", np.abs(und - after2).max() <= 1, {"max": int(np.abs(und - after2).max())})
        api.exec(f"{P}.undo(); return true;")
        idle(api)
        und2 = grabf("undo2")
        check("second undo restores the previous image", np.abs(und2[..., :3] - before[..., :3]).max() <= 1,
              {"max": int(np.abs(und2[..., :3] - before[..., :3]).max())})
        api.exec(f"{P}.redo(); return true;")
        idle(api)
        red = grabf("redo1")
        check("redo reapplies the image", np.abs(red - after2).max() <= 1, {"max": int(np.abs(red - after2).max())})

        # disable / enable round trip on c2
        eid2 = effects_for("c2", img)[0]["id"]
        api.exec(f"""var p = {P}; p.setClipEffectEnabled("c2", {json.dumps(eid2)}, false); return true;""")
        idle(api)
        grab(api, 125, os.path.join(WORK, "grabs", "off_125.rgba"))
        api.exec(f"""var p = {P}; p.setClipEffectEnabled("c2", {json.dumps(eid2)}, true); return true;""")
        idle(api)
        grab(api, 125, os.path.join(WORK, "grabs", "on_125.rgba"))
        a = read_rgba(os.path.join(WORK, "grabs", "125.rgba")).astype(int)
        b = read_rgba(os.path.join(WORK, "grabs", "on_125.rgba")).astype(int)
        o = read_rgba(os.path.join(WORK, "grabs", "off_125.rgba")).astype(int)
        check("disable/enable round trip", np.abs(a - b).max() <= 1 and np.abs(a - o).max() > 20,
              {"roundtrip_max": int(np.abs(a - b).max()), "off_vs_on_max": int(np.abs(a - o).max())})

    time.sleep(1)
    if APP_LOG and os.path.exists(APP_LOG):
        text = open(APP_LOG, errors="replace").read()
        bad = [l for l in text.splitlines() if re.search(
            r"not-negotiated|CRITICAL|GL error|GLib-CRITICAL|GStreamer-CRITICAL|failed to compile|GES-CRITICAL|"
            r"ges_effect_new failed|GPU chain unavailable|Could not load overlay", l)]
        check("no GL/GStreamer errors in app log", not bad, {"lines": bad[:6]})
    check("app alive", api.eval("1+1") == 2)
    print("PASS" if not fails else "FAIL: " + ", ".join(fails), flush=True)
    return 0 if not fails else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
