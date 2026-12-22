#!/usr/bin/env python3
"""App-level render == preview check (run through run_app.sh, which starts
the app via tests/ui/run_ui_test.sh: own Xephyr display, own config with
autosave off, own API socket, null audio sink).

    test_app_render.py equiv  [--encoders x264enc,nvh264enc,...]
    test_app_render.py stress [--runs 3]

equiv: loads a synthetic silent project (proxies off), grabs preview canvas
frames (TimelineEngine::grabCanvasFrame) and renders it:
  L1  preview grab vs render tap (GCS_RENDER_TAP, RGBA canvas entering the
      GL output converter): max 0 expected (bar max<=1, mean<=0.01, alpha 255)
  L2/L4 x264enc + each requested encoder at 50 Mbit/s, decoded through
      glcolorconvert, vs the preview grab's codec-free 4:2:0 reference:
      PSNR>=45, |mean delta|<0.5 (vs-grab numbers logged; the lossless L2
      runs in the headless matrix, ges_matrix.py)
  L3  colour tags of every output
stress: renders 2 jobs (different backends) while the preview plays and the
timeline is edited, cancels a third one mid-render; repeated --runs times.
Every check prints a JSON line; exit 0 only if all pass.
"""
import json
import os
import subprocess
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
FRAMES = [int(x) for x in os.environ["GCS_RENDER_TAP_FRAMES"].split(",")]
APP_LOG = os.environ.get("GCS_APP_LOG", "")
W, H, FPS = 640, 360, 25
P = "root.timelinePanelRef"
E = "editingWorkspaceLoader.item.timelineEngine"
BACKEND = {"x264enc": "cpu", "nvh264enc": "nvidia", "nvh265enc": "nvidia",
           "vah264enc": "vaapi", "vah265enc": "vaapi"}
CODEC = {"x264enc": "H.264", "nvh264enc": "H.264", "nvh265enc": "H.265 (HEVC)",
         "vah264enc": "H.264", "vah265enc": "H.265 (HEVC)"}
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
        time.sleep(0.02)   # for results outside the app too (files); in the app use api.wait_for()
    raise TimeoutError(what)


def write_overlay_png(path, w=160, h=100):
    """RGBA PNG with a horizontal alpha ramp over coloured diagonal stripes
    (no PIL dependency): the image of c1's imageoverlay effect."""
    import struct
    import zlib
    rows = b""
    for y in range(h):
        row = bytearray([0])
        for x in range(w):
            stripe = ((x + y) // 10) % 3
            rgb = [(230, 40, 40), (40, 200, 60), (50, 80, 230)][stripe]
            row += bytes(rgb) + bytes([x * 255 // (w - 1)])
        rows += bytes(row)

    def chunk(t, data):
        c = struct.pack(">I", len(data)) + t + data
        return c + struct.pack(">I", zlib.crc32(t + data) & 0xffffffff)
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0))
                + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))


def make_project(d):
    os.makedirs(d, exist_ok=True)
    overlay_png = os.path.join(d, "overlay.png")
    write_overlay_png(overlay_png)
    for f in os.listdir(d):
        if ".autosave" in f:
            os.remove(os.path.join(d, f))

    def clip(cid, tr, name, start, dur, off=0.0, effects=""):
        return {"clipId": cid, "trackId": tr, "itemName": name,
                "itemPath": "file://" + os.path.join(MEDIA, name),
                "startTime": start, "durationSeconds": dur, "sourceOffset": off,
                "hasVideo": True, "hasAudio": False, "hasTransition": False,
                "transitionDuration": 0, "transitionType": "", "transitionCutOffset": 0,
                "transitionOriginalBId": "", "transitionOriginalStartB": 0,
                "transitionAudioTrimA": 0, "linkGroupId": "", "linkedClipId": "",
                "isLinked": False, "sourceItemId": "item_" + name, "waveformPath": "",
                "effects": effects, "clipKind": "", "titleParams": ""}

    fx = lambda t, p: json.dumps([{"id": "fx_" + t, "type": t, "name": t, "enabled": True, "params": p}])
    clips = [
        # imageoverlay: gccoverlay in GL mode (upscaled 160x100 -> 200x120 with a
        # global alpha), gdkpixbufoverlay in CPU mode
        clip("c1", "V1", "pic.mp4", 0.0, 4.0, 0.0,
             fx("imageoverlay", {"location": overlay_png, "alpha": 0.8, "offset-x": 40, "offset-y": 30,
                                 "overlay-width": 200, "overlay-height": 120})),
        clip("c2", "V1", "bars.mp4", 4.0, 4.0, 0.0, fx("brightness", {"brightness": 0.6})),
        clip("c3", "V1", "full.mp4", 8.0, 4.0, 0.0, fx("colorbalance", {"saturation": 1.4, "brightness": 0.05})),
        clip("c4", "V1", "rot.mp4", 12.0, 4.0, 0.0, fx("gamma", {"gamma": 1.3})),
    ]
    src = [{"audioChannels": 0, "duration": "00:00:04.00", "id": "item_" + n,
            "metadata": {"duration": "00:00:04.00", "hasAudioStream": False, "frameRate": "25.00 fps",
                         "resolution": "640x360", "videoCodec": "H.264"},
            "name": n, "path": "file://" + os.path.join(MEDIA, n), "type": "video"}
           for n in ("pic.mp4", "bars.mp4", "full.mp4", "rot.mp4")]
    tr = lambda tid, typ: {"trackId": tid, "type": typ, "name": "", "disabled": False, "hidden": False,
                           "muted": False, "volume": 1, "solo": False, "pan": 0, "locked": False}
    proj = {"version": "1.0",
            "projectSettings": {"fileName": "re.gpucs", "location": d, "name": "re", "description": "",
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
                        "pixelsPerSecond": 60, "totalSeconds": 20, "masterVolume": 1,
                        "rippleAllTracks": False},
            "audio": {}, "effects": {}}
    path = os.path.join(d, "re.gpucs")
    with open(path, "w") as f:
        json.dump(common_project.to_timelines(proj), f, indent=2)
    return path, len(clips)


def load(api, path, nclips):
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
    """Accurate seek to the middle of frame n, then wait for that frame."""
    api.exec(f"{E}.seek({(2 * n + 1) * 1000 // (2 * FPS)}); return true;")
    info = {}

    def ok():
        nonlocal info
        j = api.eval(f"{E}.grabCanvasFrame({json.dumps(path)})")
        if not j:
            return False
        info = json.loads(j)
        # A paused accurate seek stamps the frame with the seek position
        # (mid-frame), so match the frame slot, not the exact PTS.
        return info["pts"] * FPS // 1000000000 == n
    wait_until(ok, 20, f"preview frame {n}")
    settle(f"{E}.previewSettled()", 10)   # let a late duplicate settle, then grab again
    ok()
    return info


def jobs_idle(api):
    return api.eval("Backend.renderEngine.activeJobCount === 0 && Backend.renderEngine.queuedJobCount === 0")


def log_tail_since(pos):
    with open(APP_LOG, "r", errors="replace") as f:
        f.seek(pos)
        return f.read()


def log_pos():
    return os.path.getsize(APP_LOG) if APP_LOG and os.path.exists(APP_LOG) else 0


def start_render(api, out, encoder, wait=True):
    settings = {"format": "MKV" if out.endswith(".mkv") else "MP4", "codec": CODEC[encoder],
                "resolution": f"{W}x{H}", "framerate": "25 fps", "bitrate": 50,
                "gpuEncoder": BACKEND[encoder], "quality": "", "projectDir": os.path.dirname(out)}
    js = f"""
        var te = {E};
        var s = {json.dumps(settings)};
        s.canvasWidth = te.canvasWidth; s.canvasHeight = te.canvasHeight; s.glTimeline = te.glMode;
        var clips = root.getTimelineClipsForRender();
        return Backend.renderEngine.startRender({json.dumps(out)}, clips, root.getTimelineDurationForRender(), s);"""
    jid = api.exec(js)
    if wait:
        wait_until(lambda: jobs_idle(api) is True, 600, f"render {out}")
    return jid


def job_result(text, jid):
    if re.search(rf"Render job {jid} finished \(EOS\)", text):
        return "eos"
    m = re.search(rf"Render job {jid} error: (.*)", text)
    return "error: " + m.group(1)[:300] if m else "unknown"


def equiv(api, encoders):
    path, n = make_project(os.path.join(WORK, "proj"))
    load(api, path, n)
    gl = api.eval(f"{E}.glMode")
    print(json.dumps({"glMode": gl}), flush=True)
    grabs = {}
    for fr in FRAMES:
        g = os.path.join(WORK, f"grab_{fr}.rgba")
        grabs[fr] = (g, grab(api, fr, g))

    runs = [("x264enc", "x264enc.mp4")] + [(e, f"{e}.mp4") for e in encoders if e != "x264enc"]
    for enc, name in runs:
        out = os.path.join(WORK, name)
        if os.path.exists(out):
            os.remove(out)
        shutil.rmtree(TAP, ignore_errors=True)
        pos = log_pos()
        jid = start_render(api, out, enc)
        text = log_tail_since(pos)
        res = job_result(text, jid)
        conv = re.findall(r"Render: encodebin (\S+) \S+ (passthrough|ACTIVE)", text)
        check(f"{name} render", res == "eos" and os.path.exists(out),
              {"result": res, "encodebin": conv, "mode": re.findall(r"timeline mode: (\w+)", text)})
        if res != "eos":
            continue
        check(f"{name} no second conversion", all(s == "passthrough" for e, s in conv if "convert" in e),
              {"encodebin": conv})
        dec = out + ".rgba"
        compare.decode(out, W, H, dec)
        for fr in FRAMES:
            g = compare.load(grabs[fr][0], W, H)
            tapf = os.path.join(TAP, f"render_{fr}.rgba")
            if os.path.exists(tapf):
                s = compare.stats(g, compare.load(tapf, W, H))
                check(f"L1 {enc} frame {fr}", s["max"] <= 1 and max(s["mean_abs"]) <= 0.01
                      and s["alpha_min_a"] == 255 and s["alpha_min_b"] == 255, s)
            else:
                check(f"L1 {enc} frame {fr}", False, {"error": "no tap frame"})
            b = compare.load(dec, W, H, fr)
            r = compare.stats(ref420(grabs[fr][0]), b)
            check(f"L2/L4 {enc} frame {fr}", r["psnr"] >= 45 and max(abs(x) for x in r["mean_delta"]) < 0.5,
                  {"vs_ref420_of_preview": r, "vs_preview": compare.stats(g, b)})
        os.remove(dec)
        t = compare.tags(out)
        ff = t.get("ffprobe", {})
        if name.startswith("va"):
            # the stream itself must carry the colour description, not only the MP4 box (patches/va-enc-colorimetry.patch)
            codec = "h264" if "264" in name else "hevc"
            es = out + "." + codec
            subprocess.run(["ffmpeg", "-v", "error", "-y", "-i", out, "-map", "0:v:0", "-c", "copy",
                            "-bsf:v", codec + "_mp4toannexb", "-f", codec, es], check=False)
            bare = subprocess.run(["ffprobe", "-v", "error", "-show_entries", "stream=color_range,color_space,color_transfer,color_primaries",
                                   "-of", "default=nw=1:nk=1", es], capture_output=True, text=True).stdout.split()
            check(f"L3 {name} stream carries its colour description", bare == ["tv", "bt709", "bt709", "bt709"], {"stream": bare})
        check(f"L3 {name} tags", ff.get("color_space") == "bt709" and ff.get("color_range") == "tv"
              and ff.get("color_primaries") == "bt709", t)


def ref420(src):
    """Preview frame through the render's GL RGBA->I420 bt709 conversion and
    back, no codec (what a perfect encoder gives; see ges_matrix.py)."""
    import subprocess
    out = src + ".ref420"
    if not os.path.exists(out):
        subprocess.run(["gst-launch-1.0", "-q", "filesrc", f"location={src}", "!", "rawvideoparse",
                        "format=rgba", f"width={W}", f"height={H}", "framerate=25/1", "!", "glupload", "!",
                        "glcolorconvert", "!", "video/x-raw(memory:GLMemory),format=I420,colorimetry=bt709",
                        "!", "glcolorconvert", "!", "video/x-raw(memory:GLMemory),format=RGBA", "!",
                        "gldownload", "!", "filesink", f"location={out}"], check=True)
    return compare.load(out, W, H)


def vram(pid):
    # Optional: only where nvidia-smi exists (never required).
    if not shutil.which("nvidia-smi"):
        return None
    import subprocess
    out = subprocess.run(["nvidia-smi", "--query-compute-apps=pid,used_memory", "--format=csv,noheader,nounits"],
                         capture_output=True, text=True).stdout
    tot = 0
    for line in out.splitlines():
        p, m = [x.strip() for x in line.split(",")]
        if p == str(pid):
            tot += int(m)
    return tot


def stress(api, runs):
    path, n = make_project(os.path.join(WORK, "proj"))
    load(api, path, n)
    encs = ["x264enc"] + [e for e in ("vah264enc", "nvh264enc") if
                          __import__("subprocess").run(["gst-inspect-1.0", "--exists", e]).returncode == 0]
    pid = api.call("ping")["pid"]
    for r in range(runs):
        pos = log_pos()
        api.exec(f"{E}.play(); return true;")
        outs = [os.path.join(WORK, f"stress{r}_{i}.mp4") for i in range(2)]
        for o in outs:
            if os.path.exists(o):
                os.remove(o)
        j1 = start_render(api, outs[0], encs[0], wait=False)
        j2 = start_render(api, outs[1], encs[-1], wait=False)
        time.sleep(1.0)
        # Edits while rendering: effect param change + move a clip and back.
        api.exec(f"""var p = {P};
            p.setClipEffectParams("c2", "fx_brightness", {{brightness: 0.4}}, "Adjust Brightness");
            p.setClipEffectEnabled("c4", "fx_gamma", false);
            return true;""")
        time.sleep(0.5)
        api.exec(f"{E}.pause(); {E}.seek(2000); {E}.play(); return true;")
        wait_until(lambda: jobs_idle(api) is True, 600, "stress renders")
        # third job, cancelled mid-render
        o3 = os.path.join(WORK, f"stress{r}_cancel.mp4")
        j3 = start_render(api, o3, encs[0], wait=False)
        time.sleep(1.5)
        api.exec(f"Backend.renderEngine.cancelJob({j3}); return true;")
        wait_until(lambda: jobs_idle(api) is True, 60, "cancel")
        api.exec(f"{E}.pause(); return true;")
        time.sleep(1)
        alive = api.eval("1+1") == 2
        text = log_tail_since(pos)
        bad = [l for l in text.splitlines() if re.search(
            r"not-negotiated|CRITICAL|GL error|GLib-CRITICAL|GStreamer-CRITICAL|error:", l)]
        res = [job_result(text, j) for j in (j1, j2)]
        valid = all(os.path.exists(o) and compare.decode(o, W, H, o + ".rgba") >= 390 for o in outs)
        for o in outs:
            if os.path.exists(o + ".rgba"):
                os.remove(o + ".rgba")
        check(f"stress run {r + 1}", alive and res == ["eos", "eos"] and not bad and valid,
              {"results": res, "encoders": [encs[0], encs[-1]], "bad_log_lines": bad[:5],
               "cancel_logged": f"Render job {j3}" in text, "vram_mib": vram(pid)})


def main(argv):
    api = GcsApi(timeout=60)
    mode = argv[1] if len(argv) > 1 else "equiv"
    if mode == "equiv":
        encs = []
        if "--encoders" in argv:
            encs = [e for e in argv[argv.index("--encoders") + 1].split(",") if e]
        equiv(api, encs)
    elif mode == "stress":
        runs = int(argv[argv.index("--runs") + 1]) if "--runs" in argv else 3
        stress(api, runs)
    print("PASS" if not fails else "FAIL: " + ", ".join(fails), flush=True)
    return 0 if not fails else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
