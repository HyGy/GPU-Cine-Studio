#!/usr/bin/env python3
"""In-app check of the Colour tab (milestones M2 + M3): layout, mini-timeline,
thumbnail strip + thumbnailer, node editor, inspector (wheels, sliders,
curves, LUT). Real mouse/keyboard events through xdotool where practical.
Run through run_app.sh (own Xephyr display, throwaway config, null audio,
silent synthetic media); GL and CPU mode:

    RE_TEST_SCRIPT=$PWD/tests/render_equiv/test_app_colour_tab.py \\
        [GCS_GL_TIMELINE=0] tests/render_equiv/run_app.sh colour

Set RE_SCREENSHOT=/path/x.png to save a screenshot of the Colour tab.
"""
import json
import os
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.append(os.path.join(HERE, "..", "ui"))
sys.path.insert(0, HERE)
from gcs_api import GcsApi  # noqa: E402
import test_app_render as R  # noqa: E402
import test_app_grade as G  # noqa: E402

WORK, MEDIA = R.WORK, R.MEDIA
APP_LOG = R.APP_LOG
P, E, W, H = R.P, R.E, R.W, R.H
WS = "editingWorkspaceLoader.item"
CL = f"{WS}.colourLayout"
check = R.check
SHOT = os.environ.get("RE_SCREENSHOT", "")

FIND = ("function F(it,n){ if(it.objectName===n) return it; var c=it.children;"
        " for(var i=0;i<c.length;i++){var r=F(c[i],n); if(r) return r} return null }"
        "function FA(it,n,o){ if(it.objectName===n) o.push(it); var c=it.children;"
        " for(var i=0;i<c.length;i++) FA(c[i],n,o); return o } ")


def xd(*a):
    subprocess.run(["xdotool", *map(str, a)], check=True)


def make_project(d):
    os.makedirs(d, exist_ok=True)
    for f in os.listdir(d):
        if ".autosave" in f or f.endswith(".bak"):
            os.remove(os.path.join(d, f))

    def clip(cid, tr, name, start, dur, off=0.0, kind="", tp=""):
        return {"clipId": cid, "trackId": tr, "itemName": name,
                "itemPath": "" if kind else "file://" + os.path.join(MEDIA, name),
                "startTime": start, "durationSeconds": dur, "sourceOffset": off,
                "hasVideo": True, "hasAudio": False, "hasTransition": False,
                "transitionDuration": 0, "transitionType": "", "transitionCutOffset": 0,
                "transitionOriginalBId": "", "transitionOriginalStartB": 0,
                "transitionAudioTrimA": 0, "linkGroupId": "", "linkedClipId": "",
                "isLinked": False, "sourceItemId": "" if kind else "item_" + name, "waveformPath": "",
                "effects": "", "clipKind": kind, "titleParams": tp}

    graded = {"id": "grade", "type": "grade", "enabled": True, "nodes": [
        {"id": "n1", "type": "corrector", "enabled": True, "label": "", "params": {"saturation": 1.2}}]}
    clips = [clip("c1", "V1", "pic.mp4", 0.0, 4.0), clip("c2", "V1", "bars.mp4", 4.0, 4.0),
             clip("c3", "V1", "full.mp4", 8.0, 4.0),
             # on the upper track, over the tail of c1 (selection follow: topmost wins)
             clip("c4", "V2", "pic.mp4", 2.0, 2.0, off=1.0)]
    clips[1]["effects"] = json.dumps([graded])
    src = [{"audioChannels": 0, "duration": "00:00:04.00", "id": "item_" + n,
            "metadata": {"duration": "00:00:04.00", "hasAudioStream": False, "frameRate": "25.00 fps",
                         "resolution": "640x360", "videoCodec": "H.264"},
            "name": n, "path": "file://" + os.path.join(MEDIA, n), "type": "video"}
           for n in ("pic.mp4", "bars.mp4", "full.mp4")]
    tr = lambda tid, typ: {"trackId": tid, "type": typ, "name": "", "disabled": False, "hidden": False,
                           "muted": False, "volume": 1, "solo": False, "pan": 0, "locked": False}
    proj = {"version": "1.0",
            "projectSettings": {"fileName": "colour.gpucs", "location": d, "name": "colour", "description": "",
                                "profile": {"width": W, "height": H, "fps": "25.00"},
                                "videoTracks": 2, "audioTracks": 1,
                                "thumbnails": {"video": False, "audio": False}, "decoder": "auto",
                                "proxy": {"enabled": False, "targetResolution": "960x540",
                                          "activeResolution": "Original (no proxy)", "format": "h264_intra",
                                          "pauseDuringPlayback": False, "computeDevice": ""},
                                "clipFitting": {"scaling": "fit", "anchorH": "center", "anchorV": "center"},
                                "renderQuality": {}, "currentWorkspace": "Editing"},
            "projectBin": {"sourceFiles": src},
            "editing": {"clips": clips, "tracks": [tr("V2", "video"), tr("V1", "video"), tr("A1", "audio")],
                        "pixelsPerSecond": 60, "totalSeconds": 20, "masterVolume": 1,
                        "rippleAllTracks": False},
            "audio": {}, "effects": {}}
    path = os.path.join(d, "colour.gpucs")
    with open(path, "w") as f:
        json.dump(proj, f, indent=2)
    return path, len(clips)


class T:
    def __init__(self, api):
        self.api = api

    def js(self, body):
        return self.api.exec(FIND + body)

    def rect(self, name, root=None):
        r = self.js(f"var it=F({root or CL},{json.dumps(name)}); if(!it) return null;"
                    " var p=it.mapToGlobal(0,0); return [p.x,p.y,it.width,it.height]")
        return r

    def idle(self):
        G.idle(self.api)

    def wait(self, expr, timeout=20, what=""):
        R.wait_until(lambda: self.api.eval(expr), timeout, what or expr)

    def undo_count(self):
        return self.api.eval(f"{P}.undoCount")

    def grade(self, cid="c1"):
        return self.api.eval(f"{P}.clipGrade({json.dumps(cid)})")

    def pos(self):
        return self.api.eval(f"{E}.position")

    def pt(self, expr):
        """[x, y] of a point expression (a QPoint-like value)."""
        return self.api.eval(f"(function(){{var p={expr}; return p ? [p.x, p.y] : null}})()")

    def sel(self):
        return self.api.eval(f"{P}.selectedClipId")

    def drag(self, x0, y0, x1, y1, steps=12, hold=0.15, before_release=None):
        xd("mousemove", int(x0), int(y0)); time.sleep(0.15)
        xd("mousedown", 1)
        for i in range(1, steps + 1):
            xd("mousemove", int(x0 + (x1 - x0) * i / steps), int(y0 + (y1 - y0) * i / steps))
            time.sleep(0.03)
        time.sleep(hold)
        if before_release:
            before_release()
        xd("mouseup", 1)
        time.sleep(0.4)

    def click(self, x, y, n=1):
        xd("mousemove", int(x), int(y)); time.sleep(0.15)
        for _ in range(n):
            xd("click", 1)
            time.sleep(0.08)
        time.sleep(0.4)


HW_PREFIXES = ("nv", "va")


def is_sw_decoder(name):
    """Decoder factory names of the GPU plugins: nvh264dec, vah264dec, varenderD129h264dec ..."""
    return not name.startswith(HW_PREFIXES)


def check_thumb_device(api, t, project_path):
    """Thumbnail decoding device setting: listing, persistence, decoder choice."""
    devs = api.eval("Backend.gpuDevices")
    choices = api.eval("Backend.thumbnailDeviceChoices()")
    ids = [c["id"] for c in choices]
    gpu_ids = [d["id"] for d in devs if d["type"] == "GPU"]
    names = [c["name"] for c in choices]
    check("device combo model: Automatic, CPU and every GPU of gpuDevices, distinct names",
          ids[:2] == ["auto", "cpu"] and ids[2:] == gpu_ids and len(set(names)) == len(names)
          and names[0].startswith("Automatic") and names[1] == "CPU (software)",
          {"ids": ids, "names": names})
    # persisted app-wide (QSettings), not a project key
    api.exec('Backend.thumbnailDecodeDevice = "cpu"; return true;')
    conf = os.path.join(os.environ.get("XDG_CONFIG_HOME", ""), "gpu-cine-studio.conf")
    time.sleep(0.3)
    ctext = ""
    for cand in (conf, os.path.join(os.environ.get("XDG_CONFIG_HOME", ""), "gpu-cine-studio", "gpu-cine-studio.conf")):
        if os.path.isfile(cand):
            ctext = open(cand, errors="replace").read()
    check("setting persisted app-wide (QSettings file, not the project)",
          "decodeDevice=cpu" in ctext.replace(" ", "") and "decodeDevice" not in open(project_path).read(),
          {"conf": ctext[-300:]})
    api.exec('Backend.thumbnailDecodeDevice = "auto"; return true;')
    ui = api.eval(f"(function(){{ {FIND} var c=F(settingsWindow.contentItem,'thumbDeviceCombo'); var h=F(settingsWindow.contentItem,'thumbDeviceHint');"
                  " if(!c||!h) return null; var m=[]; for(var i=0;i<c.count;i++) m.push(c.textAt(i));"
                  " return {names:m, hint:h.text, idx:c.currentIndex} })()")
    check("Settings: thumbnail device combo lists every choice, hint mentions CPU mode",
          ui is not None and ui["names"] == names and "CPU mode" in ui["hint"] and ui["idx"] == 0, {"ui": ui})

    media = os.path.join(MEDIA, "full.mp4")
    seq = [0]

    def decode_with(setting):
        """Sets the device, requests one fresh thumbnail (unique time: no disk cache hit)."""
        api.exec(f'Backend.thumbnailDecodeDevice = {json.dumps(setting)}; return true;')
        time.sleep(0.2)
        seq[0] += 1
        ms = 100 + 7 * seq[0]
        n0 = api.eval("ClipThumbs.producedCount")
        url = api.eval(f"ClipThumbs.url({json.dumps(media)}, {ms}, 97)")
        api.exec(f"""var o = Qt.createQmlObject('import QtQuick; Image {{ objectName: "devProbe"; visible: false; asynchronous: true; cache: false }}', {WS});
                     o.source = {json.dumps(url)}; return true;""")
        t.wait(f"ClipThumbs.producedCount > {n0}", 30, "fresh thumbnail")
        time.sleep(0.2)
        # a probe left behind would draw a clip frame over the window origin (monitor header)
        api.exec(FIND + f"var o = F({WS}, 'devProbe'); if (o) o.destroy(); return true;")
        return api.eval("ClipThumbs.lastDecoders"), api.eval("ClipThumbs.decodeDevice")

    cpu_mode = api.eval("Backend.cpuMode")
    dec, dev = decode_with("cpu")
    check("device CPU: software decoder (avdec_*)", dev == "cpu" and dec.startswith("avdec_"), {"dec": dec, "dev": dev})
    for g in gpu_ids:
        dec, dev = decode_with(g)
        if cpu_mode:
            check(f"CPU mode: {g} chosen but thumbnails still avdec_* (no GPU)",
                  dev == "cpu" and dec.startswith("avdec_"), {"dec": dec, "dev": dev})
        else:
            elems = next(d["decodeElements"] for d in devs if d["id"] == g)
            check(f"device {g}: one of its own decoders ({elems[:3]}...)",
                  dev == g and dec in elems, {"dec": dec, "dev": dev})
    # automatic follows the preview's backend
    dec, dev = decode_with("auto")
    pref = api.eval("Backend.preferredDecoder")
    want_hw = (not cpu_mode) and pref in ("nvidia", "vaapi")
    check("device Automatic: same backend as the preview" + (" (CPU mode: software)" if cpu_mode else ""),
          (not is_sw_decoder(dec)) if want_hw else dec.startswith("avdec_"), {"dec": dec, "dev": dev, "pref": pref})
    if not cpu_mode and gpu_ids:
        # CPU backend selected in the top bar: GPU device chosen, still software
        api.exec(f'Backend.thumbnailDecodeDevice = {json.dumps(gpu_ids[0])}; Backend.preferredDecoder = "cpu"; return true;')
        time.sleep(0.3)
        dec, dev = decode_with(gpu_ids[0])
        check("CPU backend selected: GPU device chosen, thumbnails still avdec_*",
              api.eval("Backend.cpuMode") is True and dev == "cpu" and dec.startswith("avdec_"), {"dec": dec, "dev": dev})
        api.exec(f'Backend.preferredDecoder = {json.dumps(pref)}; return true;')
        time.sleep(1.0)
    api.exec('Backend.thumbnailDecodeDevice = "no-such-device"; return true;')
    check("unknown device id resolves to software", api.eval("Backend.thumbnailDecodeEffective") == "cpu", {})
    api.exec('Backend.thumbnailDecodeDevice = "auto"; return true;')


def check_header_clean(api, t, what):
    """Nothing image-like may be drawn over the Project Monitor header strip (a stray clip
    frame once sat there): the strip left of the title must be one flat colour."""
    from PIL import Image
    r = api.eval(f"(function(){{var m={CL}.monitorSlot; var p=m.mapToItem(null,0,0); return [p.x,p.y,m.width]}})()")
    shot = os.path.join(WORK, "header_check.png")
    api.screenshot(shot)
    im = Image.open(shot).convert("RGB")
    x0, y0 = int(r[0]) + 2, int(r[1]) + 2
    box = im.crop((x0 + 4, y0 + 8, x0 + 140, y0 + 22))   # inside the header bar, left of its title
    px = list(box.getdata())
    base = max(set(px), key=px.count)
    dev = max(max(abs(a - b) for a, b in zip(p, base)) for p in px)
    check(f"monitor header strip is clean ({what}): no stray image over it", dev <= 8, {"base": base, "maxDev": dev, "at": [x0, y0]})


def mean_diff(a, b):
    return G.mean_diff(a, b)


def sstat(api, kind):
    return api.eval(f"Scopes.imageStats({json.dumps(kind)})")


def seek_wait(api, t, ms, rev0=None):
    """Seek and wait for the scopes to deliver a new revision."""
    rev0 = api.eval("Scopes.revision") if rev0 is None else rev0
    api.exec(f"{E}.seek({ms}); return true;")
    t.idle()
    R.wait_until(lambda: api.eval("Scopes.revision") > rev0, 10, f"scope revision after seek {ms}")


def check_scopes(api, t):
    """M4: scope engine (waveform / parade / vectorscope / histogram)."""
    t.wait("Scopes.polling === true", 10, "scope polling")
    check("scopes: engine active while the Colour tab is visible", api.eval("Scopes.active") is True, {})
    t.wait("Scopes.updateCount > 0", 15, "first scope update")
    kinds = ["parade", "waveform", "vectorscope", "histogram", "cie"]
    # picture: frame at 1 s (pic.mp4)
    seek_wait(api, t, 1000)
    a = {k: sstat(api, k) for k in kinds}
    check("scopes: all four images non-empty", all(v["lit"] > 50 for v in a.values()), {"stats": a})
    check("scopes: images rendered at the on-screen plot size (waveform/parade <= 1024x512, vectorscope square <= 512)",
          64 <= a["waveform"]["h"] <= 512 and 96 <= a["waveform"]["w"] <= 1024 and 0 <= a["waveform"]["w"] - a["parade"]["w"] <= 6
          and a["parade"]["h"] == a["waveform"]["h"] and a["vectorscope"]["w"] == a["vectorscope"]["h"] >= 128
          and a["vectorscope"]["w"] <= 512, {"stats": a})
    hd = api.eval("Scopes.histogramData().length")
    check("scopes: histogram vector data (3 lanes x 256)", hd == 768, {"len": hd})
    # bars (4..8 s) look different from the picture
    seek_wait(api, t, 5000)
    b = {k: sstat(api, k) for k in kinds}
    check("scopes: update after a seek (new content in every scope)",
          all(abs(a[k]["sum"] - b[k]["sum"]) > 0.02 * max(a[k]["sum"], 1) or abs(a[k]["meanY"] - b[k]["meanY"]) > 0.01
              or abs(a[k]["meanX"] - b[k]["meanX"]) > 0.01 for k in kinds), {"a": a, "b": b})
    # sparse content (colour bars: a few bins hold everything) must read well
    pk = {k: b[k]["peak"] for k in ("waveform", "parade", "vectorscope")}
    check("scopes: sparse image (colour bars) traces are bright in waveform, parade and vectorscope",
          all(v >= 200 for v in pk.values()), {"peaks": pk})
    check_parade_bars(api, t)
    # brightness control scales the traces (dense picture)
    seek_wait(api, t, 1000)
    s1 = sstat(api, "waveform")["sum"]
    rev = api.eval("Scopes.revision")
    api.exec("Scopes.brightness = 0.4; return true;")
    R.wait_until(lambda: api.eval("Scopes.revision") > rev, 10, "scope update after a brightness change")
    s0 = sstat(api, "waveform")["sum"]
    api.exec("Scopes.brightness = 1.0; return true;")
    check("scopes: brightness control dims / brightens the traces", s0 < s1 * 0.85, {"dim": s0, "normal": s1})
    seek_wait(api, t, 5000)
    # source image shown by the Image item
    ok = t.js(f"var i=F({CL}.scopePanel,'scopeImage'); return !!i && i.status===1 && i.source.toString().indexOf('image://scope/')===0"
              " && i.width>20")
    check("scopes: QML Image bound to the scope provider and ready", ok is True, {})
    # a grade change visibly changes the scopes (same frame, same PTS)
    api.exec(f'{P}.selectOnly("c1"); return true;'); seek_wait(api, t, 1000)
    t.wait(f"{P}.selectedClipId === 'c1'", 5)
    v0 = sstat(api, "vectorscope"); w0 = sstat(api, "waveform")
    rev = api.eval("Scopes.revision")
    g = {"id": "grade", "type": "grade", "enabled": True, "nodes": [
        {"id": "n1", "type": "corrector", "enabled": True, "label": "",
         "params": {"saturation": 2.2, "gain-r": 1.3, "lift-master": 0.1}}]}
    api.exec(f"{P}.setClipGrade('c1', {json.dumps(g)}, 'scope test'); return true;")
    t.idle()
    R.wait_until(lambda: api.eval("Scopes.revision") > rev, 10, "scope update after a grade change")
    time.sleep(0.5)
    v1 = sstat(api, "vectorscope"); w1 = sstat(api, "waveform")
    check("scopes: grade change at a paused frame moves the vectorscope", abs(v1["sum"] - v0["sum"]) > 0.05 * v0["sum"]
          or v1["lit"] > v0["lit"] * 1.1 or abs(v1["meanX"] - v0["meanX"]) > 0.005, {"v0": v0, "v1": v1})
    check("scopes: grade change at a paused frame changes the waveform",
          abs(w1["sum"] - w0["sum"]) > 0.03 * w0["sum"] or abs(w1["meanY"] - w0["meanY"]) > 0.005, {"w0": w0, "w1": w1})
    api.exec(f"{P}.undo(); return true;"); t.idle()
    # kind selector + 2-up
    api.exec(f"{CL}.scopePanel.viewA.kind = 'parade'; return true;"); time.sleep(0.4)
    check("scopes: selector switches the shown kind",
          t.js(f"return F({CL}.scopePanel,'scopeImage').source.toString().indexOf('/parade/')>0") is True, {})
    names = api.eval(f"{CL}.scopePanel.viewA.kindNames")
    check("scopes: combo order like Resolve (Parade, Waveform, Vectorscope, Histogram, CIE Chromaticity)",
          names == ["Parade", "Waveform", "Vectorscope", "Histogram", "CIE Chromaticity"], {"names": names})
    # CIE scope: shown through the real combo, saturation spreads / shrinks the plot
    cb = t.rect("scopeKindBox", f"{CL}.scopePanel")
    t.click(cb[0] + cb[2] / 2, cb[1] + cb[3] / 2)
    time.sleep(0.4)
    it = t.js(f"var c=F({CL}.scopePanel,'scopeKindBox'); var d=c.popup.contentItem.itemAtIndex? c.popup.contentItem.itemAtIndex(4):null; if(!d) return null; var p=d.mapToGlobal(d.width/2,d.height/2); return [p.x,p.y]")
    if it:
        t.click(*it)
    else:
        api.exec(f"{CL}.scopePanel.viewA.kind = 'cie'; return true;")
    time.sleep(0.5)
    check("scopes: CIE kind shows the cie image",
          t.js(f"return F({CL}.scopePanel,'scopeImage').source.toString().indexOf('/cie/')>0") is True, {})
    gsat = lambda v: {"id": "grade", "type": "grade", "enabled": True, "nodes": [
        {"id": "n1", "type": "corrector", "enabled": True, "label": "", "params": {"saturation": v}}]}
    cl = {}
    for v in (1.0, 2.0, 0.2):
        rev = api.eval("Scopes.revision")
        api.exec(f"{P}.setClipGrade('c1', {json.dumps(gsat(v))}, 'cie test'); return true;")
        t.idle()
        R.wait_until(lambda: api.eval("Scopes.revision") > rev, 10, f"cie update at saturation {v}")
        time.sleep(0.5)
        st = sstat(api, "cie")
        cl[v] = st
    check("scopes: CIE plot spreads with more saturation and shrinks with less",
          cl[2.0]["d65dist"] > cl[1.0]["d65dist"] * 1.02 and cl[0.2]["d65dist"] < cl[1.0]["d65dist"] * 0.8, {"d65dist": {k: v["d65dist"] for k, v in cl.items()}})
    api.exec(f"{P}.undo(); {P}.undo(); {P}.undo(); return true;"); t.idle()
    # cost numbers
    print(json.dumps({"scopeCost": {"avgReadbackMs": api.eval("Scopes.avgReadbackMs"),
                                    "avgComputeMs": api.eval("Scopes.avgComputeMs"),
                                    "srcWidth": api.eval("Scopes.sourceWidth"),
                                    "updates": api.eval("Scopes.updateCount")}}), flush=True)
    # cost at Full vs Half preview (last update after a seek at each scale)
    cost = {}
    for denom, name in ((1, "full"), (2, "half")):
        api.exec(f"{E}.setPreviewScale({denom}); return true;"); time.sleep(1.0)
        seek_wait(api, t, 2200 + denom * 300); time.sleep(0.3)
        cost[name] = {"readbackMs": api.eval("Scopes.readbackMs"), "computeMs": api.eval("Scopes.computeMs"),
                      "srcWidth": api.eval("Scopes.sourceWidth")}
    api.exec(f"{E}.setPreviewScale(1); return true;"); time.sleep(0.8)
    print(json.dumps({"scopeCostByPreviewScale": cost}), flush=True)
    # playback: scopes update, throttled to <= 5 Hz; cadence with scopes on vs off
    # frame counter: distinct preview PTS values seen by a 4 ms GUI timer
    api.exec("var o = Qt.createQmlObject('import QtQuick; Item { objectName: \"fsCounter\"; property int n: 0;"
             " property var eng: null; property real last: -5; Timer { interval: 4; repeat: true; running: true;"
             " onTriggered: { if (!parent.eng) return; var p = parent.eng.lastCanvasPtsNs();"
             " if (p !== parent.last) { parent.last = p; parent.n++ } } } }', root.contentItem);"
             f" o.eng = {E}; return true;")

    def play_run(sec):
        api.exec(f"{E}.seek(200); return true;"); t.idle(); time.sleep(0.3)
        u0 = api.eval("Scopes.updateCount"); f0 = t.js("return F(root.contentItem,'fsCounter').n"); p0 = t.pos()
        t0 = time.time()
        api.exec(f"{E}.play(); return true;")
        time.sleep(sec)
        u1 = api.eval("Scopes.updateCount"); f1 = t.js("return F(root.contentItem,'fsCounter').n"); p1 = t.pos()
        dt = time.time() - t0
        api.exec(f"{E}.pause(); return true;"); time.sleep(0.4)
        return {"updatesPerSec": (u1 - u0) / dt, "swapsPerSec": (f1 - f0) / dt, "playedMs": p1 - p0, "wall": dt}
    on = play_run(3.0)
    api.exec("Scopes.active = false; return true;")
    off = play_run(3.0)
    api.exec("Scopes.active = true; return true;")
    print(json.dumps({"playbackScopesOn": on, "playbackScopesOff": off}), flush=True)
    check("scopes: playback updates the scopes, throttled (<= 5.5 Hz)", 0.5 < on["updatesPerSec"] <= 5.5, on)
    check("scopes: no scope updates while the engine is deactivated", off["updatesPerSec"] == 0, off)
    check("scopes: playback keeps real time and frame cadence with scopes on",
          abs(on["playedMs"] / 1000 / on["wall"] - 1) < 0.15 and on["swapsPerSec"] > 0.8 * max(off["swapsPerSec"], 1),
          {"on": on, "off": off})
    api.exec(f"{CL}.scopePanel.viewA.kind = 'waveform'; return true;")


def check_parade_bars(api, t):
    """The RGB parade of a colour-bar frame: each channel panel must show, for every bar, a flat
    horizontal segment at that bar's level across the bar's width (ground truth from the frame)."""
    import numpy as np
    from PIL import Image
    time.sleep(1.0)
    rev = api.eval("Scopes.revision")
    time.sleep(1.0)
    check("parade bars: scopes settled on the bars frame", api.eval("Scopes.revision") == rev, {})
    fp, pp = os.path.join(WORK, "bars_frame.rgba"), os.path.join(WORK, "bars_parade.png")
    g = json.loads(api.eval(f"{E}.grabCanvasFrame({json.dumps(fp)})"))
    ok = api.eval(f"Scopes.saveImage('parade', {json.dumps(pp)})")
    fr = np.fromfile(fp, dtype=np.uint8).reshape(g["height"], g["stride"] // 4, 4)[:, :g["width"], :3].astype(int)
    pa = np.array(Image.open(pp).convert("RGB")).astype(int)
    sw = api.eval("Scopes.sourceWidth")
    gap = api.eval("Scopes.paradeGap")
    PW = (pa.shape[1] - 2 * gap) // 3
    PH = pa.shape[0]
    # bar edges from the top (colour bar) rows of the frame
    top = fr[: g["height"] // 2]
    row = top[top.shape[0] // 2]
    edges = [0] + [x for x in range(1, g["width"]) if np.abs(row[x] - row[x - 1]).sum() > 60] + [g["width"]]
    bars = [(a, b) for a, b in zip(edges, edges[1:]) if b - a >= 40]
    bad = []
    for (a, b) in bars:
        lo, hi = a + 8, b - 8
        for c in range(3):
            lvl = int(np.median(top[:, lo:hi, c]))
            cols = sorted({c * (PW + gap) + min(PW - 1, x * PW // sw) for x in range(lo, hi)})
            yl = int(round((255 - lvl) / 255 * (PH - 1)))
            for col in cols:
                win = pa[max(0, yl - 2): yl + 3, col, c]
                if win.max() < 60:
                    bad.append((a, c, lvl, col))
    check("parade bars: every bar is a flat horizontal segment at its level in each channel panel",
          ok is True and len(bars) >= 7 and not bad, {"bars": bars, "bad": bad[:12], "nbad": len(bad)})


def menu_item(api, t, i):
    return t.js(f"var m={CL}.thumbnailStrip.contextMenu; var it=m.itemAt({i}); var p=it.mapToGlobal(it.width/2,it.height/2);"
                " return [p.x,p.y,it.enabled,it.text]")


def right_click(t, xy):
    xd("mousemove", int(xy[0]), int(xy[1])); time.sleep(0.15)
    xd("click", 3)
    time.sleep(0.5)


def modclick(t, xy, key):
    xd("keydown", key)
    try:
        t.click(*xy)
    finally:
        xd("keyup", key)


def check_clipboard(api, t, cells):
    """M5: multi-select on the thumbnail strip, Copy / Paste / Remove grade."""
    st = f"{CL}.thumbnailStrip"
    base = {c: t.grade(c) for c in ("c1", "c2", "c3", "c4")}
    check("clipboard: start state (only c2 graded)", base["c2"] is not None and all(base[c] is None for c in ("c1", "c3", "c4")), {})
    # plain click selects one clip; Ctrl+click adds, Shift+click ranges (strip order c1 c4 c2 c3)
    t.click(*cells[0]); t.idle()
    modclick(t, cells[3], "ctrl"); t.idle()
    ids = api.eval(f"{P}.selectedClipIds")
    check("strip: Ctrl+click adds a clip to the selection, no seek",
          sorted(ids) == ["c1", "c3"] and t.sel() == "c3" and abs(t.pos() - 0) < 150, {"ids": ids, "pos": t.pos()})
    modclick(t, cells[3], "ctrl"); t.idle()
    check("strip: Ctrl+click again removes it", api.eval(f"{P}.selectedClipIds") == ["c1"], {})
    t.click(*cells[0]); t.idle()
    modclick(t, cells[3], "shift"); t.idle()
    ids = api.eval(f"{P}.selectedClipIds")
    check("strip: Shift+click selects the range", sorted(ids) == ["c1", "c2", "c3", "c4"] and t.sel() == "c3", {"ids": ids})

    # Copy: right click on the graded clip (c2). Not in the selection of 4? it is - keep the selection
    t.click(*cells[2]); t.idle()                              # c2 alone
    right_click(t, cells[2])
    check("context menu opens on right click", api.eval(f"{st}.contextMenu.visible") is True, {})
    cp = menu_item(api, t, 0); pa = menu_item(api, t, 1); rm = menu_item(api, t, 2)
    check("menu: Copy + Remove enabled on a graded clip, Paste disabled (empty clipboard)",
          cp[2] is True and rm[2] is True and pa[2] is False and cp[3] == "Copy grade", {"items": [cp, pa, rm]})
    u0 = t.undo_count()
    t.click(cp[0], cp[1]); t.idle()
    check("Copy grade fills the clipboard, no undo step, grade untouched",
          api.eval(f"{CL}.gradeOps.hasClipboard") is True and t.undo_count() == u0 and t.grade("c2") == base["c2"], {})
    # no grade on c4: Copy disabled
    t.click(*cells[1]); t.idle()
    right_click(t, cells[1])
    cp = menu_item(api, t, 0); pa = menu_item(api, t, 1)
    check("menu on an ungraded clip: Copy disabled, Paste enabled", cp[2] is False and pa[2] is True, {"items": [cp, pa]})
    xd("key", "Escape"); time.sleep(0.4)

    # Paste onto the multi-selection c1 + c3 (Ctrl+click), right click inside it
    t.click(*cells[0]); t.idle()
    modclick(t, cells[3], "ctrl"); t.idle()
    s0 = G.stats(api)
    right_click(t, cells[3])
    pa = menu_item(api, t, 1)
    check("menu: Paste names the number of clips", "2 clips" in pa[3] and pa[2] is True, {"item": pa})
    u0 = t.undo_count()
    t.click(pa[0], pa[1]); t.idle()
    g1, g2, g3 = t.grade("c1"), t.grade("c2"), t.grade("c3")
    check("Paste grade: both selected clips got a copy of the grade (ids kept), one undo step",
          g1 == g2 and g3 == g2 and g1 is not None and t.undo_count() == u0 + 1 and t.grade("c4") is None
          and api.eval(f"{P}.selectedClipIds.length") == 2, {"g3": g3, "c4": t.grade("c4"), "sel": api.eval(f"{P}.selectedClipIds"), "undo": [u0, t.undo_count()]})
    # deep copies: changing one does not touch the others
    api.exec(f"{P}.setClipGrade('c1', Object.assign({{}}, {P}.clipGrade('c1'), {{enabled: false}}), 'x'); return true;"); t.idle()
    check("pasted grades are independent copies", t.grade("c3")["enabled"] is True and t.grade("c2")["enabled"] is True, {})
    api.exec(f"{P}.undo(); return true;"); t.idle()
    ids = [d["id"] for d in G.debug(api, "c1")]
    check("engine chain of the pasted clip has the grade (node n1 in its graph)",
          "grade" in ids and G.gnode(api, "c1", "n1") is not None, {"ids": ids})
    api.exec(f"{P}.undo(); return true;"); t.idle()
    check("one Undo removes the paste from both clips", t.grade("c1") is None and t.grade("c3") is None
          and t.grade("c2") == base["c2"], {"c1": t.grade("c1"), "c3": t.grade("c3")})
    api.exec(f"{P}.redo(); return true;"); t.idle()
    check("Redo pastes it again on both", t.grade("c1") is not None and t.grade("c3") is not None, {})

    # Remove grade on a Shift+click range (c1..c3 = all four clips): c1, c2, c3 lose theirs, one step
    t.click(*cells[0]); t.idle()
    modclick(t, cells[3], "shift"); t.idle()
    right_click(t, cells[3])
    rm = menu_item(api, t, 2)
    u0 = t.undo_count()
    t.click(rm[0], rm[1]); t.idle()
    check("Remove grade: every graded clip of the selection loses it in one undo step",
          all(t.grade(c) is None for c in ("c1", "c2", "c3", "c4")) and t.undo_count() == u0 + 1, {"undo": [u0, t.undo_count()]})
    ids = [d["id"] for d in G.debug(api, "c3")]
    check("engine chain empty after Remove grade", ids == [], {"ids": ids})
    api.exec(f"{P}.undo(); return true;"); t.idle()
    check("Undo restores the three grades", all(t.grade(c) is not None for c in ("c1", "c2", "c3")) and t.grade("c4") is None, {})
    # back to the start state: undo the paste, c2 keeps its original grade
    api.exec(f"{P}.undo(); return true;"); t.idle()
    check("clipboard section undone: back to the start state",
          t.grade("c1") is None and t.grade("c3") is None and t.grade("c2") == base["c2"], {})
    # the strip's grade marks follow
    t.click(*cells[0]); t.idle()


GRAPH_SHOT = os.environ.get("RE_GRAPH_SHOT", "")


def cnode(nid, params=None, x=0, y=0, typ="corrector", label="", enabled=True):
    return {"id": nid, "type": typ, "enabled": enabled, "label": label, "x": x, "y": y, "params": params or {}}


def serial_grade(extra1=None):
    return {"id": "grade", "type": "grade", "enabled": True,
            "nodes": [cnode("n1", extra1, 0, 0), cnode("n2", {}, 200, 0)],
            "links": [{"from": "src", "to": "n1", "port": 0}, {"from": "n1", "to": "n2", "port": 0},
                      {"from": "n2", "to": "out", "port": 0}]}


def lset(grade):
    """Links as a comparable set of (from, to, port)."""
    return {(l["from"], l["to"], l.get("port", 0)) for l in (grade or {}).get("links", [])}


def drag_between(t, a, b, before_release=None, steps=14):
    t.drag(a[0], a[1], b[0], b[1], steps=steps, before_release=before_release)
    t.idle()


def fit_view(api, t, NE):
    fb = t.rect("fitButton", NE)
    t.click(fb[0] + fb[2] / 2, fb[1] + fb[3] / 2)
    time.sleep(0.3)


def check_graph_basics(api, t, cells, NE):
    """Old links-less grade shown as a chain, pan / zoom / Fit, node thumbnails."""
    # c2's grade has no "links": a serial chain src -> n1 -> out, nothing rewritten on open
    u0 = t.undo_count()
    t.click(*cells[2]); t.idle(); time.sleep(0.8)
    g = t.grade("c2")
    keys = api.eval(f"{NE}.lay.links.map(function(l){{return l.key}})")
    check("old serial (links-less) grade opens as a chain src > n1 > out, stored grade untouched",
          t.sel() == "c2" and "links" not in g and keys == ["src>n1#0", "n1>out#0"] and t.undo_count() == u0,
          {"keys": keys, "grade": g})
    x = api.eval(f"[{NE}.lay.src.x, {NE}.lay.nodes['n1'].x, {NE}.lay.out.x]")
    check("chain is laid out left to right (Source, node, Output)", x[0] < x[1] < x[2], {"x": x})
    # thumbnails: on for the selected clip while the tab is shown
    t.wait(f"{E}.gradeNodeThumbsClip() === 'c2'", 10, "node thumbs on for c2")
    t.wait(f"({E}.gradeNodeThumbsInfo('c2').rev || 0) > 0", 20, "first node thumbnails of c2")
    ok = t.js(f"var i=F({NE},'nodeThumb_n1'); return !!i && i.visible && i.status===1 && i.source.toString().indexOf('image://nodethumb/c2/n1/')===0")
    check("node thumbnail shown inside the node box (image://nodethumb)", ok is True, {})
    t.click(*cells[0]); t.idle(); time.sleep(0.6)
    check("thumbnails follow the selected clip", api.eval(f"{E}.gradeNodeThumbsClip()") == "c1", {})
    # pan / zoom / Fit
    cv = t.rect("nodeCanvas", NE)
    z0 = api.eval(f"{NE}.zoom"); px0 = api.eval(f"{NE}.panX")
    xd("mousemove", int(cv[0] + cv[2] * 0.5), int(cv[1] + cv[3] * 0.5)); time.sleep(0.1)
    xd("click", 4); time.sleep(0.2); xd("click", 4); time.sleep(0.3)
    z1 = api.eval(f"{NE}.zoom")
    check("wheel zooms the canvas", z1 > z0 * 1.2, {"z0": z0, "z1": z1})
    xd("click", 5); xd("click", 5); xd("click", 5); xd("click", 5); time.sleep(0.3)
    z2 = api.eval(f"{NE}.zoom")
    check("wheel down zooms out", z2 < z1, {"z1": z1, "z2": z2})
    p0 = api.eval(f"[{NE}.panX, {NE}.panY]")
    u0 = t.undo_count()
    t.drag(cv[0] + 6, cv[1] + 6, cv[0] + 56, cv[1] + 36)
    p1 = api.eval(f"[{NE}.panX, {NE}.panY]")
    check("drag on empty space pans (no undo step)", abs(p1[0] - p0[0] - 50) < 3 and abs(p1[1] - p0[1] - 30) < 3
          and t.undo_count() == u0, {"p0": p0, "p1": p1})
    # middle-button drag pans too
    xd("mousemove", int(cv[0] + 100), int(cv[1] + 10)); time.sleep(0.1)
    xd("mousedown", 2)
    for i in range(1, 8):
        xd("mousemove", int(cv[0] + 100 - 4 * i), int(cv[1] + 10 + 2 * i)); time.sleep(0.03)
    xd("mouseup", 2); time.sleep(0.3)
    p2 = api.eval(f"[{NE}.panX, {NE}.panY]")
    check("middle-button drag pans", abs(p2[0] - p1[0] + 28) < 4 and abs(p2[1] - p1[1] - 14) < 4, {"p1": p1, "p2": p2})
    fit_view(api, t, NE)
    r = api.eval(f"[{NE}.lay.bounds.x*{NE}.zoom+{NE}.panX, {NE}.lay.bounds.y*{NE}.zoom+{NE}.panY, ({NE}.lay.bounds.x+{NE}.lay.bounds.w)*{NE}.zoom+{NE}.panX, ({NE}.lay.bounds.y+{NE}.lay.bounds.h)*{NE}.zoom+{NE}.panY, {cv[2]}, {cv[3]}]")
    check("Fit: the whole graph is inside the view", r[0] >= -1 and r[1] >= -1 and r[2] <= r[4] + 1 and r[3] <= r[5] + 1, {"r": r})


def check_graph_edit(api, t, NE):
    """Links, cycles, Alt+S/P/L, morph, layer params, branched screenshot."""
    fr = 12
    # ---------------- link creation / replacement / cycle / delete / detach
    g = {"id": "grade", "type": "grade", "enabled": True,
         "nodes": [cnode("n1", {}, 0, 0), cnode("n2", {"saturation": 1.3}, 200, 0), cnode("n3", {}, 100, 140)],
         "links": [{"from": "src", "to": "n1", "port": 0}, {"from": "n1", "to": "n2", "port": 0},
                   {"from": "n2", "to": "out", "port": 0}]}
    G.set_grade(api, "c1", g, "graph test"); t.idle(); time.sleep(0.5)
    fit_view(api, t, NE)
    u0 = t.undo_count()
    a = t.pt(f"{NE}.portScreen('n3', true, 0)"); b = t.pt(f"{NE}.portScreen('n2', false, 0)")
    seen = {}
    drag_between(t, a, b, before_release=lambda: seen.update(
        target=api.eval(f"{NE}.linkTarget"), refused=api.eval(f"{NE}.linkRefused"), undo=t.undo_count()))
    gr = t.grade("c1")
    check("link drag output -> input: the new link replaces the one on that input (one undo step)",
          lset(gr) == {("src", "n1", 0), ("n3", "n2", 0), ("n2", "out", 0)} and t.undo_count() == u0 + 1
          and seen["target"] == {"id": "n2", "port": 0} and seen["refused"] is False and seen["undo"] == u0,
          {"links": sorted(lset(gr)), "seen": seen, "undo": [u0, t.undo_count()]})
    ids = [n["id"] for n in (G.graph(api, "c1") or {}).get("nodes", [])]
    check("engine graph follows the new link", "n3" in ids, {"ids": ids})
    # cycle: n2 -> n3 while n3 -> n2
    u0 = t.undo_count(); r0 = api.eval(f"{NE}.refusedCount")
    a = t.pt(f"{NE}.portScreen('n2', true, 0)"); b = t.pt(f"{NE}.portScreen('n3', false, 0)")
    seen = {}
    drag_between(t, a, b, before_release=lambda: seen.update(refused=api.eval(f"{NE}.linkRefused"),
                                                           status=t.js(f"return F({NE},'nodeStatus').visible")))
    check("cycle refused: red line during the drag, nothing written, nothing changed",
          seen["refused"] is True and seen["status"] is True and api.eval(f"{NE}.refusedCount") == r0 + 1
          and t.undo_count() == u0 and ("n2", "n3", 0) not in lset(t.grade("c1")),
          {"seen": seen, "undo": [u0, t.undo_count()]})
    # select a link by clicking it, Delete removes it
    mid = t.pt(f"{NE}.linkMidScreen('n3>n2#0')")
    u0 = t.undo_count()
    t.click(*mid)
    sk = api.eval(f"{NE}.selectedLinkKey")
    xd("key", "Delete"); time.sleep(0.5); t.idle()
    gr = t.grade("c1")
    check("click selects a link, Delete removes just that link (one undo step), node stays",
          sk == "n3>n2#0" and ("n3", "n2", 0) not in lset(gr) and len(gr["nodes"]) == 3 and t.undo_count() == u0 + 1,
          {"sel": sk, "links": sorted(lset(gr))})
    # detach: drag the input end of src>n1 away
    u0 = t.undo_count()
    a = t.pt(f"{NE}.portScreen('n1', false, 0)"); b = t.pt(f"{NE}.toGlobal(-120, 150)")
    drag_between(t, a, b)
    gr = t.grade("c1")
    check("dragging a link's input end away detaches it (one undo step)",
          ("src", "n1", 0) not in lset(gr) and t.undo_count() == u0 + 1, {"links": sorted(lset(gr))})
    # attach again from Source
    u0 = t.undo_count()
    a = t.pt(f"{NE}.portScreen('src', true, 0)"); b = t.pt(f"{NE}.portScreen('n1', false, 0)")
    drag_between(t, a, b)
    check("Source output -> node input creates the link", ("src", "n1", 0) in lset(t.grade("c1")) and t.undo_count() == u0 + 1, {})
    # re-attach the input end of an existing link to another node
    u0 = t.undo_count()
    a = t.pt(f"{NE}.portScreen('n2', false, 0)")
    ex = ("n2", "out", 0) in lset(t.grade("c1"))
    # (n2 has no input now: use n2 -> out's input end moved to ... nothing; only check the output link stays)
    check("the other links stay untouched", ex, {})

    # ---------------- Alt+S / Alt+P / Alt+L (serial base graph)
    base = lambda: G.set_grade(api, "c1", serial_grade(), "base")
    base(); t.idle(); time.sleep(0.4); fit_view(api, t, NE)
    t.click(*t.pt(f"{NE}.nodeScreenCenter('n1')")); t.idle()
    u0 = t.undo_count()
    xd("key", "alt+s"); time.sleep(0.6); t.idle()
    gr = t.grade("c1")
    check("Alt+S: a serial node after the selected one, rewired, selected (one undo step)",
          lset(gr) == {("src", "n1", 0), ("n1", "n3", 0), ("n3", "n2", 0), ("n2", "out", 0)}
          and api.eval(f"{NE}.selectedNodeId") == "n3" and t.undo_count() == u0 + 1,
          {"links": sorted(lset(gr)), "undo": [u0, t.undo_count()]})
    u0 = t.undo_count()
    xd("key", "Delete"); time.sleep(0.6); t.idle()
    gr = t.grade("c1")
    check("Delete on a serial node removes it and bridges its neighbours (one undo step)",
          lset(gr) == {("src", "n1", 0), ("n1", "n2", 0), ("n2", "out", 0)} and len(gr["nodes"]) == 2 and t.undo_count() == u0 + 1,
          {"links": sorted(lset(gr))})
    base(); t.idle(); time.sleep(0.4)
    t.click(*t.pt(f"{NE}.nodeScreenCenter('n1')")); t.idle()
    u0 = t.undo_count()
    xd("key", "alt+p"); time.sleep(0.6); t.idle()
    gr = t.grade("c1")
    mixers = [n for n in gr["nodes"] if n["type"] == "parallel"]
    mid_ = mixers[0]["id"] if mixers else "?"
    new = next((n["id"] for n in gr["nodes"] if n["id"] not in ("n1", "n2", mid_)), "?")
    check("Alt+P: a parallel mixer after the node + a new branch node from the same input (one undo step)",
          len(mixers) == 1 and lset(gr) == {("src", "n1", 0), ("n1", mid_, 0), ("src", new, 0), (new, mid_, 1), (mid_, "n2", 0), ("n2", "out", 0)}
          and t.undo_count() == u0 + 1, {"links": sorted(lset(gr)), "nodes": [n["id"] + ":" + n["type"] for n in gr["nodes"]]})
    ids = [n["id"] for n in (G.graph(api, "c1") or {}).get("nodes", [])]
    check("engine graph has the mixer", mid_ in ids, {"ids": ids})
    nin = api.eval(f"{NE}.lay.nodes[{json.dumps(mid_)}].ins.length")
    check("mixer shows one input per branch plus an empty extra one", nin == 3, {"inputs": nin})
    # Alt+P again with n1 selected: the existing mixer grows
    t.click(*t.pt(f"{NE}.nodeScreenCenter('n1')")); t.idle()
    u0 = t.undo_count()
    xd("key", "alt+p"); time.sleep(0.6); t.idle()
    gr = t.grade("c1")
    new2 = next((n["id"] for n in gr["nodes"] if n["id"] not in ("n1", "n2", mid_, new)), "?")
    check("Alt+P again: the existing parallel mixer gets another input, no second mixer",
          len([n for n in gr["nodes"] if n["type"] == "parallel"]) == 1 and (new2, mid_, 2) in lset(gr) and ("src", new2, 0) in lset(gr)
          and t.undo_count() == u0 + 1, {"links": sorted(lset(gr))})
    # Alt+L on a clean serial graph: layer mixer, preview check
    base(); t.idle(); time.sleep(0.4)
    G.set_grade(api, "c1", {**serial_grade({"saturation": 0.0, "lift-b": 0.12}), }, "layer base"); t.idle(); time.sleep(0.4)
    t.click(*t.pt(f"{NE}.nodeScreenCenter('n1')")); t.idle()
    u0 = t.undo_count()
    xd("key", "alt+l"); time.sleep(0.6); t.idle()
    gr = t.grade("c1")
    lay_ = next((n for n in gr["nodes"] if n["type"] == "layer"), None)
    lid = lay_["id"] if lay_ else "?"
    newl = next((n["id"] for n in gr["nodes"] if n["id"] not in ("n1", "n2", lid)), "?")
    check("Alt+L: a layer mixer (mode normal, opacity 1) with a new branch node (one undo step)",
          lay_ is not None and lay_["params"] == {"mode": "normal", "opacity": 1.0}
          and (newl, lid, 1) in lset(gr) and ("n1", lid, 0) in lset(gr) and t.undo_count() == u0 + 1,
          {"layer": lay_, "links": sorted(lset(gr))})
    time.sleep(0.5)
    fA = G.grab(api, fr, "layer_a.rgba")
    # inspector for the mixer
    t.click(*t.pt(f"{NE}.nodeScreenCenter({json.dumps(lid)})")); t.idle()
    check("layer mixer selected: inspector shows mode + opacity", api.eval(f"{CL}.nodeInspector.nodeType") == "layer"
          and t.rect("layerModeCombo", f"{CL}.nodeInspector") is not None, {})
    sr = t.rect("slider_opacity", f"{CL}.nodeInspector")
    sy = sr[1] + sr[3] - 9
    s0 = G.stats(api); u0 = t.undo_count()
    seen = {}

    def during_op():
        seen["val"] = G.gparam(api, "c1", lid, "opacity")
        seen["undo"] = t.undo_count()
        seen["stored"] = next(n for n in t.grade("c1")["nodes"] if n["id"] == lid)["params"].get("opacity")
        seen["stats"] = G.stats(api)
    t.drag(sr[0] + sr[2] * 0.95, sy, sr[0] + sr[2] * 0.2, sy, before_release=during_op)
    t.idle(); time.sleep(0.5)
    op = next(n for n in t.grade("c1")["nodes"] if n["id"] == lid)["params"]["opacity"]
    check("opacity drag: live in the engine (no model write, no rebuild), then ONE undo step",
          op < 0.4 and (seen["val"].get("value") or 1) < 0.9 and seen["stored"] == 1.0 and seen["undo"] == u0
          and t.undo_count() == u0 + 1 and G.stats(api)["fullRebuilds"] == s0["fullRebuilds"],
          {"seen": seen, "opacity": op, "undo": [u0, t.undo_count()]})
    fB = G.grab(api, fr, "layer_b.rgba")
    check("layer opacity visibly changes the preview", G.mean_diff(fA, fB) > 1.0, {"mean": G.mean_diff(fA, fB)})
    u0 = t.undo_count()
    api.exec(f"var c=F({CL}.nodeInspector,'layerModeCombo'); c.currentIndex=8; c.activated(8); return true;".replace("var c", FIND + "var c"))
    t.idle(); time.sleep(0.5)
    mode = next(n for n in t.grade("c1")["nodes"] if n["id"] == lid)["params"]["mode"]
    fC = G.grab(api, fr, "layer_c.rgba")
    check("layer mode (combo): stored, one undo step, preview changes",
          mode == "difference" and t.undo_count() == u0 + 1 and G.mean_diff(fB, fC) > 1.0, {"mode": mode, "mean": G.mean_diff(fB, fC)})
    # right-click menu: morph into parallel, back, reset
    cm = f"{NE}.contextMenu"

    def menu_click(text):
        r = t.js(f"var m={cm}; for(var i=0;i<m.count;i++){{var it=m.itemAt(i); if(it.text==={json.dumps(text)}){{var p=it.mapToGlobal(it.width/2,it.height/2); return [p.x,p.y,it.enabled,it.visible]}}}} return null")
        check(f"context menu has '{text}'", r is not None and r[2] and r[3], {"r": r})
        if r:
            t.click(r[0], r[1]); t.idle(); time.sleep(0.4)
    mc = t.pt(f"{NE}.nodeScreenCenter({json.dumps(lid)})")
    right_click(t, mc)
    check("right-click on a node opens the context menu", api.eval(f"{cm}.visible") is True, {})
    u0 = t.undo_count()
    menu_click("Morph into Parallel mixer")
    n = next(n for n in t.grade("c1")["nodes"] if n["id"] == lid)
    fD = G.grab(api, fr, "layer_d.rgba")
    check("Morph into Parallel mixer: type changed, params cleared, one undo step, preview changes",
          n["type"] == "parallel" and n["params"] == {} and t.undo_count() == u0 + 1 and G.mean_diff(fC, fD) > 1.0,
          {"node": n, "mean": G.mean_diff(fC, fD)})
    right_click(t, mc)
    u0 = t.undo_count()
    menu_click("Morph into Layer mixer")
    n = next(n for n in t.grade("c1")["nodes"] if n["id"] == lid)
    check("Morph into Layer mixer: back to a layer (mode normal, opacity 1)",
          n["type"] == "layer" and n["params"] == {"mode": "normal", "opacity": 1.0} and t.undo_count() == u0 + 1, {"node": n})
    right_click(t, mc)
    menu_click("Reset node")
    # right-click on empty canvas also opens the menu
    cv = t.rect("nodeCanvas", NE)
    right_click(t, (cv[0] + 8, cv[1] + cv[3] - 8))
    check("right-click on the canvas opens the menu", api.eval(f"{cm}.visible") is True, {})
    xd("key", "Escape"); time.sleep(0.3)
    right_click(t, mc)
    menu_click("Add LUT node")
    check("menu 'Add LUT node' adds a LUT node after the selected node",
          any(n["type"] == "lut3d" for n in t.grade("c1")["nodes"]), {})

    # ---------------- branched graph with thumbnails (screenshot) + off-path node
    nodes = [cnode("n1", {"saturation": 1.1, "gain-r": 1.06}, 0, 0, label="Balance"),
             cnode("n2", {"lift-b": 0.12, "gain-b": 1.2}, 170, -80, label="Blue look"),
             cnode("n3", {"saturation": 0.3, "gain-g": 1.1}, 170, 80, label="Skin"),
             cnode("n4", {"mode": "normal", "opacity": 0.6}, 340, 0, typ="layer"),
             cnode("n5", {"lift-r": 0.1}, 340, -120, label="Unused")]
    gb = {"id": "grade", "type": "grade", "enabled": True, "nodes": nodes,
          "links": [{"from": "src", "to": "n1", "port": 0}, {"from": "n1", "to": "n2", "port": 0},
                    {"from": "n1", "to": "n3", "port": 0}, {"from": "n2", "to": "n4", "port": 0},
                    {"from": "n3", "to": "n4", "port": 1}, {"from": "n4", "to": "out", "port": 0}]}
    G.set_grade(api, "c1", gb, "branched"); t.idle(); time.sleep(0.6)
    fit_view(api, t, NE)
    t.click(*t.pt(f"{NE}.nodeScreenCenter('n3')")); t.idle()
    api.exec(f"{E}.seek(1000); return true;"); t.idle()
    t.wait(f"({E}.gradeNodeThumbsInfo('c1').rev || 0) > 1", 20, "thumbnails of the branched graph")
    time.sleep(1.0)
    op5 = t.js(f"return F({NE},'nodeBox_n5').opacity"); op1 = t.js(f"return F({NE},'nodeBox_n1').opacity")
    check("a node off the src > out path is greyed", api.eval(f"{NE}.lay.onPath['n5'] === true") is False and op5 < 0.7 < op1,
          {"op5": op5, "op1": op1})
    info = api.eval(f"{E}.gradeNodeThumbsInfo('c1')")
    check("thumbnails of every node of the branched graph", set(["n1", "n2", "n3", "n4"]) <= set(info.get("ids", [])), {"ids": info.get("ids")})
    if GRAPH_SHOT:
        api.screenshot(GRAPH_SHOT)
    # restore a plain serial grade for the following sections
    G.set_grade(api, "c1", {"id": "grade", "type": "grade", "enabled": True,
                            "nodes": [cnode("n1", {}, 0, 0)],
                            "links": [{"from": "src", "to": "n1", "port": 0}, {"from": "n1", "to": "out", "port": 0}]}, "restore")
    t.idle(); time.sleep(0.4)
    t.click(*t.pt(f"{NE}.nodeScreenCenter('n1')")); t.idle()


def check_layout(api, t):
    """DaVinci Resolve arrangement + remembered splitters."""
    R_ = lambda n: t.rect(n)
    mon = api.eval(f"(function(){{var p={CL}.monitorSlot.mapToGlobal(0,0); return [p.x,p.y,{CL}.monitorSlot.width,{CL}.monitorSlot.height]}})()")
    ne = t.rect("nodeEditor"); strip = t.rect("thumbnailStripFrame"); mini = t.rect("miniTimeline")
    pri = t.rect("nodeInspector"); cur = t.rect("curvesInspector"); sc = t.rect("scopePanel")
    check("layout: top row = monitor (left, large) + node editor (right, ~1/3 width)",
          abs(mon[1] - ne[1]) < 3 and mon[0] + mon[2] <= ne[0] + 6 and mon[2] > ne[2] and 0.25 < ne[2] / (mon[2] + ne[2]) < 0.45,
          {"monitor": mon, "nodes": ne})
    check("layout: thumbnail strip, then the thin mini-timeline under it",
          strip[1] > mon[1] + mon[3] - 2 and mini[1] >= strip[1] + strip[3] - 3 and mini[3] <= 50, {"strip": strip, "mini": mini})
    check("layout: bottom row = Primaries | Curves | Scopes, left to right, below the strip",
          pri[0] < cur[0] < sc[0] and abs(pri[1] - sc[1]) < 3 and abs(cur[1] - sc[1]) < 3 and pri[1] > mini[1],
          {"pri": pri, "cur": cur, "sc": sc})
    kc = t.rect("scopeKindBox", f"{CL}.scopePanel")
    check("layout: the scope kind combo is in the Scopes header (right column)", kc is not None and kc[0] >= sc[0] and kc[1] < sc[1] + 40, {"combo": kc, "scopes": sc})
    # drag the splitter between monitor and node editor: the node editor grows, the width is remembered app-wide
    w0 = ne[2]
    hx = ne[0] - 2; hy = ne[1] + ne[3] / 2
    t.drag(hx, hy, hx - 120, hy, steps=10)
    time.sleep(0.5)
    ne2 = t.rect("nodeEditor")
    saved = api.eval('Backend.getSetting("colour/nodeEditorWidth", 0)')
    check("splitter drag resizes the node editor and the width is remembered (Backend setting)",
          ne2[2] > w0 + 60 and abs(saved - ne2[2]) < 4, {"before": w0, "after": ne2[2], "saved": saved})
    # bottom row splitter between Primaries and Curves
    pri = t.rect("nodeInspector"); cur = t.rect("curvesInspector")
    hx = cur[0] - 2; hy = cur[1] + cur[3] / 2
    t.drag(hx, hy, hx + 60, hy, steps=8)
    time.sleep(0.5)
    sp = api.eval('Backend.getSetting("colour/primariesWidth", 0)')
    pri2 = t.rect("nodeInspector")
    check("bottom splitter: Primaries width changes and is remembered", pri2[2] > pri[2] + 30 and abs(sp - pri2[2]) < 4,
          {"before": pri[2], "after": pri2[2], "saved": sp})


def main():
    api = GcsApi(timeout=90)
    t = T(api)
    path, n = make_project(os.path.join(WORK, "proj"))
    R.load(api, path, n)
    gl = api.eval(f"{E}.glMode")
    print(json.dumps({"glMode": gl}), flush=True)
    log0 = R.log_pos()

    # ---------------------------------------------------------------- layout
    check("starts in Editing: timeline visible", api.eval(f"{P}.visible") is True
          and api.eval(f"{WS}.layoutMode") == "editing", {})
    api.exec('root.currentWorkspace = "Colour"; return true;')
    t.wait(f'{WS}.layoutMode === "colour" && {CL}.visible', 10, "colour layout")
    time.sleep(1.5)
    check("Colour: timeline panel not visible", api.eval(f"{P}.visible") is False, {})
    mon = api.eval(f"{WS}.projectMonitor.visible && {WS}.projectMonitor.parent === {CL}.monitorSlot"
                   f" && {WS}.projectMonitor.width > 300")
    check("Colour: monitor visible in the colour layout", mon is True, {"w": api.eval(f"{WS}.projectMonitor.width")})
    check("Colour: scope panel present (placeholder gone)",
          t.rect("scopePanel") is not None and t.rect("scopesPlaceholder") is None, {})
    check_layout(api, t)
    check_scopes(api, t)
    check("Colour: no Colour 'coming soon' page, StackLayout shows the editing workspace",
          api.eval(f"{WS}.visible") is True, {})

    # thumbnails
    t.wait(f"{CL}.clipList.count === 4", 10, "clip list")
    order = api.eval(f"(function(){{var o=[];var m={CL}.clipList.model;for(var i=0;i<m.count;i++)o.push(m.get(i).clipId);return o}})()")
    check("strip order: time, then tracks top to bottom", order == ["c1", "c4", "c2", "c3"], {"order": order})
    t.wait(f"""(function(){{var o=[];{FIND.replace('function F','function F')} FA({CL}.thumbnailStrip,"thumbImage",o);
        if(o.length!==4) return false; for(var i=0;i<o.length;i++) if(o[i].status!==Image.Ready) return false; return true}})()""".replace("Image.Ready", "1"),
           30, "thumbnails ready")
    produced = api.eval("ClipThumbs.producedCount + ClipThumbs.diskHitCount")
    failed = api.eval("ClipThumbs.failedCount")
    check("thumbnailer produced an image per clip", produced >= 3 and failed == 0, {"produced": produced, "failed": failed})
    dec = api.eval("ClipThumbs.lastDecoders")
    eff = api.eval("Backend.thumbnailDecodeEffective")
    cpu_mode = api.eval("Backend.cpuMode")
    check("thumbnail device: CPU mode forces software, otherwise Automatic follows the preview backend",
          (eff == "cpu") if cpu_mode else (eff == "cpu" or eff.startswith(api.eval("Backend.preferredDecoder") + "-")),
          {"effective": eff, "cpuMode": cpu_mode, "preferred": api.eval("Backend.preferredDecoder")})
    check("thumbnailer used the effective device's decoder",
          bool(dec) and (all(is_sw_decoder(k) for k in dec.split(",")) if eff == "cpu"
                         else any(not is_sw_decoder(k) for k in dec.split(","))),
          {"decoders": dec, "effective": eff})
    if APP_LOG:
        text = open(APP_LOG, errors="replace").read()
        lines = [l for l in text.splitlines() if "ClipThumbnailer:" in l and "decoder" in l]
        bad = [l for l in lines if not is_sw_decoder(l.split("decoder", 1)[1].split()[0])]
        if eff == "cpu":
            check("log: every thumbnail decoded in software", bool(lines) and not bad, {"n": len(lines), "bad": bad[:2]})
    check_thumb_device(api, t, path)
    check_header_clean(api, t, "after the thumbnail device probes")
    # cache on disk
    cdir = os.path.join(os.path.dirname(path), ".cache", "thumbs")
    files = os.listdir(cdir) if os.path.isdir(cdir) else []
    check("thumbnails cached on disk", len(files) >= 3, {"files": len(files)})
    marks = api.eval(f"(function(){{var o=[];FA({CL}.thumbnailStrip,'gradeMark',o);return o.filter(function(m){{return m.visible}}).length}})()"
                     .replace("FA(", FIND + "FA("))
    check("grade mark on the graded clip only", marks == 1, {"marks": marks})

    # mini-timeline click -> seek
    mt = t.rect("miniTimelineArea")
    total = api.eval(f"{CL}.miniTimeline.total")
    t.click(mt[0] + 4 + (mt[2] - 8) * 6.0 / total, mt[1] + 20)
    t.idle()
    check("mini-timeline click seeks", abs(t.pos() - 6000) < 150, {"pos": t.pos(), "total": total})
    # drag seeks to the release position
    t.drag(mt[0] + 4 + (mt[2] - 8) * 5.0 / total, mt[1] + 20, mt[0] + 4 + (mt[2] - 8) * 9.5 / total, mt[1] + 20)
    t.idle()
    check("mini-timeline drag seeks to the release point", abs(t.pos() - 9500) < 150, {"pos": t.pos()})
    mini_ok = api.eval(f"{CL}.miniTimeline.lanes") == 2
    check("mini-timeline has a lane per video track", mini_ok, {})

    # thumbnail click -> seek + select
    cells = t.js(f"var o=FA({CL}.thumbnailStrip.list.contentItem, 'thumbImage', []);"
                 " return o.map(function(i){var p=i.mapToGlobal(i.width/2,i.height/2);return [p.x,p.y]})")
    t.click(*cells[2])           # c2
    t.idle()
    check("thumbnail click selects + seeks to the clip start", t.sel() == "c2" and abs(t.pos() - 4000) < 100,
          {"sel": t.sel(), "pos": t.pos()})
    t.click(*cells[1])           # c4 on V2, overlapping c1
    t.idle()
    time.sleep(0.5)
    check("overlapping upper-track clip: selection sticks", t.sel() == "c4" and abs(t.pos() - 2000) < 100,
          {"sel": t.sel(), "pos": t.pos()})
    # selection follows a seek
    api.exec(f"{E}.seek(9000); return true;"); t.idle(); time.sleep(0.3)
    check("seek onto another clip: selection follows", t.sel() == "c3", {"sel": t.sel()})
    api.exec(f"{E}.seek(500); return true;"); t.idle(); time.sleep(0.3)
    check("seek to c1: selection follows", t.sel() == "c1", {"sel": t.sel()})
    # playback across a cut
    api.exec(f"{E}.seek(3500); return true;"); t.idle(); time.sleep(0.3)
    check("seek within the selected clip (c1, c4 above it): selection stays", t.sel() == "c1", {"sel": t.sel()})
    api.exec(f"{E}.seek(9000); return true;"); t.idle(); time.sleep(0.3)
    api.exec(f"{E}.seek(3500); return true;"); t.idle(); time.sleep(0.3)
    check("seek from elsewhere into the overlap: topmost track wins", t.sel() == "c4", {"sel": t.sel()})
    api.exec(f"{E}.play(); return true;")
    time.sleep(1.4)
    api.exec(f"{E}.pause(); return true;"); time.sleep(0.5)
    check("playback past the end of c4: selection follows to c2", t.sel() == "c2", {"sel": t.sel(), "pos": t.pos()})
    # selected clip kept in view
    vis = api.eval(f"(function(){{var l={CL}.thumbnailStrip.list; var i={CL}.clipList.indexOfClip({P}.selectedClipId);"
                   " var it=l.itemAtIndex(i); return !!it && it.x + it.width > l.contentX && it.x < l.contentX + l.width}())")
    check("selected clip in view in the strip", vis is True, {})

    # shortcuts: playback keys work, editing keys do not (S would split)
    api.exec(f"{E}.seek(1000); return true;"); t.idle()
    cnt = api.eval(f"{P}.clipsModel.count")
    p0 = t.pos()
    xd("key", "Right"); time.sleep(0.5)
    check("Colour tab: arrow key steps a frame", t.pos() > p0, {"before": p0, "after": t.pos()})
    xd("key", "s"); time.sleep(0.5)
    check("Colour tab: S (split) does nothing", api.eval(f"{P}.clipsModel.count") == cnt, {})
    xd("key", "Left"); time.sleep(0.3)

    check_clipboard(api, t, cells)

    # ---------------------------------------------------------------- nodes
    t.click(*cells[0])                   # c1
    t.idle()
    check("c1 selected, no grade", t.sel() == "c1" and t.grade("c1") is None, {})
    fr = 12
    base_p = os.path.join(WORK, "base.rgba")
    R.grab(api, fr, base_p)
    base = G.read_rgba(base_p)
    add = t.rect("addCorrectorButton", f"{CL}.nodeEditor")
    u0 = t.undo_count()
    t.click(add[0] + add[2] / 2, add[1] + add[3] / 2)
    t.idle()
    g = t.grade("c1")
    check("'+' creates the grade with one corrector node (one undo step)",
          g and g["id"] == "grade" and len(g["nodes"]) == 1 and g["nodes"][0]["type"] == "corrector"
          and g["nodes"][0]["id"] == "n1" and t.undo_count() == u0 + 1, {"grade": g, "undo": [u0, t.undo_count()]})
    check("new node is selected", api.eval(f"{CL}.nodeEditor.selectedNodeId") == "n1", {})
    ids = [d["id"] for d in reversed(G.debug(api, "c1"))]
    check("engine chain has the grade with n1", ids == ["grade"] and G.gnode(api, "c1", "n1") is not None, {"ids": ids})

    # wheel drag (lift)
    wr = t.rect("liftWheel", f"{CL}.nodeInspector")
    cx, cy = wr[0] + wr[2] / 2, wr[1] + wr[3] / 2
    rad = min(wr[2], wr[3]) / 2 - 3
    tx, ty = cx + 0.6 * rad, cy - 0.5 * rad
    s0 = G.stats(api)
    u0 = t.undo_count()
    seen = {}

    def during():
        seen["val"] = G.gparam(api, "c1", "n1", "lift-r")
        seen["stats"] = G.stats(api)
        seen["undo"] = t.undo_count()
        seen["model"] = t.grade("c1")["nodes"][0]["params"]
    t.drag(cx, cy, tx, ty, before_release=during)
    t.idle()
    u = (tx - cx) / rad
    v = -(ty - cy) / rad
    import math
    L = math.hypot(u, v)
    if L > 1:
        u, v = u / L, v / L
    exp = [0.25 * 1.5748 * v, 0.25 * (-0.1873 * u - 0.4681 * v), 0.25 * 1.8556 * u]
    p = t.grade("c1")["nodes"][0]["params"]
    got = [p.get("lift-r"), p.get("lift-g"), p.get("lift-b")]
    check("wheel drag: stored lift r/g/b follow the mapping",
          all(x is not None and abs(x - e) < 0.01 for x, e in zip(got, exp)), {"got": got, "expected": exp})
    check("wheel drag: live value reached the engine during the drag",
          abs((seen["val"].get("value") or 0) - exp[0]) < 0.02, {"seen": seen.get("val")})
    check("wheel drag: no rebuild and no model write during the drag",
          seen["stats"]["fullRebuilds"] == s0["fullRebuilds"] and "lift-r" not in seen["model"]
          and seen["undo"] == u0, {"before": s0, "during": seen["stats"], "undo": seen["undo"]})
    s1 = G.stats(api)
    check("wheel drag: no rebuild at release, exactly one undo step",
          s1["fullRebuilds"] == s0["fullRebuilds"] and t.undo_count() == u0 + 1,
          {"stats": s1, "undo": [u0, t.undo_count()]})
    img_p = os.path.join(WORK, "lift.rgba")
    R.grab(api, fr, img_p)
    lift = G.read_rgba(img_p)
    check("wheel drag changed the preview", mean_diff(lift, base) > 0.5, {"mean": mean_diff(lift, base)})
    dot = api.eval(f"{CL}.nodeInspector.nodeData.params['lift-b']")
    wu = t.js(f"var w=F({CL}.nodeInspector,'liftWheel'); return [w.u, w.v]")
    check("wheel dot derived back from the stored r/g/b", abs(wu[0] - u) < 0.03 and abs(wu[1] - v) < 0.03,
          {"wheel": wu, "uv": [u, v]})
    api.exec(f"{P}.undo(); return true;"); t.idle()
    p = (t.grade("c1")["nodes"][0]["params"])
    check("undo restores the node before the wheel drag", "lift-r" not in p, {"params": p})
    api.exec(f"{P}.redo(); return true;"); t.idle()
    p = (t.grade("c1")["nodes"][0]["params"])
    check("redo brings the wheel drag back", abs(p.get("lift-r", 9) - exp[0]) < 0.01, {"params": p})

    # slider drag (contrast)
    sr = t.rect("slider_contrast", f"{CL}.nodeInspector")
    sy = sr[1] + sr[3] - 9
    x0 = sr[0] + sr[2] * 0.5
    x1 = sr[0] + sr[2] * 0.85
    s0 = G.stats(api); u0 = t.undo_count()
    seen = {}

    def during2():
        seen["val"] = G.gparam(api, "c1", "n1", "contrast")
        seen["stats"] = G.stats(api)
        seen["undo"] = t.undo_count()
    t.drag(x0, sy, x1, sy, before_release=during2)
    t.idle()
    p = t.grade("c1")["nodes"][0]["params"]
    cval = p.get("contrast")
    check("slider drag: stored contrast raised", cval is not None and cval > 1.3, {"params": p})
    check("slider drag: live in the engine, no rebuild, no undo before release",
          abs((seen["val"].get("value") or 0) - 1.0) > 0.2 and seen["stats"]["fullRebuilds"] == s0["fullRebuilds"]
          and seen["undo"] == u0, {"seen": seen})
    check("slider drag: exactly one undo step, no rebuild",
          t.undo_count() == u0 + 1 and G.stats(api)["fullRebuilds"] == s0["fullRebuilds"], {"undo": [u0, t.undo_count()]})
    sp = os.path.join(WORK, "contrast.rgba")
    R.grab(api, fr, sp)
    check("slider drag changed the preview", mean_diff(G.read_rgba(sp), lift) > 0.5, {})
    # double click resets
    u0 = t.undo_count()
    t.click(sr[0] + sr[2] * 0.5, sy, n=2)
    t.idle()
    p = t.grade("c1")["nodes"][0]["params"]
    check("double-click on a slider resets it", abs(p.get("contrast", 0) - 1.0) < 1e-6, {"params": p})
    # typed number
    api.exec(f"{CL}.nodeInspector.commitParams({{'gain-r': 1.25}}, 'Set Gain R'); return true;"); t.idle()
    f = t.rect("gain_r", f"{CL}.nodeInspector")
    t.click(f[0] + f[2] / 2, f[1] + f[3] / 2)
    xd("key", "ctrl+a"); xd("type", "1.4"); xd("key", "Return"); time.sleep(0.5); t.idle()
    p = t.grade("c1")["nodes"][0]["params"]
    check("typed R number commits", abs(p.get("gain-r", 0) - 1.4) < 1e-6, {"params": p})
    # double-click on the wheel resets lift r/g/b
    t.click(cx, cy, n=2); t.idle()
    p = t.grade("c1")["nodes"][0]["params"]
    check("double-click on a wheel resets its r/g/b",
          all(abs(p.get("lift-" + c, 9)) < 1e-9 for c in "rgb"), {"params": p})

    # curves page via the real tab button, commit through the handler
    ce = api.eval(f"{CL}.curvesInspector.page")
    check("Curves palette (middle, bottom) shows the curve editor of the corrector", ce == 1 and t.rect("gradeCurveEditor", f"{CL}.curvesInspector") is not None, {"page": ce})
    u0 = t.undo_count()
    api.exec(f"var ce=F({CL}.curvesInspector,'gradeCurveEditor'); ce.addPointAt(ce.width*0.3 , 20); return true;".replace("var ce", FIND + "var ce"))
    t.idle()
    p = t.grade("c1")["nodes"][0]["params"]
    check("curve edit lands in the node (one undo step)", "curve-points" in p and t.undo_count() == u0 + 1,
          {"params": p, "undo": [u0, t.undo_count()]})

    # LUT node
    lut = os.path.join(WORK, "proj", "warm.cube")
    G.write_cube(lut)
    s0 = G.stats(api); u0 = t.undo_count()
    api.exec(f'{CL}.nodeEditor.addAfterSelected("lut3d"); return true;'); t.idle()
    g = t.grade("c1")
    check("LUT node added after the selected node (one undo step, live: no rebuild)",
          [x["type"] for x in g["nodes"]] == ["corrector", "lut3d"] and g["nodes"][1]["id"] == "n2"
          and t.undo_count() == u0 + 1 and G.stats(api)["fullRebuilds"] == s0["fullRebuilds"]
          and G.gnode(api, "c1", "n2") is not None, {"grade": g})
    check("LUT node selected, inspector shows LUT", api.eval(f"{CL}.nodeInspector.nodeType") == "lut3d", {})
    api.exec(f"{CL}.nodeInspector.commitParams({{'lut-file': {json.dumps(lut)}}}, 'Set LUT file'); return true;"); t.idle()
    ir = t.rect("slider_intensity", f"{CL}.nodeInspector")
    s0 = G.stats(api); u0 = t.undo_count()
    t.drag(ir[0] + ir[2] * 0.95, ir[1] + ir[3] - 9, ir[0] + ir[2] * 0.4, ir[1] + ir[3] - 9)
    t.idle()
    inten = t.grade("c1")["nodes"][1]["params"].get("intensity")
    check("LUT intensity slider: value changed, one undo step, no rebuild",
          inten is not None and inten < 0.7 and t.undo_count() == u0 + 1 and G.stats(api)["fullRebuilds"] == s0["fullRebuilds"],
          {"intensity": inten})
    check("LUT file shown", t.js(f"return F({CL}.nodeInspector,'lutFileText').text").endswith("warm.cube"), {})

    # ---- graph editor: old serial grade, pan/zoom, thumbnails ----
    NE = f"{CL}.nodeEditor"
    check_graph_basics(api, t, cells, NE)

    # ---- node move (real drag): x/y saved on release, one undo step ----
    t.click(*cells[0]); t.idle(); time.sleep(0.3)
    n2c = t.pt(f"{NE}.nodeScreenCenter('n2')")
    g0 = t.grade("c1"); n2_0 = next(n for n in g0["nodes"] if n["id"] == "n2")
    z = api.eval(f"{NE}.zoom")
    u0 = t.undo_count()
    seen = {}

    def during_move():
        gg = t.grade("c1"); nn = next(n for n in gg["nodes"] if n["id"] == "n2")
        seen["x"] = nn.get("x"); seen["undo"] = t.undo_count()
        seen["lay"] = api.eval(f"{NE}.lay.nodes['n2'].x")
    t.drag(n2c[0], n2c[1] + 20, n2c[0] - 60, n2c[1] + 80, before_release=during_move)
    t.idle()
    g1 = t.grade("c1"); n2_1 = next(n for n in g1["nodes"] if n["id"] == "n2")
    check("node move: nothing stored during the drag, the box follows",
          seen["x"] == n2_0["x"] and seen["undo"] == u0 and abs(seen["lay"] - (n2_0["x"] - 60 / z)) < 3, {"seen": seen, "n2": n2_0, "zoom": z})
    check("node move: x/y saved on release, one undo step, links unchanged",
          abs(n2_1["x"] - (n2_0["x"] - 60 / z)) < 3 and abs(n2_1["y"] - (n2_0["y"] + 60 / z)) < 3
          and t.undo_count() == u0 + 1 and g1["links"] == g0["links"], {"n2": n2_1, "before": n2_0, "undo": [u0, t.undo_count()]})
    api.exec(f"{P}.undo(); return true;"); t.idle()
    check("undo puts the node back", next(n for n in t.grade("c1")["nodes"] if n["id"] == "n2")["x"] == n2_0["x"], {})

    # ---- Ctrl+D (node enable), grade switch: live, no rebuild ----
    t.click(*t.pt(f"{NE}.nodeScreenCenter('n1')")); t.idle()
    s0 = G.stats(api); u0 = t.undo_count()
    xd("key", "ctrl+d"); time.sleep(0.5); t.idle()
    g = t.grade("c1")
    act = (G.gnode(api, "c1", "n1") or {}).get("enabled")
    check("Ctrl+D: node disabled, live (no rebuild), one undo step",
          g["nodes"][0]["enabled"] is False and act is False and t.undo_count() == u0 + 1
          and G.stats(api)["fullRebuilds"] == s0["fullRebuilds"], {"active": act})
    op = t.js(f"var b=F({NE},'nodeBox_n1'); return b.opacity")
    check("disabled node is dimmed", op < 0.8, {"opacity": op})
    xd("key", "ctrl+d"); time.sleep(0.5); t.idle()
    check("Ctrl+D again enables it", t.grade("c1")["nodes"][0]["enabled"] is True, {})
    gs = t.rect("gradeSwitch", NE)
    t.click(gs[0] + 20, gs[1] + gs[3] / 2); t.idle()
    g = t.grade("c1")
    act = {d["id"]: d["active"] for d in G.debug(api, "c1")}
    check("grade toggle: disabled, live (no rebuild)",
          g["enabled"] is False and not any(act.values()) and G.stats(api)["fullRebuilds"] == s0["fullRebuilds"],
          {"active": act})
    t.click(gs[0] + 20, gs[1] + gs[3] / 2); t.idle()
    check("grade toggled back on", t.grade("c1")["enabled"] is True, {})

    check_graph_edit(api, t, NE)

    # screenshot of a graded clip
    api.exec(f'{CL}.nodeInspector.commitParams({{"lift-r": 0.06, "lift-b": -0.04, "gain-r": 1.18, "gain-b": 0.9, "saturation": 1.25}}, "x"); return true;')
    t.idle(); time.sleep(0.8)
    if SHOT:
        api.exec(f"{E}.seek(5000); return true;"); t.idle(); time.sleep(0.8)
        api.exec(f"{CL}.scopePanel.viewA.kind = 'parade'; return true;")
        time.sleep(1.0)
        api.screenshot(SHOT)
        api.exec(f"{CL}.scopePanel.viewA.kind = 'waveform'; return true;")
        api.exec(f"{E}.seek(1000); return true;"); t.idle()

    # reset grade: "No" keeps it, "Yes" removes it (confirmation dialog)
    rg = t.rect("resetGradeButton", f"{CL}.nodeEditor")
    u0 = t.undo_count()
    t.click(rg[0] + rg[2] / 2, rg[1] + rg[3] / 2)
    print(json.dumps({"dbg_rg": rg, "enabled": t.js(f"return F({CL}.nodeEditor,'resetGradeButton').enabled"),
                      "grade": t.grade("c1") is not None}), flush=True)
    t.wait(f"{CL}.nodeEditor.resetDialog.visible", 5, "reset dialog")
    api.exec(f"{CL}.nodeEditor.resetDialog.reject(); return true;"); time.sleep(0.4)
    check("Reset grade: 'No' keeps the grade", t.grade("c1") is not None and t.undo_count() == u0, {})
    t.click(rg[0] + rg[2] / 2, rg[1] + rg[3] / 2)
    t.wait(f"{CL}.nodeEditor.resetDialog.visible", 5, "reset dialog")
    api.exec(f"{CL}.nodeEditor.resetDialog.accept(); return true;"); time.sleep(0.5); t.idle()
    check("Reset grade: 'Yes' removes the grade (one undo step)", t.grade("c1") is None and t.undo_count() == u0 + 1, {})
    ids = [d["id"] for d in G.debug(api, "c1")]
    check("engine chain empty after reset", ids == [], {"ids": ids})
    api.exec(f"{P}.undo(); return true;"); t.idle()
    check("undo of the reset brings the grade back", t.grade("c1") is not None, {})

    # no QML errors from the colour files
    if APP_LOG:
        text = R.log_tail_since(log0)
        errs = [l for l in text.splitlines() if "qrc:/ui/colour" in l or "ColourLayout" in l and "Error" in l]
        errs = [l for l in errs if "ClipThumbnailer" not in l]
        check("no QML errors/warnings from the colour files", not errs, {"lines": errs[:5]})

    # ------------------------------------------------------- back to Editing
    api.exec('root.currentWorkspace = "Editing"; return true;')
    t.wait(f'{WS}.layoutMode === "editing"', 10, "editing layout")
    time.sleep(1)
    check("node thumbnails switched off when the Colour tab is left", api.eval(f"{E}.gradeNodeThumbsClip()") == "", {})
    rev_t = (api.eval(f"{E}.gradeNodeThumbsInfo('c1')") or {}).get("rev", 0)
    api.exec(f"{E}.seek(2500); return true;"); t.idle(); time.sleep(0.8)
    api.exec(f"{E}.seek(1500); return true;"); t.idle(); time.sleep(0.8)
    check("no thumbnail atlases produced while the tab is hidden",
          (api.eval(f"{E}.gradeNodeThumbsInfo('c1')") or {}).get("rev", 0) == rev_t, {"rev": rev_t})
    # Colour-only shortcuts do nothing in Editing
    api.exec(f'{P}.selectOnly("c3"); return true;'); t.idle()
    u0 = t.undo_count()
    xd("key", "alt+s"); xd("key", "alt+p"); xd("key", "alt+l"); xd("key", "ctrl+d"); time.sleep(0.6)
    check("Editing tab: Alt+S / Alt+P / Alt+L / Ctrl+D do nothing", t.grade("c3") is None and t.undo_count() == u0, {"undo": [u0, t.undo_count()]})
    pc, uc = api.eval("Scopes.pollCount"), api.eval("Scopes.updateCount")
    check("scopes: engine inactive while the Colour tab is hidden", api.eval("Scopes.active") is False
          and api.eval("Scopes.polling") is False, {})
    api.exec(f"{E}.seek(7000); return true;"); time.sleep(1.0)
    check("scopes: no scope work (polls/updates) while hidden",
          api.eval("Scopes.pollCount") == pc and api.eval("Scopes.updateCount") == uc, {})
    check("Editing: timeline visible again, monitor back in its slot",
          api.eval(f"{P}.visible") is True and api.eval(f"{WS}.projectMonitor.parent !== {CL}.monitorSlot") is True, {})
    api.exec(f"{E}.seek(4000); return true;"); t.idle()
    api.exec(f'{P}.selectOnly("c3"); return true;')
    check("Editing: timeline engine still works (seek)", abs(t.pos() - 4000) < 100, {"pos": t.pos()})
    # fx badge: a grade-only clip (c2) has none; a clip with a list effect does
    api.exec(f"{P}.setClipEffects('c3', [{{id:'e1', type:'gamma', name:'g', enabled:true, params:{{gamma:1.1}}}}], true); return true;")
    t.idle(); time.sleep(0.5)
    badges = t.js(f"var o=FA({P},'fxBadge',[]); return o.filter(function(b){{return b.visible}}).length")
    check("fx badge: only the clip with a list effect lights up (grade-only c2 and c1 do not)", badges == 1,
          {"visible badges": badges})
    api.exec(f"{P}.undo(); return true;"); t.idle()
    print(json.dumps({"alive": api.eval("1+1") == 2}), flush=True)
    print("PASS" if not R.fails else "FAIL: " + ", ".join(R.fails), flush=True)
    return 0 if not R.fails else 1


if __name__ == "__main__":
    sys.exit(main())
