#!/usr/bin/env python3
"""App-level wipe transition checks (GPU wipes in GL mode). Run through
run_app.sh with RE_TEST_SCRIPT=.../test_app_wipe.py (own Xephyr display,
own config, null audio sink):

    test_app_wipe.py probe  NICK[,NICK...]   preview grabs + render taps inside the transition
    test_app_wipe.py params [NICK]           wipe softness/direction edited in place (S6)
    test_app_wipe.py live   [NICK]           seek/scrub/step/play across the transition, change the
                                             transition type in place (fade->wipe->wipe) and undo

Project: pic.mp4 [0,4) and bars.mp4 [2.4,6.4) on V1, transition 1.6 s = frames 60..99 at 25 fps
(frame 60 = position 1 of B's wipe, 99 = last transition frame, 100 = B alone).

probe: for every nick, the preview canvas frames (TimelineEngine::grabCanvasFrame) and the render
tap frames (GCS_RENDER_TAP) must agree (max <= 1: preview == export), the transition must really
be that shape (class map), and the frames are stored under $RE_WIPE_OUT/<nick>/ so two app builds
(old/new GStreamer) can be compared (compare_wipe_dirs.py). The app log is scanned for "cannot be
turned into a wipe" (GES refusing fade -> wipe on a GL transition).
"""
import json
import os
import re
import shutil
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.append(os.path.join(HERE, "..", "ui"))  # after stdlib: tests/ui has an inspect.py
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, ".."))
from gcs_api import GcsApi, settle  # noqa: E402
import compare  # noqa: E402
import common_project  # noqa: E402

WORK = os.environ["RE_APP_WORK"]
MEDIA = os.environ["RE_MEDIA"]
TAP = os.environ["GCS_RENDER_TAP"]
OUT = os.environ.get("RE_WIPE_OUT", os.path.join(WORK, "wipeout"))
APP_LOG = os.environ.get("GCS_APP_LOG", "")
W, H, FPS = 640, 360, 25
P = "root.timelinePanelRef"
E = "editingWorkspaceLoader.item.timelineEngine"
TAPFRAMES = [int(x) for x in os.environ["GCS_RENDER_TAP_FRAMES"].split(",")]
fails = []


def check(name, cond, info):
    info = dict(info, check=name, ok=bool(cond))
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


def clip(d, cid, name, start, dur, **kw):
    c = {"clipId": cid, "trackId": "V1", "itemName": name,
         "itemPath": "file://" + os.path.join(MEDIA, name),
         "startTime": start, "durationSeconds": dur, "sourceOffset": 0.0,
         "hasVideo": True, "hasAudio": False, "hasTransition": False,
         "transitionDuration": 0, "transitionType": "", "transitionCutOffset": 0,
         "transitionOriginalBId": "", "transitionOriginalStartB": 0,
         "transitionAudioTrimA": 0, "linkGroupId": "", "linkedClipId": "",
         "isLinked": False, "sourceItemId": "item_" + name, "waveformPath": "",
         "effects": "", "clipKind": "", "titleParams": ""}
    c.update(kw)
    return c


def make_project(d, nick, tag, b_name="bars.mp4"):
    os.makedirs(d, exist_ok=True)
    tr = dict(hasTransition=True, transitionDuration=1.6, transitionType=nick,
              transitionCutOffset=0.8, transitionOriginalBId="b1", transitionOriginalStartB=3.2)
    clips = [clip(d, "a1", "pic.mp4", 0.0, 4.0, **tr), clip(d, "b1", b_name, 2.4, 4.0)]
    names = sorted({"pic.mp4", b_name})
    src = [{"audioChannels": 0, "duration": "00:00:04.00", "id": "item_" + n,
            "metadata": {"duration": "00:00:04.00", "hasAudioStream": False, "frameRate": "25.00 fps",
                         "resolution": "640x360", "videoCodec": "H.264"},
            "name": n, "path": "file://" + os.path.join(MEDIA, n), "type": "video"} for n in names]
    tk = lambda tid, typ: {"trackId": tid, "type": typ, "name": "", "disabled": False, "hidden": False,
                           "muted": False, "volume": 1, "solo": False, "pan": 0, "locked": False}
    proj = {"version": "1.0",
            "projectSettings": {"fileName": tag + ".gpucs", "location": d, "name": tag, "description": "",
                                "profile": {"width": W, "height": H, "fps": "25.00"},
                                "videoTracks": 1, "audioTracks": 1,
                                "thumbnails": {"video": False, "audio": False}, "decoder": "auto",
                                "proxy": {"enabled": False, "targetResolution": "960x540",
                                          "activeResolution": "Original (no proxy)", "format": "h264_intra",
                                          "pauseDuringPlayback": False, "computeDevice": ""},
                                "clipFitting": {"scaling": "fit", "anchorH": "center", "anchorV": "center"},
                                "renderQuality": {}, "currentWorkspace": "Editing"},
            "projectBin": {"sourceFiles": src},
            "editing": {"clips": clips, "tracks": [tk("V1", "video"), tk("A1", "audio")],
                        "pixelsPerSecond": 60, "totalSeconds": 20, "masterVolume": 1,
                        "rippleAllTracks": False},
            "audio": {}, "effects": {}}
    path = os.path.join(d, tag + ".gpucs")
    with open(path, "w") as f:
        json.dump(common_project.to_timelines(proj), f, indent=2)
    return path, len(clips)


def load(api, path, nclips, first):
    if first:
        wait_until(lambda: api.eval(f"!!(editingWorkspaceLoader.item && {P})") is True, 60, "workspace")
    api.exec(f"root.loadProject({json.dumps(path)}); return true;")
    wait_until(lambda: api.eval(f"!!(root.isProjectOpen && {P} && !loadingDialog.visible"
                                f" && {P}.clipsModel.count === {nclips})") is True, 60, "project load")
    if api.eval("root.currentWorkspace") != "Editing":
        api.exec('root.currentWorkspace = "Editing"; return true;')
    api.exec("root.autosaveEnabled = false; return true;")
    wait_until(lambda: api.eval(f"{E}.canvasWidth") == W, 60, "timeline built")
    settle(f"{E}.previewSettled()", 10)


def grab(api, n, path):
    """Accurate seek to the START of frame n (PTS n/25 s, the same time the
    render evaluates the transition at - a mid-frame seek would sit half a
    frame, 20 ms, further into the transition), then wait for that frame."""
    api.exec(f"{E}.seek({n * 1000 // FPS}); return true;")
    info = {}

    def ok():
        nonlocal info
        j = api.eval(f"{E}.grabCanvasFrame({json.dumps(path)})")
        if not j:
            return False
        info = json.loads(j)
        return info["pts"] * FPS // 1000000000 == n
    wait_until(ok, 20, f"preview frame {n}")
    settle(f"{E}.previewSettled()", 10)
    ok()
    return info


def jobs_idle(api):
    return api.eval("Backend.renderEngine.activeJobCount === 0 && Backend.renderEngine.queuedJobCount === 0")


def log_pos():
    return os.path.getsize(APP_LOG) if APP_LOG and os.path.exists(APP_LOG) else 0


def log_since(pos):
    with open(APP_LOG, "r", errors="replace") as f:
        f.seek(pos)
        return f.read()


def render(api, out):
    settings = {"format": "MKV", "codec": "H.264", "resolution": f"{W}x{H}", "framerate": "25 fps",
                "bitrate": 50, "gpuEncoder": "cpu", "quality": "", "projectDir": os.path.dirname(out)}
    js = f"""
        var te = {E};
        var s = {json.dumps(settings)};
        s.canvasWidth = te.canvasWidth; s.canvasHeight = te.canvasHeight; s.glTimeline = te.glMode;
        var clips = root.getTimelineClipsForRender();
        return Backend.renderEngine.startRender({json.dumps(out)}, clips, root.getTimelineDurationForRender(), s);"""
    jid = api.exec(js)
    wait_until(lambda: jobs_idle(api) is True, 600, f"render {out}")
    return jid


def refusals(text):
    return len(re.findall(r"cannot be turned into a wipe", text))


# ------------------------------------------------------------ class maps
_REF = {}


def refs():
    """Reference frames of the two sources for frame 80 (A at 3.2 s, B at 0.8 s)."""
    import subprocess
    import numpy as np
    if not _REF:
        for key, src, n in (("A", "pic.mp4", 80), ("B", "bars.mp4", 20)):
            out = os.path.join(WORK, f"ref{key}.rgba")
            subprocess.run(["ffmpeg", "-v", "error", "-y", "-i", os.path.join(MEDIA, src), "-vf",
                            f"select=eq(n\\,{n}),scale=in_range=tv:in_color_matrix=bt709", "-frames:v", "1",
                            "-f", "rawvideo", "-pix_fmt", "rgba", out], check=True)
            _REF[key] = np.fromfile(out, np.uint8).reshape(H, W, 4).astype(int)
    return _REF["A"], _REF["B"]


def classify(frame_path, frame_no=80):
    """Fractions of pixels that look like A / B / neither, for frame 80."""
    import numpy as np
    A, B = refs()
    X = np.fromfile(frame_path, np.uint8).reshape(H, W, 4).astype(int)
    da = np.abs(X[..., :3] - A[..., :3]).sum(2)
    db = np.abs(X[..., :3] - B[..., :3]).sum(2)
    a = (da < 24) & (db >= 24)
    b = (db < 24) & (da >= 24)
    return {"A": round(float(a.mean()), 3), "B": round(float(b.mean()), 3),
            "mix": round(float((~a & ~b).mean()), 3)}


# ------------------------------------------------------------------- probe
def probe(api, nicks):
    first = True
    for nick in nicks:
        d = os.path.join(WORK, "proj_" + nick)
        path, n = make_project(d, nick, "w_" + nick.replace("-", "_"))
        pos = log_pos()
        load(api, path, n, first)
        first = False
        gl = api.eval(f"{E}.glMode")
        odir = os.path.join(OUT, nick)
        shutil.rmtree(odir, ignore_errors=True)
        os.makedirs(odir)
        grabs = {}
        for fr in TAPFRAMES:
            g = os.path.join(odir, f"grab_{fr}.rgba")
            grab(api, fr, g)
            grabs[fr] = g
        out = os.path.join(WORK, f"{nick}.mkv")
        if os.path.exists(out):
            os.remove(out)
        shutil.rmtree(TAP, ignore_errors=True)
        jid = render(api, out)
        text = log_since(pos)
        res = "eos" if re.search(rf"Render job {jid} finished \(EOS\)", text) else "error"
        check(f"{nick} render", res == "eos", {"glMode": gl})
        worst = 0
        for fr in TAPFRAMES:
            tapf = os.path.join(TAP, f"render_{fr}.rgba")
            if not os.path.exists(tapf):
                check(f"{nick} frame {fr} tap", False, {})
                continue
            shutil.copy(tapf, os.path.join(odir, f"tap_{fr}.rgba"))
            s = compare.stats(compare.load(grabs[fr], W, H), compare.load(tapf, W, H))
            worst = max(worst, s["max"])
        check(f"{nick} preview == export (max over frames)", worst <= 1, {"max": worst})
        check(f"{nick} no GES refusal", refusals(text) == 0, {"refusals": refusals(text)})
        cm = classify(grabs[80])
        print(json.dumps({"nick": nick, "frame80_classes": cm}), flush=True)
        if nick not in ("crossfade", "dissolve"):
            check(f"{nick} is a wipe at frame 80", cm["mix"] < 0.2 and cm["A"] > 0.1 and cm["B"] > 0.1, cm)
        else:
            check(f"{nick} is a dissolve at frame 80", cm["mix"] > 0.9, cm)


# -------------------------------------------------------------------- live
def maxdiff(a, b):
    return compare.stats(compare.load(a, W, H), compare.load(b, W, H))["max"]


def live(api, nick):
    d = os.path.join(WORK, "proj_live")
    path, n = make_project(d, "crossfade", "w_live")
    pos0 = log_pos()
    load(api, path, n, True)
    gl = api.eval(f"{E}.glMode")
    odir = os.path.join(WORK, "live")
    os.makedirs(odir, exist_ok=True)
    frames = [58, 59, 60, 61, 62, 70, 80, 90, 98, 99, 100, 101]

    def pass_grabs(tag, order):
        r = {}
        for fr in order:
            g = os.path.join(odir, f"{tag}_{fr}.rgba")
            grab(api, fr, g)
            r[fr] = g
        return r

    # 1. dissolve: sequential, then reversed scrub, must be identical
    a = pass_grabs("dissolve_fwd", frames)
    b = pass_grabs("dissolve_rev", list(reversed(frames)))
    check("dissolve scrub fwd == rev", all(maxdiff(a[f], b[f]) == 0 for f in frames),
          {"max": max(maxdiff(a[f], b[f]) for f in frames)})
    base80 = a[80]

    # 2. in-place type change fade -> wipe -> wipe (full rebuild in the app), then undo x2
    snapshots = {}
    for t in (nick, "clock-cw12" if nick != "clock-cw12" else "bar-wipe-tb"):
        pos = log_pos()
        api.exec(f'{P}.setTransitionTypeById("a1", "{t}"); return true;')
        wait_until(lambda: api.eval(f"{E}.canvasWidth") == W, 30, "rebuild")
        settle(f"{E}.previewSettled()", 10)
        g = os.path.join(odir, f"type_{t}_80.rgba")
        grab(api, 80, g)
        snapshots[t] = g
        text = log_since(pos)
        check(f"type -> {t}: no refusal", refusals(text) == 0, {"refusals": refusals(text)})
        cm = classify(g)
        check(f"type -> {t}: frame 80 is a wipe", cm["mix"] < 0.2 and cm["A"] > 0.1 and cm["B"] > 0.1, cm)
    check("two wipe shapes differ at frame 80", maxdiff(*snapshots.values()) > 100, {})
    for i in range(2):
        api.exec(f"{P}.undo(); return true;")
        wait_until(lambda: api.eval(f"{E}.canvasWidth") == W, 30, "rebuild")
        settle(f"{E}.previewSettled()", 10)
    g = os.path.join(odir, "after_undo_80.rgba")
    grab(api, 80, g)
    check("undo x2 returns the dissolve frame exactly", maxdiff(g, base80) == 0, {"max": maxdiff(g, base80)})

    # 3. play across the transition: pipeline survives, no errors
    pos = log_pos()
    api.exec(f"{E}.seek(2000); return true;")
    settle(f"{E}.previewSettled()", 10)
    api.exec(f"{E}.play(); return true;")
    time.sleep(3.5)
    api.exec(f"{E}.pause(); return true;")
    settle(f"{E}.previewSettled()", 10)
    text = log_since(pos)
    bad = [l for l in text.splitlines() if re.search(r"GStreamer.*(ERROR|CRITICAL)|critical|segfault|Internal data stream", l, re.I)]
    check("play across the transition: no errors", not bad, {"lines": bad[:5]})
    check("app alive", api.eval("1+1") == 2, {})
    gl_errors = len(re.findall(r"GL error|gldebug", text))
    print(json.dumps({"glMode": gl, "gl_error_lines": gl_errors}), flush=True)


def tap_vs_grab(api, odir, tag, frames):
    """Export the current timeline and compare the taps with the preview
    frames grabbed at the same positions (max over frames)."""
    pos = log_pos()
    grabs = {}
    for fr in frames:
        g = os.path.join(odir, f"{tag}_grab_{fr}.rgba")
        grab(api, fr, g)
        grabs[fr] = g
    out = os.path.join(WORK, f"{tag}.mkv")
    if os.path.exists(out):
        os.remove(out)
    shutil.rmtree(TAP, ignore_errors=True)
    jid = render(api, out)
    text = log_since(pos)
    ok = re.search(rf"Render job {jid} finished \(EOS\)", text) is not None
    worst = 0
    for fr in frames:
        tapf = os.path.join(TAP, f"render_{fr}.rgba")
        if not os.path.exists(tapf):
            return False, 999
        worst = max(worst, compare.stats(compare.load(grabs[fr], W, H), compare.load(tapf, W, H))["max"])
    return ok, worst


def params(api, nick):
    """S6: wipe softness (border) and direction (invert) edited in place."""
    d = os.path.join(WORK, "proj_params")
    path, n = make_project(d, nick, "w_params")
    load(api, path, n, True)
    odir = os.path.join(WORK, "params")
    os.makedirs(odir, exist_ok=True)

    def edge(g):
        return classify(g)

    def set_params(border, invert):
        pos = log_pos()
        api.exec(f'{P}.setTransitionParamsById("a1", {border}, {"true" if invert else "false"}); return true;')
        settle(f"{E}.previewSettled()", 10)
        return log_since(pos)

    base = os.path.join(odir, "base_80.rgba")
    grab(api, 80, base)
    cm0 = edge(base)
    check("hard wipe at frame 80", cm0["mix"] < 0.05 and cm0["A"] > 0.1 and cm0["B"] > 0.1, cm0)

    # softness: live (no rebuild), the edge gets wider
    text = set_params(20000, False)
    check("softness: live update, no rebuild", "live transition update" in text
          and "before teardown" not in text and "full rebuild" not in text, {"log": [l for l in text.splitlines() if "setClips" in l][:6]})
    soft = os.path.join(odir, "soft_80.rgba")
    grab(api, 80, soft)
    cm1 = edge(soft)
    check("softness widens the edge", cm1["mix"] > cm0["mix"] + 0.05, {"hard": cm0, "soft": cm1})
    ok, worst = tap_vs_grab(api, odir, "soft", [70, 80, 90])
    check("soft wipe: preview == export", ok and worst <= 1, {"max": worst})

    # direction: live, the picture changes (A/B sides swap)
    text = set_params(20000, True)
    check("invert: live update, no rebuild", "live transition update" in text
          and "before teardown" not in text and "full rebuild" not in text, {})
    inv = os.path.join(odir, "inv_80.rgba")
    grab(api, 80, inv)
    check("invert changes the picture", maxdiff(inv, soft) > 100, {"max": maxdiff(inv, soft)})
    ok, worst = tap_vs_grab(api, odir, "inv", [70, 80, 90])
    check("inverted wipe: preview == export", ok and worst <= 1, {"max": worst})

    # undo x2 -> back to the hard, normal wipe, exactly
    for i in range(2):
        api.exec(f"{P}.undo(); return true;")
        settle(f"{E}.previewSettled()", 10)
    g = os.path.join(odir, "undo_80.rgba")
    grab(api, 80, g)
    check("undo x2 returns the hard wipe exactly", maxdiff(g, base) == 0, {"max": maxdiff(g, base)})
    # redo x2 -> soft inverted again, same pixels as before
    for i in range(2):
        api.exec(f"{P}.redo(); return true;")
        settle(f"{E}.previewSettled()", 10)
    g = os.path.join(odir, "redo_80.rgba")
    grab(api, 80, g)
    check("redo x2 returns the soft inverted wipe", maxdiff(g, inv) == 0, {"max": maxdiff(g, inv)})

    # persistence: save, reload, same values
    api.exec("return root.saveProject();")
    settle(f"{E}.previewSettled()", 10)
    load(api, path, n, False)
    info = api.eval(f'JSON.stringify({P}.transitionInfo("a1"))')
    ti = json.loads(info) if info else {}
    check("border/invert survive save + reload", ti.get("border") == 20000 and ti.get("invert") is True, ti)
    g = os.path.join(odir, "reload_80.rgba")
    grab(api, 80, g)
    check("reloaded project renders the same frame", maxdiff(g, inv) == 0, {"max": maxdiff(g, inv)})

    # a dissolve ignores them; switching the type back to a dissolve is a plain dissolve
    api.exec(f'{P}.setTransitionTypeById("a1", "crossfade"); return true;')
    wait_until(lambda: api.eval(f"{E}.canvasWidth") == W, 30, "rebuild")
    settle(f"{E}.previewSettled()", 10)
    g = os.path.join(odir, "dissolve_80.rgba")
    grab(api, 80, g)
    cm = classify(g)
    check("type -> dissolve: still a pure dissolve", cm["mix"] > 0.9, cm)
    check("app alive", api.eval("1+1") == 2, {})


def main():
    api = GcsApi()
    cmd = sys.argv[1] if len(sys.argv) > 1 else "probe"
    if cmd == "probe":
        probe(api, sys.argv[2].split(",") if len(sys.argv) > 2 else ["crossfade", "bar-wipe-lr", "clock-cw12"])
    elif cmd == "params":
        params(api, sys.argv[2] if len(sys.argv) > 2 else "bar-wipe-lr")
    elif cmd == "live":
        live(api, sys.argv[2] if len(sys.argv) > 2 else "bar-wipe-lr")
    else:
        print(__doc__)
        return 2
    print("PASS" if not fails else "FAIL: " + ", ".join(fails))
    return 0 if not fails else 1


if __name__ == "__main__":
    sys.exit(main())
