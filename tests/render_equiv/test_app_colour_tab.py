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
sys.path.insert(0, os.path.join(HERE, ".."))
from gcs_api import GcsApi  # noqa: E402
import numpy as np  # noqa: E402
import test_app_render as R  # noqa: E402
import common_project  # noqa: E402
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


API = None              # the connection, for settle()
QUIET = ("(function(){ try { var e = %s; return !e || (e.commitStats().inFlight === false && !e.isSeeking()) }"
         " catch (x) { return true } })()" % E)
SETTLE = {"n": 0, "ms": 0, "busy": {}}
_last_click = [0.0, None]
_at = [None]


def settle(delayed=False):
    """The app has handled the input / call before this and is at rest (no fixed waiting).
    delayed: its delayed steps too (debounced save, node pictures, end of a wheel burst)."""
    # returns as soon as the app rests; the long limit is for llvmpipe (the test display's GL), which
    # compiles a shader for seconds at a feature's first use (Mid/Detail: 4-6 s; real GPUs: a few ms)
    r = API.settle(quiet=QUIET, delayed=delayed, timeout=30)
    SETTLE["n"] += 1
    SETTLE["ms"] += r["ms"]
    if not r["rest"]:
        SETTLE["busy"][r["busy"]] = SETTLE["busy"].get(r["busy"], 0) + 1


def xd(*a):
    if a[0] == "mousemove":
        _at[0] = tuple(map(int, a[1:3]))
    # two separate clicks on the same spot must not become a double click: the one real time limit here
    if a[0] in ("click", "mousedown") and str(a[-1]) == "1" and "--repeat" not in a:
        gap = time.monotonic() - _last_click[0]
        if _last_click[1] == _at[0] and gap < 0.45 and not _double[0]:
            time.sleep(0.45 - gap)
        _last_click[:] = [time.monotonic(), _at[0]]
    subprocess.run(["xdotool", *map(str, a)], check=True)


_double = [False]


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
        json.dump(common_project.to_timelines(proj), f, indent=2)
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

    def idle(self, delayed=False):
        settle(delayed)

    def wait(self, expr, timeout=20, what=""):
        self.api.wait_for(expr, timeout)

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
        xd("mousemove", int(x0), int(y0)); settle()
        xd("mousedown", 1)
        for i in range(1, steps + 1):
            xd("mousemove", int(x0 + (x1 - x0) * i / steps), int(y0 + (y1 - y0) * i / steps))
            settle()
        time.sleep(hold)
        if before_release:
            before_release()
        xd("mouseup", 1)
        settle()

    def click(self, x, y, n=1):
        xd("mousemove", int(x), int(y)); settle()
        if n > 1:
            _double[0] = True
            xd("click", "--repeat", n, "--delay", 60, 1)
            _double[0] = False
        else:
            xd("click", 1)
        settle()


HW_PREFIXES = ("nv", "va")


def is_sw_decoder(name):
    """Decoder factory names of the GPU plugins: nvh264dec, vah264dec, varenderD129h264dec ..."""
    return not name.startswith(HW_PREFIXES)


def saved(path):
    """Waits until grabToImage has written the whole picture (the file is there before its content)."""
    from PIL import Image
    for _ in range(100):
        try:
            Image.open(path).load()
            return True
        except OSError:
            settle()
    return False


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
    settle()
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
        settle()
        seq[0] += 1
        ms = 100 + 7 * seq[0]
        n0 = api.eval("ClipThumbs.producedCount")
        url = api.eval(f"ClipThumbs.url({json.dumps(media)}, {ms}, 97)")
        api.exec(f"""var o = Qt.createQmlObject('import QtQuick; Image {{ objectName: "devProbe"; visible: false; asynchronous: true; cache: false }}', {WS});
                     o.source = {json.dumps(url)}; return true;""")
        t.wait(f"ClipThumbs.producedCount > {n0}", 30, "fresh thumbnail")
        settle()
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
        settle()
        dec, dev = decode_with(gpu_ids[0])
        check("CPU backend selected: GPU device chosen, thumbnails still avdec_*",
              api.eval("Backend.cpuMode") is True and dev == "cpu" and dec.startswith("avdec_"), {"dec": dec, "dev": dev})
        api.exec(f'Backend.preferredDecoder = {json.dumps(pref)}; return true;')
        settle(True)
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
    # inside the header bar, between the zoom combo (left edge) and the title
    zr = api.eval(f"(function(){{function F(o,n){{if(!o)return null;if(o.objectName===n)return o;var c=o.children||[];"
                  f"for(var i=0;i<c.length;i++){{var q=F(c[i],n);if(q)return q}}return null}}"
                  f"var z=F({CL}.monitorSlot,'monitorZoomCombo'); if(!z) return null; var p=z.mapToItem(null,z.width,0); return p.x}})()")
    bx = int(zr) + 6 if zr else x0 + 4
    box = im.crop((bx, y0 + 8, bx + 50, y0 + 22))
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
    check_parade_settings(api, t)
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
    settle()
    v1 = sstat(api, "vectorscope"); w1 = sstat(api, "waveform")
    check("scopes: grade change at a paused frame moves the vectorscope", abs(v1["sum"] - v0["sum"]) > 0.05 * v0["sum"]
          or v1["lit"] > v0["lit"] * 1.1 or abs(v1["meanX"] - v0["meanX"]) > 0.005, {"v0": v0, "v1": v1})
    check("scopes: grade change at a paused frame changes the waveform",
          abs(w1["sum"] - w0["sum"]) > 0.03 * w0["sum"] or abs(w1["meanY"] - w0["meanY"]) > 0.005, {"w0": w0, "w1": w1})
    api.exec(f"{P}.undo(); return true;"); t.idle()
    # kind selector + 2-up
    api.exec(f"{CL}.scopePanel.viewA.kind = 'parade'; return true;"); settle()
    check("scopes: selector switches the shown kind",
          t.js(f"return F({CL}.scopePanel,'scopeImage').source.toString().indexOf('/parade/')>0") is True, {})
    names = api.eval(f"{CL}.scopePanel.viewA.kindNames")
    check("scopes: combo order like Resolve (Parade, Waveform, Vectorscope, Histogram, CIE Chromaticity)",
          names == ["Parade", "Waveform", "Vectorscope", "Histogram", "CIE Chromaticity"], {"names": names})
    # CIE scope: shown through the real combo, saturation spreads / shrinks the plot
    cb = t.rect("scopeKindBox", f"{CL}.scopePanel")
    t.click(cb[0] + cb[2] / 2, cb[1] + cb[3] / 2)
    settle()
    it = t.js(f"var c=F({CL}.scopePanel,'scopeKindBox'); var d=c.popup.contentItem.itemAtIndex? c.popup.contentItem.itemAtIndex(4):null; if(!d) return null; var p=d.mapToGlobal(d.width/2,d.height/2); return [p.x,p.y]")
    if it:
        t.click(*it)
    else:
        api.exec(f"{CL}.scopePanel.viewA.kind = 'cie'; return true;")
    settle()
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
        settle()
        st = sstat(api, "cie")
        cl[v] = st
    check("scopes: CIE plot spreads with more saturation and shrinks with less",
          cl[2.0]["d65dist"] > cl[1.0]["d65dist"] * 1.02 and cl[0.2]["d65dist"] < cl[1.0]["d65dist"] * 0.8, {"d65dist": {k: v["d65dist"] for k, v in cl.items()}})
    api.exec(f"{P}.undo(); {P}.undo(); {P}.undo(); return true;"); t.idle()
    # "..." settings menu: only the vectorscope has options; skin tone line, 2x zoom, 75/100% targets
    check("scopes: '...' menu disabled for a scope without options (CIE)",
          t.js(f"return F({CL}.scopePanel,'scopeMoreButton').enabled") is False, {})
    api.exec(f"{CL}.scopePanel.viewA.kind = 'vectorscope'; return true;"); settle()
    seek_wait(api, t, 5000); settle()
    v1 = sstat(api, "vectorscope")
    mb = t.rect("scopeMoreButton", f"{CL}.scopePanel")
    t.click(mb[0] + mb[2] / 2, mb[1] + mb[3] / 2); settle()
    def menu_click(name):
        idx = {"scopeSkinTone": 0, "scopeZoom2x": 1, "scopeTargets75": 3, "scopeTargets100": 4}[name]
        p = t.js(f"var mm={CL}.scopePanel.moreMenu; if(!mm.opened) return null; var m=mm.itemAt({idx}); if(!m||m.objectName!=='{name}') return null;"
                 " var q=m.mapToGlobal(m.width/2,m.height/2); return [q.x,q.y]")
        if p: t.click(*p); settle()
        return p is not None
    rev = api.eval("Scopes.revision")
    opened = menu_click("scopeZoom2x")
    if opened:
        R.wait_until(lambda: api.eval("Scopes.revision") > rev, 10, "vectorscope update after 2x zoom")
    settle()
    v2 = sstat(api, "vectorscope")
    spread = lambda st: abs(st["meanX"] - 0.5) + abs(st["meanY"] - 0.5)
    check("scopes: '...' menu 2x Zoom doubles the vectorscope scale",
          opened and api.eval("Scopes.vectorZoom") == 2 and spread(v2) > spread(v1) * 1.25,   # points past the edge drop out: not exactly 2x
          {"opened": opened, "zoom": api.eval("Scopes.vectorZoom"), "spread1": spread(v1), "spread2": spread(v2)})
    t.click(mb[0] + mb[2] / 2, mb[1] + mb[3] / 2); settle()
    ok_skin = menu_click("scopeSkinTone")
    t.click(mb[0] + mb[2] / 2, mb[1] + mb[3] / 2); settle()
    ok_t = menu_click("scopeTargets100")
    check("scopes: '...' menu skin tone indicator and 100% targets",
          ok_skin and ok_t and api.eval(f"{CL}.scopePanel.viewA.skinTone") is True and api.eval(f"{CL}.scopePanel.viewA.targets") == 100,
          {"skin": ok_skin, "targets": ok_t})
    if SHOT:
        api.screenshot(SHOT.replace(".png", "_vectorscope.png"))
    saved = [api.eval('String(Backend.getSetting("scopes/vectorSkinTone", ""))'), api.eval('Number(Backend.getSetting("scopes/vectorTargets", 0))'),
             api.eval('Number(Backend.getSetting("scopes/vectorZoom", 0))')]
    check("scopes: vectorscope options are remembered (settings)", saved == ["true", 100, 2], {"saved": saved})
    api.exec(f"Scopes.vectorZoom = 1; {CL}.scopePanel.viewA.skinTone = false; {CL}.scopePanel.viewA.targets = 75; return true;")
    # cost numbers
    print(json.dumps({"scopeCost": {"avgReadbackMs": api.eval("Scopes.avgReadbackMs"),
                                    "avgComputeMs": api.eval("Scopes.avgComputeMs"),
                                    "srcWidth": api.eval("Scopes.sourceWidth"),
                                    "updates": api.eval("Scopes.updateCount")}}), flush=True)
    # cost at Full vs Half preview (last update after a seek at each scale)
    cost = {}
    for denom, name in ((1, "full"), (2, "half")):
        api.exec(f"{E}.setPreviewScale({denom}); return true;"); settle(True)
        seek_wait(api, t, 2200 + denom * 300); settle()
        cost[name] = {"readbackMs": api.eval("Scopes.readbackMs"), "computeMs": api.eval("Scopes.computeMs"),
                      "srcWidth": api.eval("Scopes.sourceWidth")}
    api.exec(f"{E}.setPreviewScale(1); return true;"); settle(True)
    print(json.dumps({"scopeCostByPreviewScale": cost}), flush=True)
    # playback: scopes update, throttled to <= 5 Hz; cadence with scopes on vs off
    # frame counter: distinct preview PTS values seen by a 4 ms GUI timer
    api.exec("var o = Qt.createQmlObject('import QtQuick; Item { objectName: \"fsCounter\"; property int n: 0;"
             " property var eng: null; property real last: -5; Timer { interval: 4; repeat: true; running: true;"
             " onTriggered: { if (!parent.eng) return; var p = parent.eng.lastCanvasPtsNs();"
             " if (p !== parent.last) { parent.last = p; parent.n++ } } } }', root.contentItem);"
             f" o.eng = {E}; return true;")

    def play_run(sec):
        api.exec(f"{E}.seek(200); return true;"); t.idle()
        u0 = api.eval("Scopes.updateCount"); f0 = t.js("return F(root.contentItem,'fsCounter').n"); p0 = t.pos()
        t0 = time.time()
        api.exec(f"{E}.play(); return true;")
        time.sleep(sec)
        u1 = api.eval("Scopes.updateCount"); f1 = t.js("return F(root.contentItem,'fsCounter').n"); p1 = t.pos()
        dt = time.time() - t0
        api.exec(f"{E}.pause(); return true;"); settle()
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
    TW = api.eval("Scopes.paradeTraceWidth")
    TO = (PW - TW) // 2                     # the trace is centred in its panel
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
            cols = sorted({c * (PW + gap) + TO + min(TW - 1, x * TW // sw) for x in range(lo, hi)})
            yl = int(round((255 - lvl) / 255 * (PH - 1)))
            for col in cols:
                win = pa[max(0, yl - 2): yl + 3, col, c]
                if win.max() < 60:
                    bad.append((a, c, lvl, col))
    check("parade bars: every bar is a flat horizontal segment at its level in each channel panel",
          ok is True and len(bars) >= 7 and not bad, {"bars": bars, "bad": bad[:12], "nbad": len(bad)})


def check_parade_settings(api, t):
    """Resolve-like parade: trace half a panel wide and centred, white baseline side segments (none with
    Extents), the settings menu (RGB / YRGB / YCbCr, Colorize, Extents, Parade, Graticule, reference
    levels, Reset View)."""
    import numpy as np
    from PIL import Image
    sp = f"{CL}.scopePanel"
    api.exec(f"{sp}.viewA.kind = 'parade'; {sp}.resetParadeView(); return true;")
    settle()

    def grab(tag, rev0=None):
        if rev0 is not None:
            R.wait_until(lambda: api.eval("Scopes.revision") > rev0, 10, f"scope revision ({tag})")
            settle()
        pp = os.path.join(WORK, f"parade_{tag}.png")
        assert api.eval(f"Scopes.saveImage('parade', {json.dumps(pp)})") is True
        return np.array(Image.open(pp).convert("RGB")).astype(int)

    def geom():
        n, g, tw = api.eval("Scopes.paradePanels"), api.eval("Scopes.paradeGap"), api.eval("Scopes.paradeTraceWidth")
        return n, g, tw

    def setp(expr):
        rev = api.eval("Scopes.revision")
        api.exec(f"{expr}; return true;")
        return rev

    def menu_item_xy(name):
        return t.js(f"var it=F({sp}.paradeMenu.contentItem,{json.dumps(name)}); if(!it) return null;"
                    " var p=it.mapToGlobal(it.width/2,it.height/2); return [p.x,p.y]")

    # --- layout: trace ~ half a panel, centred; wide black gaps between the traces; white baseline segments
    pa = grab("rgb")
    n, g, tw = geom()
    PW = (pa.shape[1] - (n - 1) * g) // n
    lit = pa[:-1].sum(axis=2).max(axis=0) > 30
    spans = []
    for c in range(n):
        x0 = c * (PW + g)
        cols = np.nonzero(lit[x0:x0 + PW])[0]
        spans.append((int(cols.min()), int(cols.max())) if len(cols) else None)
    ok = n == 3 and all(sp_ is not None for sp_ in spans)
    ratio = [(sp_[1] - sp_[0] + 1) / PW for sp_ in spans if sp_]
    off = [(sp_[0], PW - 1 - sp_[1]) for sp_ in spans if sp_]
    check("parade: each trace is about half of its panel wide and centred (wide black gaps between R, G, B)",
          ok and all(0.35 <= r_ <= 0.52 for r_ in ratio) and all(abs(a - b) <= 4 and a > PW * 0.2 for a, b in off),
          {"n": n, "PW": PW, "TW": tw, "spans": spans, "ratio": ratio})
    # (the light line at 0 in Resolve's screenshots is Show Reference Levels at its default Low 0 - not part
    # of the trace image)
    check("parade: no baseline drawn into the trace image (the gaps between panels stay black)",
          int(pa[-1][PW + 1:PW + g - 1].max()) < 40 if g > 2 else True, {})
    # --- Extents: the baseline goes back to the graticule; a faint envelope outline (min / max per column,
    # joined, vertical edges at both ends of the trace) appears
    rev = setp("Scopes.paradeExtents = true")
    pe = grab("ext", rev)
    gapE = int(pe[-1][PW + 1:PW + g - 1].max()) if g > 2 else 0
    x0 = (PW - tw) // 2
    edge = pe[:-1, x0:x0 + 3].max(axis=1)
    check("parade: Extents on - no light baseline in the gaps, a faint outline with a vertical edge at the trace's start",
          gapE < 60 and (edge > 30).sum() > pe.shape[0] * 0.5 and pe[:-1].max() <= 255,
          {"gapBaseMax": gapE, "edgeRows": int((edge > 30).sum()), "rows": int(pe.shape[0])})
    setp("Scopes.paradeExtents = false")
    # --- Colorize off: grey traces
    rev = setp("Scopes.paradeColorize = false")
    pc = grab("mono", rev)
    body = pc[:-1]
    check("parade: Colorize off draws every trace white / grey (R = G = B)",
          body.max() > 100 and np.abs(body[..., 0] - body[..., 1]).max() <= 2 and np.abs(body[..., 1] - body[..., 2]).max() <= 2,
          {"max": int(body.max())})
    setp("Scopes.paradeColorize = true")
    # --- Parade level: right brighter, 0 black
    rev = setp("Scopes.paradeLevel = 1.0")
    pb = grab("bright", rev)
    rev = setp("Scopes.paradeLevel = 0.0")
    p0 = grab("dark", rev)
    check("parade: Parade slider right = brighter, at 0 the traces are black",
          pb[:-1].sum() > pa[:-1].sum() * 1.03 and p0[:-1].max() <= 2, {"bright": int(pb[:-1].sum()), "mid": int(pa[:-1].sum()), "zeroMax": int(p0[:-1].max())})
    setp("Scopes.paradeLevel = 0.5")
    # --- YRGB / YCbCr panel counts
    for mode, name, want in ((1, "YRGB", 4), (2, "YCbCr", 3)):
        rev = setp(f"Scopes.paradeMode = {mode}")
        pm = grab(name.lower(), rev)
        n2, g2, tw2 = geom()
        PW2 = (pm.shape[1] - (n2 - 1) * g2) // n2
        lit2 = pm[:-1].sum(axis=2).max(axis=0) > 30
        pan = [bool(lit2[c * (PW2 + g2): c * (PW2 + g2) + PW2].any()) for c in range(n2)]
        yw = pm[:-1, :PW2][pm[:-1, :PW2].sum(axis=2) > 200]
        if mode == 1:
            check(f"parade: {name} shows {want} panels, the first (Y) is white / grey",
                  n2 == want and all(pan) and len(yw) > 20 and np.abs(yw[:, 0] - yw[:, 2]).max() <= 6, {"n": n2, "lit": pan})
        else:
            # Resolve: Y in the picture's colours; Cb blue above the middle / yellow below; Cr red above / cyan below
            H2 = pm.shape[0] - 1

            def mean_col(c, top):
                blk = pm[(slice(2, H2 // 2 - 6) if top else slice(H2 // 2 + 6, H2 - 2)), c * (PW2 + g2): c * (PW2 + g2) + PW2]
                px = blk[blk.sum(axis=2) > 90]
                return px.mean(axis=0).tolist() if len(px) > 5 else None
            cbu, cbd, cru, crd = mean_col(1, True), mean_col(1, False), mean_col(2, True), mean_col(2, False)
            ychroma = float(np.abs(yw[:, 0] - yw[:, 2]).mean()) if len(yw) else 0
            ok = (n2 == want and all(pan) and ychroma > 8 and cbu and cbd and cru and crd
                  and cbu[2] > cbu[0] + 15 and cbd[0] > cbd[2] + 15 and cru[0] > cru[1] + 15 and crd[1] > crd[0] + 15)
            check("parade: YCbCr - Y in the picture's colours, Cb blue / yellow, Cr red / cyan (Resolve)", ok,
                  {"n": n2, "lit": pan, "Ychroma": ychroma, "CbUp": cbu, "CbDown": cbd, "CrUp": cru, "CrDown": crd})
    setp("Scopes.paradeMode = 0")
    ic = t.js(f"var b=F({sp},'scopeParadeSettingsButton'); return [String(b.icon.source), b.display]")
    check("parade settings button: an SVG icon, centred by the button (IconOnly)",
          ic[0].endswith("settings-sliders.svg") and ic[1] == 0, {"icon": ic})
    # --- graticule: far left hides the numbers, otherwise only fades
    api.exec(f"{sp}.viewA.gratLevel = 0.2; return true;"); settle()
    fade = t.js(f"var l=F({sp},'scopeLevelLabel'); return !!l && l.opacity === 1 && l.visible")
    api.exec(f"{sp}.viewA.gratLevel = 0; return true;"); settle()
    hidden = t.js(f"return !F({sp},'scopeLevelLabel')")
    api.exec(f"{sp}.viewA.gratLevel = 0.5; return true;"); settle()
    check("parade: the scale numbers keep their colour while the Graticule slider dims the lines; 0 hides them",
          fade is True and hidden is True and t.js(f"return !!F({sp},'scopeLevelLabel')") is True, {"fade": fade, "hidden": hidden})
    # --- reference level lines at Low / High
    api.exec(f"{sp}.viewA.showRef = true; {sp}.viewA.refLow = 300; {sp}.viewA.refHigh = 700; return true;"); settle()
    ys = t.js(f"var a=F({sp},'scopeRefLow'), b=F({sp},'scopeRefHigh'); if(!a||!b) return null;"
              f" var h=F({sp},'scopeImage').height; return [a.y, b.y, h]")
    want = [round((1 - v / 1023) * (ys[2] - 1)) for v in (300, 700)] if ys else None
    check("parade: Show Reference Levels draws two lines at Low and High", ys is not None and abs(ys[0] - want[0]) <= 1 and abs(ys[1] - want[1]) <= 1,
          {"ys": ys, "want": want})
    # --- the real menu: open with the button, click YRGB, Show Reference Levels is on; Reset View restores the defaults
    bt = t.rect("scopeParadeSettingsButton", sp)
    t.click(bt[0] + bt[2] / 2, bt[1] + bt[3] / 2); settle()
    opened = api.eval(f"{sp}.paradeMenu.opened")
    ym = menu_item_xy("scopeParadeModeYRGB")
    if ym:
        t.click(*ym); settle()
    check("parade: settings button opens the menu; YRGB clicked in it switches to 4 panels",
          opened is True and ym is not None and api.eval("Scopes.paradeMode") == 1, {"opened": opened, "ym": ym})
    if SHOT:
        api.screenshot(SHOT.replace(".png", "_parade_menu.png"))
    saved = [api.eval('Number(Backend.getSetting("scopes/paradeMode", -1))'), api.eval('Number(Backend.getSetting("scopes/refHigh", -1))')]
    check("parade: settings are remembered (QSettings)", saved == [1, 700], {"saved": saved})
    # --- mouse wheel over the settings sliders (real X wheel events)
    lv0, rl0 = api.eval("Scopes.paradeLevel"), api.eval(f"{sp}.viewA.refLow")
    lc, rc = menu_item_xy("scopeParadeLevel"), menu_item_xy("scopeRefLowSlider")
    xd("mousemove", int(lc[0]), int(lc[1])); settle()
    xd("click", "--repeat", 5, "--delay", 40, 4); settle(True)
    lv1 = api.eval("Scopes.paradeLevel")
    xd("mousemove", int(rc[0]), int(rc[1])); settle()
    xd("click", "--repeat", 4, "--delay", 40, 5); settle(True)
    rl1 = api.eval(f"{sp}.viewA.refLow")
    check("wheel over the Parade slider: 5 notches up = +0.05; over Low (step 1): 4 notches down = -4",
          abs(lv1 - (lv0 + 0.05)) < 0.002 and rl1 == rl0 - 4, {"level": [lv0, lv1], "refLow": [rl0, rl1]})
    rs = menu_item_xy("scopeParadeReset")
    if rs:
        t.click(*rs); settle()
    st = api.eval(f"JSON.stringify([Scopes.paradeMode, Scopes.paradeColorize, Scopes.paradeExtents, Scopes.paradeLevel,"
                  f" {sp}.viewA.gratLevel, {sp}.viewA.showRef, {sp}.viewA.refLow, {sp}.viewA.refHigh])")
    check("parade: Reset View restores RGB, Colorize on, Extents off, Parade / Graticule middle, reference levels off 0..1023",
          rs is not None and json.loads(st) == [0, True, False, 0.5, 0.5, False, 0, 1023], {"state": st})
    api.exec(f"{sp}.paradeMenu.close(); return true;"); settle()


def menu_item(api, t, i):
    return t.js(f"var m={CL}.thumbnailStrip.contextMenu; var it=m.itemAt({i}); var p=it.mapToGlobal(it.width/2,it.height/2);"
                " return [p.x,p.y,it.enabled,it.text]")


def menu_click(api, t, menu, text, sub=None, must=True):
    """Real click on the item `text` of a Qt Quick Menu (expression `menu`); with `sub`: open the
    submenu item `text` first, then click `sub` in it. Returns the item's [x, y, enabled, visible]."""
    def find(m, label):
        return t.js(f"var m={m}; for(var i=0;i<m.count;i++){{var it=m.itemAt(i); if(it.text==={json.dumps(label)}){{"
                    "var p=it.mapToGlobal(it.width/2,it.height/2); return [p.x,p.y,it.enabled,it.visible]} } return null")
    r = find(menu, text)
    check(f"menu has '{text}'" + (f" > '{sub}'" if sub else ""), r is not None and (sub or (r[2] and r[3]) or not must), {"r": r})
    if r is None:
        return None
    t.click(r[0], r[1]); settle()
    if sub:
        sm = f"(function(){{var m={menu}; for(var i=0;i<m.count;i++) if(m.itemAt(i).text==={json.dumps(text)}) return m.itemAt(i).subMenu}})()"
        r2 = find(sm, sub)
        check(f"submenu '{text}' has '{sub}'", r2 is not None and r2[2] and r2[3], {"r": r2})
        if r2 is None:
            return None
        t.click(r2[0], r2[1]); r = r2
    t.idle()
    return r


def right_click(t, xy):
    xd("mousemove", int(xy[0]), int(xy[1])); settle()
    xd("click", 3)
    settle()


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
    xd("key", "Escape"); settle()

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
    settle()


def check_graph_basics(api, t, cells, NE):
    """Old links-less grade shown as a chain, pan / zoom / Fit, node thumbnails."""
    # c2's grade has no "links": a serial chain src -> n1 -> out, nothing rewritten on open
    u0 = t.undo_count()
    t.click(*cells[2]); t.idle(True)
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
    t.click(*cells[0]); t.idle()
    check("thumbnails follow the selected clip", api.eval(f"{E}.gradeNodeThumbsClip()") == "c1", {})
    # pan / zoom / Fit
    cv = t.rect("nodeCanvas", NE)
    z0 = api.eval(f"{NE}.zoom"); px0 = api.eval(f"{NE}.panX")
    xd("mousemove", int(cv[0] + cv[2] * 0.5), int(cv[1] + cv[3] * 0.5)); settle()
    xd("click", 4); settle(); xd("click", 4); settle()
    z1 = api.eval(f"{NE}.zoom")
    check("wheel zooms the canvas", z1 > z0 * 1.2, {"z0": z0, "z1": z1})
    xd("click", 5); xd("click", 5); xd("click", 5); xd("click", 5); settle()
    z2 = api.eval(f"{NE}.zoom")
    check("wheel down zooms out", z2 < z1, {"z1": z1, "z2": z2})
    p0 = api.eval(f"[{NE}.panX, {NE}.panY]")
    u0 = t.undo_count()
    t.drag(cv[0] + 6, cv[1] + 6, cv[0] + 56, cv[1] + 36)
    p1 = api.eval(f"[{NE}.panX, {NE}.panY]")
    check("drag on empty space pans (no undo step)", abs(p1[0] - p0[0] - 50) < 3 and abs(p1[1] - p0[1] - 30) < 3
          and t.undo_count() == u0, {"p0": p0, "p1": p1})
    # middle-button drag pans too
    xd("mousemove", int(cv[0] + 100), int(cv[1] + 10)); settle()
    xd("mousedown", 2)
    for i in range(1, 8):
        xd("mousemove", int(cv[0] + 100 - 4 * i), int(cv[1] + 10 + 2 * i)); settle()
    xd("mouseup", 2); settle()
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
    G.set_grade(api, "c1", g, "graph test"); t.idle()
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
    xd("key", "Delete"); t.idle()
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

    # ---------------- a free node wired with the mouse, grabbing the Source / Output tabs anywhere
    def wired(name, a, b, want):
        u, pan = t.undo_count(), api.eval(f"[{NE}.panX, {NE}.panY]")
        drag_between(t, a, b)
        got = lset(t.grade("c1"))
        check(name, got == want and t.undo_count() == u + (0 if want == before else 1)
              and api.eval(f"[{NE}.panX, {NE}.panY]") == pan, {"links": sorted(got), "want": sorted(want)})
        return got

    def middle(tab):
        r = t.rect(tab, NE)
        return (r[0] + r[2] / 2, r[1] + r[3] / 2)

    G.set_grade(api, "c1", {"id": "grade", "type": "grade", "enabled": True, "links": [],
                            "nodes": [cnode("n1", {}, 0, 0)]}, "free node")
    t.idle(); fit_view(api, t, NE)
    node = lambda: t.pt(f"{NE}.nodeScreenCenter('n1')")
    before = set()
    wired("dragging the middle of Source to the middle of Output is refused", middle("nodeSourceTab"), middle("nodeOutputTab"), set())
    before = wired("the middle of Source dragged onto a free node links them", middle("nodeSourceTab"), node(), {("src", "n1", 0)})
    before = wired("a node's output dropped on the middle of Output links them", t.pt(f"{NE}.portScreen('n1', true, 0)"),
                   middle("nodeOutputTab"), {("src", "n1", 0), ("n1", "out", 0)})
    G.set_grade(api, "c1", {"id": "grade", "type": "grade", "enabled": True, "links": [],
                            "nodes": [cnode("n1", {}, 0, 0)]}, "free node again")
    t.idle(); fit_view(api, t, NE)
    before = set()
    before = wired("backwards: a free node's input dragged onto Source", t.pt(f"{NE}.portScreen('n1', false, 0)"),
                   middle("nodeSourceTab"), {("src", "n1", 0)})
    before = wired("backwards: Output dragged onto a node", middle("nodeOutputTab"), node(), {("src", "n1", 0), ("n1", "out", 0)})
    wired("Output dropped on empty canvas keeps its link", middle("nodeOutputTab"), t.pt(f"{NE}.toGlobal(0, 150)"), before)

    # ---------------- Alt+S / Alt+P / Alt+L (serial base graph)
    base = lambda: G.set_grade(api, "c1", serial_grade(), "base")
    base(); t.idle(); fit_view(api, t, NE)
    t.click(*t.pt(f"{NE}.nodeScreenCenter('n1')")); t.idle()
    u0 = t.undo_count()
    xd("key", "alt+s"); t.idle()
    gr = t.grade("c1")
    check("Alt+S: a serial node after the selected one, rewired, selected (one undo step)",
          lset(gr) == {("src", "n1", 0), ("n1", "n3", 0), ("n3", "n2", 0), ("n2", "out", 0)}
          and api.eval(f"{NE}.selectedNodeId") == "n3" and t.undo_count() == u0 + 1,
          {"links": sorted(lset(gr)), "undo": [u0, t.undo_count()]})
    u0 = t.undo_count()
    xd("key", "Delete"); t.idle()
    gr = t.grade("c1")
    check("Delete on a serial node removes it and bridges its neighbours (one undo step)",
          lset(gr) == {("src", "n1", 0), ("n1", "n2", 0), ("n2", "out", 0)} and len(gr["nodes"]) == 2 and t.undo_count() == u0 + 1,
          {"links": sorted(lset(gr))})
    base(); t.idle()
    t.click(*t.pt(f"{NE}.nodeScreenCenter('n1')")); t.idle()
    u0 = t.undo_count()
    xd("key", "alt+p"); t.idle()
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
    xd("key", "alt+p"); t.idle()
    gr = t.grade("c1")
    new2 = next((n["id"] for n in gr["nodes"] if n["id"] not in ("n1", "n2", mid_, new)), "?")
    check("Alt+P again: the existing parallel mixer gets another input, no second mixer",
          len([n for n in gr["nodes"] if n["type"] == "parallel"]) == 1 and (new2, mid_, 2) in lset(gr) and ("src", new2, 0) in lset(gr)
          and t.undo_count() == u0 + 1, {"links": sorted(lset(gr))})
    # Alt+Y: Splitter -> a corrector per channel -> Combiner
    base(); G.set_grade(api, "c1", serial_grade({"saturation": 1.0}), "split base"); t.idle(True)
    s0_ = G.grab(api, fr, "split_a.rgba")
    t.click(*t.pt(f"{NE}.nodeScreenCenter('n1')")); t.idle()
    u0 = t.undo_count()
    xd("key", "alt+y"); t.idle(True)
    gr = t.grade("c1")
    of = lambda ty: next((n["id"] for n in gr["nodes"] if n["type"] == ty), "?")  # noqa: E731
    sp, co = of("splitter"), of("combiner")
    chan = {n.get("label"): n["id"] for n in gr["nodes"] if n.get("label")}
    want = {("n1", sp, 0, 0), (co, "n2", 0, 0), ("src", "n1", 0, 0), ("n2", "out", 0, 0)}
    for i_, c_ in enumerate(("Red", "Green", "Blue")):
        want |= {(sp, chan.get(c_), 0, i_), (chan.get(c_), co, i_, 0)}
    full = lambda g_: {(l["from"], l["to"], l.get("port", 0), l.get("fromPort", 0)) for l in g_["links"]}  # noqa: E731
    s1_ = G.grab(api, fr, "split_b.rgba")
    check("Alt+Y: Splitter, a corrector per channel, Combiner; the picture is the same (one undo step)",
          full(gr) == want and t.undo_count() == u0 + 1 and api.eval(f"{NE}.selectedNodeId") == chan.get("Red")
          and abs(s1_.astype(int) - s0_.astype(int)).max() <= 1, {"links": sorted(map(str, full(gr))), "max": int(abs(s1_.astype(int) - s0_.astype(int)).max())})
    if SHOT:
        api.screenshot(SHOT.replace(".png", "_splitter.png"))
    api.eval(f"{CL}.gradeOps.setNodeParam({json.dumps(chan['Red'])}, 'gain-master', 0, 'no red')"); t.idle(True)
    s2_ = G.grab(api, fr, "split_c.rgba").astype(int)
    check("the red channel's node changes red only", s2_[..., 0].max() <= 1 and abs(s2_[..., 1:3] - s1_.astype(int)[..., 1:3]).max() <= 1,
          {"red max": int(s2_[..., 0].max())})
    # a link dragged from the splitter's blue output onto the combiner's red input
    fit_view(api, t, NE)
    p_, q_ = t.pt(f"{NE}.portScreen({json.dumps(sp)}, true, 2)"), t.pt(f"{NE}.portScreen({json.dumps(co)}, false, 0)")
    t.drag(*p_, *q_, steps=8); t.idle(True)
    s3_ = G.grab(api, fr, "split_d.rgba").astype(int)
    check("a drag from the blue output onto the red input: blue is in red", (sp, co, 0, 2) in full(t.grade("c1"))
          and abs(s3_[..., 0] - s1_.astype(int)[..., 2]).max() <= 1, {"links": sorted(map(str, full(t.grade("c1"))))})
    t.click(*t.pt(f"{NE}.nodeScreenCenter({json.dumps(chan['Green'])})")); t.idle()
    xd("key", "Delete"); t.idle()
    check("Delete on the green channel's node bridges the splitter's green output to the combiner",
          (sp, co, 1, 1) in full(t.grade("c1")), {"links": sorted(map(str, full(t.grade("c1"))))})
    # Alt+L on a clean serial graph: layer mixer, preview check
    base(); t.idle()
    G.set_grade(api, "c1", {**serial_grade({"saturation": 0.0, "lift-b": 0.12}), }, "layer base"); t.idle()
    fit_view(api, t, NE)
    t.click(*t.pt(f"{NE}.nodeScreenCenter('n1')")); t.idle()
    u0 = t.undo_count()
    xd("key", "alt+l"); t.idle()
    gr = t.grade("c1")
    lay_ = next((n for n in gr["nodes"] if n["type"] == "layer"), None)
    lid = lay_["id"] if lay_ else "?"
    newl = next((n["id"] for n in gr["nodes"] if n["id"] not in ("n1", "n2", lid)), "?")
    check("Alt+L: a layer mixer (mode normal, opacity 1) with a new branch node (one undo step)",
          lay_ is not None and lay_["params"] == {"mode": "normal", "opacity": 1.0}
          and (newl, lid, 1) in lset(gr) and ("n1", lid, 0) in lset(gr) and t.undo_count() == u0 + 1,
          {"layer": lay_, "links": sorted(lset(gr))})
    fit_view(api, t, NE)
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
    t.idle()
    op = next(n for n in t.grade("c1")["nodes"] if n["id"] == lid)["params"]["opacity"]
    check("opacity drag: live in the engine (no model write, no rebuild), then ONE undo step",
          op < 0.4 and (seen["val"].get("value") or 1) < 0.9 and seen["stored"] == 1.0 and seen["undo"] == u0
          and t.undo_count() == u0 + 1 and G.stats(api)["fullRebuilds"] == s0["fullRebuilds"],
          {"seen": seen, "opacity": op, "undo": [u0, t.undo_count()]})
    fB = G.grab(api, fr, "layer_b.rgba")
    check("layer opacity visibly changes the preview", G.mean_diff(fA, fB) > 1.0, {"mean": G.mean_diff(fA, fB)})
    u0 = t.undo_count()
    api.exec(f"var c=F({CL}.nodeInspector,'layerModeCombo'); c.currentIndex=8; c.activated(8); return true;".replace("var c", FIND + "var c"))
    t.idle()
    mode = next(n for n in t.grade("c1")["nodes"] if n["id"] == lid)["params"]["mode"]
    fC = G.grab(api, fr, "layer_c.rgba")
    check("layer mode (combo): stored, one undo step, preview changes",
          mode == "difference" and t.undo_count() == u0 + 1 and G.mean_diff(fB, fC) > 1.0, {"mode": mode, "mean": G.mean_diff(fB, fC)})
    # right-click menu: morph into parallel, back, reset
    cm = f"{NE}.mixerMenu"

    def menu_click(text):
        r = t.js(f"var m={cm}; for(var i=0;i<m.count;i++){{var it=m.itemAt(i); if(it.text==={json.dumps(text)}){{var p=it.mapToGlobal(it.width/2,it.height/2); return [p.x,p.y,it.enabled,it.visible]}}}} return null")
        check(f"context menu has '{text}'", r is not None and r[2] and r[3], {"r": r})
        if r:
            t.click(r[0], r[1]); t.idle()
    mc = t.pt(f"{NE}.nodeScreenCenter({json.dumps(lid)})")
    right_click(t, mc)
    check("right-click on a mixer opens the mixer menu", api.eval(f"{cm}.visible") is True, {})
    u0 = t.undo_count()
    menu_click("Morph into Parallel Mixer Node")
    n = next(n for n in t.grade("c1")["nodes"] if n["id"] == lid)
    fD = G.grab(api, fr, "layer_d.rgba")
    check("Morph into Parallel mixer: type changed, params cleared, one undo step, preview changes",
          n["type"] == "parallel" and n["params"] == {} and t.undo_count() == u0 + 1 and G.mean_diff(fC, fD) > 1.0,
          {"node": n, "mean": G.mean_diff(fC, fD)})
    right_click(t, mc)
    u0 = t.undo_count()
    menu_click("Morph into Layer Mixer Node")
    n = next(n for n in t.grade("c1")["nodes"] if n["id"] == lid)
    check("Morph into Layer mixer: back to a layer (mode normal, opacity 1)",
          n["type"] == "layer" and n["params"] == {"mode": "normal", "opacity": 1.0} and t.undo_count() == u0 + 1, {"node": n})
    # right-click on empty canvas opens the canvas menu
    cv = t.rect("nodeCanvas", NE)
    right_click(t, (cv[0] + 8, cv[1] + cv[3] - 8))
    check("right-click on the canvas opens the canvas menu", api.eval(f"{NE}.canvasMenu.visible") is True, {})
    xd("key", "Escape"); settle()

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
    G.set_grade(api, "c1", gb, "branched"); t.idle()
    fit_view(api, t, NE)
    t.click(*t.pt(f"{NE}.nodeScreenCenter('n3')")); t.idle()
    api.exec(f"{E}.seek(1000); return true;"); t.idle()
    t.wait(f"({E}.gradeNodeThumbsInfo('c1').rev || 0) > 1", 20, "thumbnails of the branched graph")
    settle(True)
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
    t.idle()
    t.click(*t.pt(f"{NE}.nodeScreenCenter('n1')")); t.idle()


def pix(path, pts):
    from PIL import Image
    im = Image.open(path).convert("RGB")
    return [im.getpixel((int(x), int(y))) for x, y in pts]


def grab_screen(path):
    subprocess.run(["import", "-window", "root", path], check=True)


def serial1(params=None, typ="corrector"):
    return {"id": "grade", "type": "grade", "enabled": True,
            "nodes": [cnode("n1", params or {}, 0, 0)],
            "links": [{"from": "src", "to": "n1", "port": 0}, {"from": "n1", "to": "out", "port": 0}]}


def check_app_menu(api, t):
    """The 'GPU Cine Studio' application menu next to File."""
    r = api.eval("(function(){var mb=root.menuBar; var out=[]; for(var i=0;i<mb.count;i++){var m=mb.menuAt(i); var it=[];"
                 " for(var j=0;j<m.count;j++) it.push(m.itemAt(j).text||'-'); out.push([m.title,it])} return out})()")
    titles = [m[0] for m in r]
    check("menu bar: 'GPU Cine Studio' is the first menu, File follows", titles[:2] == ["GPU Cine Studio", "&File"], {"titles": titles})
    app = dict(r).get("GPU Cine Studio", [])
    check("app menu: About / Settings (Ctrl+,) / Quit (Ctrl+Q)",
          len(app) == 5 and app[0] == "About GPU Cine Studio" and app[1] == "-" and app[2].startswith("Settings...") and "Ctrl+," in app[2]
          and app[3] == "-" and app[4].startswith("Quit GPU Cine Studio") and "Ctrl+Q" in app[4], {"items": app})
    file_items = " ".join(dict(r).get("&File", []))
    help_items = dict(r).get("&Help", [])
    check("File has no Settings/Quit any more, Help has no About but keeps GPU Information",
          "Settings..." not in file_items.replace("Project Settings...", "") and "Quit" not in file_items
          and help_items == ["GPU Information", "Check for Updates...", "Report a Problem..."], {"file": file_items, "help": help_items})
    api.exec("settingsWindow.close(); return true;"); settle()
    xd("key", "ctrl+comma"); settle(True)
    check("Ctrl+, opens Settings", api.eval("settingsWindow.visible") is True, {})
    api.exec("settingsWindow.close(); return true;"); settle()


def check_resolve_ui(api, t, NE):
    """Plan 1.1-1.5: empty graph, Source -> Output refused, add parallel on an empty graph, free add from the
    canvas menu, lock, node colour / label, mixer inputs, bypass all, LUT on a corrector, cleanup, hand mode."""
    fr = 12
    ops = f"{CL}.gradeOps"
    api.exec(f"{P}.undoHistory.limit = 1000; return true;")      # this section adds more steps than the default 50
    t.click(*t.pt(f"{NE}.nodeScreenCenter('n1')")); t.idle()
    G.set_grade(api, "c1", None, "clear"); t.idle()
    fit_view(api, t, NE)
    base0 = G.grab(api, fr, "rui_nograde.rgba")
    # ---- empty graph: Source and Output tabs, NO line between them
    check("empty graph: no links, no nodes", api.eval(f"{NE}.lay.links.length") == 0 and api.eval(f"{NE}.nodes.length") == 0, {})
    a = t.pt(f"{NE}.portScreen('src', true, 0)"); b = t.pt(f"{NE}.portScreen('out', false, 0)")
    shot = os.path.join(WORK, "rui_empty.png")
    grab_screen(shot)
    pts = [(a[0] + (b[0] - a[0]) * (0.1 + 0.8 * i / 30.0), a[1] + (b[1] - a[1]) * (0.1 + 0.8 * i / 30.0)) for i in range(31)]
    dashed = [c for c in pix(shot, pts) if abs(c[0] - 61) < 5 and abs(c[1] - 64) < 5 and abs(c[2] - 69) < 5]
    check("empty graph: nothing is drawn between Source and Output", not dashed, {"n": len(dashed), "a": a, "b": b})
    # ---- Source -> Output directly: refused
    u0 = t.undo_count(); seen = {}
    drag_between(t, a, b, before_release=lambda: seen.update(refused=api.eval(f"{NE}.linkRefused"), status=api.eval(f"{NE}.statusText")))
    check("Source -> Output drag: red 'refused' state, nothing written",
          seen.get("refused") is True and "straight" in seen.get("status", "") and t.grade("c1") is None and t.undo_count() == u0, {"seen": seen})
    res = api.tool("set_clip_grade", {"clipId": "c1", "grade": {"nodes": [{"id": "n1", "type": "corrector"}],
                                                                 "links": [{"from": "src", "to": "out"}]}})
    check("set_clip_grade refuses a direct src -> out link", res.get("ok") is False, {"res": res})
    res = api.tool("set_clip_grade", {"clipId": "c1", "grade": {"nodes": [{"id": "n1", "type": "corrector", "locked": "yes"}]}})
    check("set_clip_grade validates node.locked", res.get("ok") is False, {"res": res})
    # ---- Add Parallel on an empty graph = a plain serial node
    ap = t.rect("addParallelButton", NE)
    u0 = t.undo_count()
    t.click(ap[0] + ap[2] / 2, ap[1] + ap[3] / 2); t.idle()
    g = t.grade("c1")
    check("Add Parallel on an empty graph: one corrector, Source -> n1 -> Output, no mixer",
          g and [n["type"] for n in g["nodes"]] == ["corrector"] and lset(g) == {("src", "n1", 0), ("n1", "out", 0)} and t.undo_count() == u0 + 1, {"grade": g})
    # ---- right-click on empty canvas > Add Node: where clicked, linked to nothing
    cv = t.rect("nodeCanvas", NE)
    fit_view(api, t, NE)
    pt = (cv[0] + cv[2] * 0.55, cv[1] + cv[3] * 0.82)
    links0 = lset(t.grade("c1")); u0 = t.undo_count()
    right_click(t, pt)
    check("right-click on empty canvas opens the canvas menu", api.eval(f"{NE}.canvasMenu.visible") is True, {})
    items = t.js(f"var m={NE}.canvasMenu; var o=[]; for(var i=0;i<m.count;i++) o.push(m.itemAt(i).text||'-'); return o")
    check("canvas menu items (Add Node, Zoom In/Out/to Window, Reset All, Cleanup)",
          [x for x in items if x != "-"] == ["Add Node", "Zoom In", "Zoom Out", "Zoom to Window", "Reset All Grades and Nodes", "Cleanup Node Graph"], {"items": items})
    sub = t.js(f"var m={NE}.canvasMenu; var s=m.itemAt(0).subMenu; if(!s) return null; var o=[]; for(var i=0;i<s.count;i++) o.push(s.itemAt(i).text); return o")
    check("Add Node offers Corrector / Parallel Mixer / Layer Mixer / Splitter / Combiner / Key Mixer",
          sub == ["Corrector", "Parallel Mixer", "Layer Mixer", "Splitter", "Combiner", "Media...", "Track Between", "Key Mixer"], {"sub": sub})
    menu_click(api, t, f"{NE}.canvasMenu", "Add Node", sub="Corrector")
    g = t.grade("c1")
    nn = next((n for n in g["nodes"] if n["id"] != "n1"), None)
    mw = api.eval(f"[{NE}.menuWorld.x, {NE}.menuWorld.y]")
    check("free Add Node > Corrector: at the click point, NOT linked, one undo step",
          nn is not None and nn["type"] == "corrector" and lset(g) == links0 and t.undo_count() == u0 + 1
          and abs(nn["x"] - mw[0]) < 2 and abs(nn["y"] - mw[1]) < 2, {"node": nn, "links": sorted(lset(g)), "menuWorld": mw})
    fid = nn["id"] if nn else "n2"
    right_click(t, (cv[0] + cv[2] * 0.25, cv[1] + cv[3] * 0.85))
    menu_click(api, t, f"{NE}.canvasMenu", "Add Node", sub="Parallel Mixer")
    g = t.grade("c1")
    mx = next((n for n in g["nodes"] if n["type"] == "parallel"), None)
    check("free Add Node > Parallel Mixer: a mixer linked to nothing", mx is not None and lset(g) == links0, {"links": sorted(lset(g))})
    mid_ = mx["id"] if mx else "?"
    # ---- mixer menu: Add One Input / Remove One Input
    fit_view(api, t, NE)
    mc = t.pt(f"{NE}.nodeScreenCenter({json.dumps(mid_)})")
    right_click(t, mc)
    check("right-click on a mixer opens the mixer menu", api.eval(f"{NE}.mixerMenu.visible") is True, {})
    mi = t.js(f"var m={NE}.mixerMenu; var o=[]; for(var i=0;i<m.count;i++){{var it=m.itemAt(i); if(it.visible) o.push(it.text||'-')}} return o")
    check("mixer menu items", [x.split(" (")[0] for x in mi if x != "-"] ==
          ["Add Node", "Lock Node", "Delete Node", "Add One Input", "Remove One Input", "Composite Mode", "Morph into Layer Mixer Node"], {"items": mi})
    menu_click(api, t, f"{NE}.mixerMenu", "Add One Input")
    right_click(t, mc); menu_click(api, t, f"{NE}.mixerMenu", "Add One Input")
    n3 = api.eval(f"{NE}.lay.nodes[{json.dumps(mid_)}].ins.length")
    check("Add One Input twice: the mixer shows 3 input ports", n3 == 3 and next(n for n in t.grade("c1")["nodes"] if n["id"] == mid_).get("inputs") == 3, {"ports": n3})
    right_click(t, mc); menu_click(api, t, f"{NE}.mixerMenu", "Remove One Input")
    n2p = api.eval(f"{NE}.lay.nodes[{json.dumps(mid_)}].ins.length")
    check("Remove One Input: back to 2 ports", n2p == 2, {"ports": n2p})
    # ---- node menu: items, colour, label
    fc = t.pt(f"{NE}.nodeScreenCenter({json.dumps(fid)})")
    right_click(t, fc)
    items = t.js(f"var m={NE}.contextMenu; var o=[]; for(var i=0;i<m.count;i++) o.push(m.itemAt(i).text||'-'); return o")
    check("node menu items (Reset Node Grade, Label, Color, Lock, Add Node, Delete, Enable, LUT, Composite Mode)",
          [x.split(" (")[0] for x in items if x != "-"] == ["Reset Node Grade", "Node Label...", "Node Color", "Lock Node", "Add Node",
                                                           "Delete Node", "Disable Node", "LUT", "Composite Mode"], {"items": items})
    menu_click(api, t, f"{NE}.contextMenu", "Node Color", sub="Red")
    right_click(t, fc)
    menu_click(api, t, f"{NE}.contextMenu", "Node Label...")
    R.wait_until(lambda: api.eval(f"{NE}.labelDialog.visible") is True, 5, "label dialog")
    xd("key", "ctrl+a"); xd("type", "Sky"); xd("key", "Return"); t.idle()
    nd = next(n for n in t.grade("c1")["nodes"] if n["id"] == fid)
    bar = t.js(f"return F({NE},'nodeColorBar_{fid}').color.toString()")
    check("Node Color Red + Node Label: stored in the node, bar coloured", nd.get("color") == "#d64545" and nd.get("label") == "Sky"
          and str(bar).lower() == "#d64545", {"node": nd, "bar": bar})
    # ---- lock: not movable, not deletable, params not editable
    right_click(t, fc)
    menu_click(api, t, f"{NE}.contextMenu", "Lock Node")
    nd0 = next(n for n in t.grade("c1")["nodes"] if n["id"] == fid)
    check("Lock Node stores locked: true", nd0.get("locked") is True, {"node": nd0})
    u0 = t.undo_count()
    t.drag(fc[0], fc[1] + 20, fc[0] + 60, fc[1] - 40); t.idle()
    nd1 = next(n for n in t.grade("c1")["nodes"] if n["id"] == fid)
    check("locked node: a drag does not move it", nd1["x"] == nd0["x"] and nd1["y"] == nd0["y"] and t.undo_count() == u0, {"before": nd0, "after": nd1})
    t.click(*fc); xd("key", "Delete"); t.idle()
    xd("key", "shift+BackSpace"); t.idle()
    check("locked node: Delete and Shift+Backspace refused", any(n["id"] == fid for n in t.grade("c1")["nodes"]) and t.undo_count() == u0, {})
    r = api.eval(f"{ops}.setNodeParam({json.dumps(fid)}, 'saturation', 0.2, 'x')")
    check("locked node: parameters refuse edits", r is False and "saturation" not in (next(n for n in t.grade("c1")["nodes"] if n["id"] == fid).get("params") or {}), {"r": r})
    tb = t.rect("lockNodeButton", NE)
    t.click(tb[0] + tb[2] / 2, tb[1] + tb[3] / 2); t.idle()
    check("toolbar lock button unlocks it", not next(n for n in t.grade("c1")["nodes"] if n["id"] == fid).get("locked"), {})
    t.click(*fc); xd("key", "shift+BackSpace"); t.idle()
    check("Shift+Backspace deletes the selected node", not any(n["id"] == fid for n in t.grade("c1")["nodes"]), {})
    # ---- hand mode: a left drag pans instead of moving a node (up to 4 of the 30 px are the click / drag threshold)
    hb = t.rect("handModeButton", NE)
    t.click(hb[0] + hb[2] / 2, hb[1] + hb[3] / 2)
    n1c = t.pt(f"{NE}.nodeScreenCenter('n1')")
    p0 = api.eval(f"[{NE}.panX, {NE}.panY]"); x0 = next(n for n in t.grade("c1")["nodes"] if n["id"] == "n1").get("x")
    t.drag(n1c[0], n1c[1] + 10, n1c[0] + 30, n1c[1] + 10)
    p1 = api.eval(f"[{NE}.panX, {NE}.panY]")
    check("hand mode: left drag on a node pans the view, the node stays",
          25 <= p1[0] - p0[0] <= 31 and next(n for n in t.grade("c1")["nodes"] if n["id"] == "n1").get("x") == x0, {"p0": p0, "p1": p1})
    pb = t.rect("pointerModeButton", NE)
    t.click(pb[0] + pb[2] / 2, pb[1] + pb[3] / 2)
    check("pointer mode back", api.eval(f"{NE}.handMode") is False, {})
    zs = t.js(f"return F({NE},'zoomSlider').value")
    check("zoom slider follows the zoom", abs(zs - api.eval(f"{NE}.zoom")) < 0.01, {"slider": zs})
    # ---- Cleanup Node Graph
    G.set_grade(api, "c1", {**serial_grade(), "nodes": [cnode("n1", {}, 33, 77), cnode("n2", {}, -50, 12)]}, "messy"); t.idle()
    u0 = t.undo_count()
    fit_view(api, t, NE)
    right_click(t, (cv[0] + 8, cv[1] + cv[3] - 8))
    menu_click(api, t, f"{NE}.canvasMenu", "Cleanup Node Graph")
    g = t.grade("c1")
    pos = [(n["x"], n["y"]) for n in g["nodes"]]
    check("Cleanup Node Graph: tidy columns by depth, one undo step", pos == [(150, 0), (300, 0)] and t.undo_count() == u0 + 1, {"pos": pos})
    # ---- Bypass all grades: preview = no grade, live (no rebuild)
    G.set_grade(api, "c1", serial1({"saturation": 0.2, "gain-b": 0.6, "lift-r": 0.1}), "strong"); t.idle()
    gA = G.grab(api, fr, "rui_graded.rgba")
    check("grade visibly changes the preview", G.mean_diff(gA, base0) > 3, {"mean": G.mean_diff(gA, base0)})
    s0 = G.stats(api); bb = t.rect("bypassButton", NE)
    t.click(bb[0] + bb[2] / 2, bb[1] + bb[3] / 2); t.idle()
    gB = G.grab(api, fr, "rui_bypassed.rgba")
    check("Bypass all grades: preview == the clip without a grade, grade stays stored, live (no rebuild)",
          G.mean_diff(gB, base0) < 0.3 and t.grade("c1")["enabled"] is False and G.stats(api)["fullRebuilds"] == s0["fullRebuilds"],
          {"mean_vs_nograde": G.mean_diff(gB, base0), "rebuilds": [s0["fullRebuilds"], G.stats(api)["fullRebuilds"]]})
    t.click(bb[0] + bb[2] / 2, bb[1] + bb[3] / 2); t.idle()
    check("Bypass toggled back: graded again", G.mean_diff(G.grab(api, fr, "rui_graded2.rgba"), gA) < 0.3, {})
    # ---- LUT on a corrector node (params.lut): expands to corrector -> lut3d in the engine graph only
    lut = os.path.join(WORK, "proj", "warm.cube")
    G.write_cube(lut)
    G.set_grade(api, "c1", serial1({"saturation": 1.2}), "lut base"); t.idle()
    gN = G.grab(api, fr, "rui_nolut.rgba")
    t.click(*t.pt(f"{NE}.nodeScreenCenter('n1')")); t.idle()
    s0 = G.stats(api); u0 = t.undo_count()
    api.exec(f"{NE}.applyLut({json.dumps(lut)}); return true;"); t.idle()
    nd = t.grade("c1")["nodes"][0]
    eg = G.graph(api, "c1")
    gL = G.grab(api, fr, "rui_lut.rgba")
    check("LUT on a corrector: params.lut + lutIntensity stored, still ONE node, one undo step",
          len(t.grade("c1")["nodes"]) == 1 and nd["params"].get("lut") == lut and nd["params"].get("lutIntensity") == 1.0 and t.undo_count() == u0 + 1, {"node": nd, "undo": [u0, t.undo_count()]})
    check("engine graph: corrector n1 -> lut3d 'n1~lut' (no lut key left on the corrector), live (no rebuild)",
          eg is not None and [n["id"] for n in eg["nodes"]] == ["n1", "n1~lut"] and eg["nodes"][1]["type"] == "lut3d"
          and eg["nodes"][1]["params"].get("lut-file") == lut and "lut" not in eg["nodes"][0]["params"]
          and {(l["from"], l["to"]) for l in eg["links"]} == {("src", "n1"), ("n1", "n1~lut"), ("n1~lut", "out")}
          and G.stats(api)["fullRebuilds"] == s0["fullRebuilds"], {"graph": eg, "rebuilds": [s0["fullRebuilds"], G.stats(api)["fullRebuilds"]]})
    check("LUT changes the preview", G.mean_diff(gL, gN) > 1.0, {"mean": G.mean_diff(gL, gN)})
    G.set_grade(api, "c1", {"id": "grade", "type": "grade", "enabled": True,
                            "nodes": [cnode("n1", {"saturation": 1.2}, 0, 0), {"id": "n2", "type": "lut3d", "enabled": True, "label": "", "params": {"lut-file": lut, "intensity": 1.0}}]}, "chain")
    t.idle()
    gC = G.grab(api, fr, "rui_lutchain.rgba")
    check("corrector with LUT == corrector followed by a lut3d node (pixel exact)", G.max_diff(gL, gC) <= 1, {"max": G.max_diff(gL, gC), "mean": G.mean_diff(gL, gC)})
    G.set_grade(api, "c1", serial1({"saturation": 1.2, "lut": lut, "lutIntensity": 1.0}), "lut again"); t.idle()
    t.click(*t.pt(f"{NE}.nodeScreenCenter('n1')")); t.idle()
    check("node box shows the LUT tag", t.js(f"return F({NE},'nodeBox_n1').tools.lut") is True, {})
    s0 = G.stats(api); u0 = t.undo_count()
    api.exec(f"{CL}.nodeInspector.commitParams({{lutIntensity: 0.3}}, 'LUT intensity'); return true;"); t.idle()
    gI = G.grab(api, fr, "rui_lut03.rgba")
    check("LUT intensity change: live (no rebuild), preview between no-LUT and full LUT",
          G.stats(api)["fullRebuilds"] == s0["fullRebuilds"] and t.undo_count() == u0 + 1
          and G.mean_diff(gI, gN) > 0.3 and G.mean_diff(gI, gL) > 0.3, {"d_no": G.mean_diff(gI, gN), "d_full": G.mean_diff(gI, gL), "undo": [u0, t.undo_count()], "rebuilds": [s0["fullRebuilds"], G.stats(api)["fullRebuilds"]]})
    lut2 = os.path.join(WORK, "proj", "warm2.cube")
    G.write_cube(lut2, 5)
    s0 = G.stats(api)
    api.exec(f"{NE}.applyLut({json.dumps(lut2)}); return true;"); t.idle()
    check("LUT file change on a node: live (no rebuild)", G.stats(api)["fullRebuilds"] == s0["fullRebuilds"]
          and (G.gnode(api, "c1", "n1~lut") or {}).get("params", {}).get("lut-file") == lut2, {"rebuilds": [s0["fullRebuilds"], G.stats(api)["fullRebuilds"]]})
    right_click(t, t.pt(f"{NE}.nodeScreenCenter('n1')"))
    menu_click(api, t, f"{NE}.contextMenu", "LUT", sub="None")
    nd = t.grade("c1")["nodes"][0]
    check("LUT > None removes it: no lut params, engine graph back to the single corrector",
          "lut" not in nd["params"] and "lutIntensity" not in nd["params"] and [n["id"] for n in G.graph(api, "c1")["nodes"]] == ["n1"], {"node": nd})
    check_composite(api, t, NE, fr, lut)
    shots(api, t, NE, lut)
    G.set_grade(api, "c1", serial1(), "restore"); t.idle()
    t.click(*t.pt(f"{NE}.nodeScreenCenter('n1')")); t.idle()


def check_composite(api, t, NE, fr, lut):
    """Node menu > Composite Mode: the node over its own input == the same picture from an explicit Layer Mixer."""
    def mixer(params):
        return {"id": "grade", "type": "grade", "enabled": True,
                "nodes": [cnode("n1", params, 0, 0), {"id": "m1", "type": "layer", "enabled": True, "label": "", "x": 200, "y": 0,
                                                      "params": {"mode": "overlay", "opacity": 1.0}}],
                "links": [{"from": "src", "to": "n1", "port": 0}, {"from": "src", "to": "m1", "port": 0},
                          {"from": "n1", "to": "m1", "port": 1}, {"from": "m1", "to": "out", "port": 0}]}
    G.set_grade(api, "c1", serial1({"saturation": 0}), "composite base"); t.idle()
    g0 = G.grab(api, fr, "comp_0.rgba")
    t.click(*t.pt(f"{NE}.nodeScreenCenter('n1')")); t.idle()
    s0 = G.stats(api); u0 = t.undo_count()
    right_click(t, t.pt(f"{NE}.nodeScreenCenter('n1')"))
    menu_click(api, t, f"{NE}.contextMenu", "Composite Mode", sub="Overlay")
    p = t.grade("c1")["nodes"][0]["params"]
    g1 = G.grab(api, fr, "comp_1.rgba")
    check("Composite Mode > Overlay: stored on the node, one undo step, live, the picture changes",
          p.get("composite-mode") == "overlay" and t.undo_count() == u0 + 1
          and G.stats(api)["fullRebuilds"] == s0["fullRebuilds"] and G.mean_diff(g1, g0) > 1.0, {"params": p, "mean": G.mean_diff(g1, g0)})
    tick = t.js(f"var m={NE}.contextMenu; var s=null; for(var i=0;i<m.count;i++) if(m.itemAt(i).text==='Composite Mode') s=m.itemAt(i).subMenu;"
                " var o=[]; for(var k=0;k<s.count;k++) if(s.itemAt(k).checked) o.push(s.itemAt(k).text); return o")
    check("the current composite mode is ticked, only that", tick == ["Overlay"], {"ticked": tick})
    G.set_grade(api, "c1", mixer({"saturation": 0}), "composite as mixer"); t.idle()
    d = G.max_diff(G.grab(api, fr, "comp_2.rgba"), g1)
    check("composite mode == a Layer Mixer over the node's input", d <= 1, {"max": d})
    L = {"saturation": 0, "lut": lut, "lutIntensity": 1.0}
    G.set_grade(api, "c1", serial1(dict(L, **{"composite-mode": "overlay"})), "composite + lut"); t.idle()
    g3 = G.grab(api, fr, "comp_3.rgba")
    G.set_grade(api, "c1", mixer(L), "composite + lut as mixer"); t.idle()
    d = G.max_diff(G.grab(api, fr, "comp_4.rgba"), g3)
    check("composite mode of a node with a LUT works on the LUT's result", d <= 1 and G.mean_diff(g3, g1) > 0.5,
          {"max": d, "lut_effect": G.mean_diff(g3, g1)})
    G.set_grade(api, "c1", serial1({"saturation": 0, "composite-mode": "overlay"}), "composite again"); t.idle()
    t.click(*t.pt(f"{NE}.nodeScreenCenter('n1')")); t.idle()
    right_click(t, t.pt(f"{NE}.nodeScreenCenter('n1')"))
    menu_click(api, t, f"{NE}.contextMenu", "Composite Mode", sub="Normal")
    p = t.grade("c1")["nodes"][0]["params"]
    d = G.max_diff(G.grab(api, fr, "comp_5.rgba"), g0)
    check("Composite Mode > Normal: the parameter is gone, the old picture is back", "composite-mode" not in p and d <= 1, {"params": p, "max": d})
    # a window / qualifier limits the node's LUT as well as its corrections
    G.set_grade(api, "c1", serial1({}), "no grade"); t.idle()
    m0 = G.grab(api, fr, "lutmask_0.rgba").astype(int)
    G.set_grade(api, "c1", serial1({"lut": lut, "lutIntensity": 1.0}), "lut, no window"); t.idle()
    m1 = G.grab(api, fr, "lutmask_1.rgba").astype(int)
    circle = {"type": "circle", "on": True, "invert": False, "size": 30, "aspect": 50, "pan": 50, "tilt": 50,
              "rotate": 0, "opacity": 100, "soft1": 2}
    G.set_grade(api, "c1", serial1({"lut": lut, "lutIntensity": 1.0, "windows": [circle]}), "lut in a window"); t.idle()
    m2 = G.grab(api, fr, "lutmask_2.rgba").astype(int)
    h, w = m0.shape[:2]
    mid = (slice(h * 45 // 100, h * 55 // 100), slice(w * 45 // 100, w * 55 // 100), slice(0, 3))
    edge = (slice(0, h // 10), slice(None), slice(0, 3))
    full = [float(abs(m1[r] - m0[r]).mean()) for r in (mid, edge)]
    inn, out = int(abs(m2[mid] - m1[mid]).max()), int(abs(m2[edge] - m0[edge]).max())
    check("a node's LUT works only inside its window: full LUT inside, untouched outside",
          min(full) > 0.5 and inn <= 1 and out <= 1, {"lut_effect_mid_edge": full, "inside_vs_lut": inn, "outside_vs_src": out})


def shots(api, t, NE, lut):
    """RE_NODE_SHOT / RE_MENU_SHOT: screenshots of the node area (parallel branch + mixer, a LUT, a locked node,
    the node menu open) and of the open application menu."""
    ns, ms = os.environ.get("RE_NODE_SHOT", ""), os.environ.get("RE_MENU_SHOT", "")
    if ns:
        nodes = [cnode("n1", {"saturation": 1.1, "gain-r": 1.06}, 0, 0, label="Balance"),
                 cnode("n2", {"lift-b": 0.1, "lut": lut, "lutIntensity": 1.0, "curve-points": "m:0,0;0.3,0.22;1,1|r:0,0;1,1|g:0,0;1,1|b:0,0;1,1"}, 0, 130, label="Look"),
                 {"id": "n3", "type": "parallel", "enabled": True, "label": "", "x": 170, "y": 65, "params": {}},
                 {**cnode("n4", {"saturation": 0.8}, 340, 0), "locked": True, "color": "#e8913b", "label": "Locked"},
                 cnode("n5", {}, 170, 190, label="Free")]
        g = {"id": "grade", "type": "grade", "enabled": True, "nodes": nodes,
             "links": [{"from": "src", "to": "n1", "port": 0}, {"from": "src", "to": "n2", "port": 0},
                       {"from": "n1", "to": "n3", "port": 0}, {"from": "n2", "to": "n3", "port": 1},
                       {"from": "n3", "to": "n4", "port": 0}, {"from": "n4", "to": "out", "port": 0}]}
        G.set_grade(api, "c1", g, "shot"); t.idle(True)
        fit_view(api, t, NE)
        api.exec(f"{E}.seek(1000); return true;"); t.idle(True)
        t.click(*t.pt(f"{NE}.nodeScreenCenter('n2')")); t.idle()
        right_click(t, t.pt(f"{NE}.nodeScreenCenter('n2')"))
        settle()
        grab_screen(ns)
        xd("key", "Escape"); settle()
    if ms:
        mb = t.js("var it=root.menuBar.itemAt(0); var p=it.mapToGlobal(it.width/2,it.height/2); return [p.x,p.y]")
        t.click(*mb); settle()
        grab_screen(ms)
        xd("key", "Escape"); settle()


def canvas_frame(api, name):
    p = os.path.join(WORK, name)
    j = api.eval(f"{E}.grabCanvasFrame({json.dumps(p)})")
    return G.read_rgba(p) if j else None


def check_new_primaries(api, t, NE):
    """Color Boost / Shadows / Highlights / Hue / Lum Mix / Mid/Detail fields are live."""
    G.set_grade(api, "c1", serial1(), "new primaries"); t.idle()
    t.click(*t.pt(f"{NE}.nodeScreenCenter('n1')")); t.idle()
    ni = f"{CL}.nodeInspector"
    en = {k: t.js(f"var f=F({ni},'slider_{k}'); return f ? f.enabled : null")
          for k in ("color-boost", "shadows", "highlights", "hue", "lum-mix", "mid-detail")}
    check("new primaries fields enabled", all(v is True for v in en.values()), {"enabled": en})
    md0 = canvas_frame(api, "md_0.rgba").astype(int)
    t.js(f"var f=F({ni},'slider_mid-detail'); f.typed(100); return true"); t.idle(True)
    pm = t.grade("c1")["nodes"][0]["params"]
    md1 = canvas_frame(api, "md_1.rgba").astype(int)
    t.js(f"var f=F({ni},'slider_mid-detail'); f.typed(0); return true"); t.idle(True)
    md2 = canvas_frame(api, "md_2.rgba").astype(int)
    d = abs(md1 - md0)[..., :3]
    check("Mid/Detail: typed 100 lands in the node and shows on the monitor, 0 takes it back",
          pm.get("mid-detail") == 100 and int(d.max()) > 8 and int(abs(md2 - md0).max()) <= 1,
          {"params": pm, "max": int(d.max()), "back": int(abs(md2 - md0).max())})
    # wheel hue ring as in Resolve (and as the puck maps it): up = +Cr red / magenta, down = green / cyan,
    # right = +Cb blue, left = yellow
    from PIL import Image
    wr = t.js(f"var w=F({ni},'gammaWheel'); var p=w.mapToItem(null,w.width/2,w.height/2);"
              " return [p.x,p.y,w.radius]")
    shot = os.path.join(WORK, "wheel_check.png"); api.screenshot(shot)
    im = Image.open(shot).convert("RGB")
    cx, cy, rr = wr[0], wr[1], wr[2] * 0.93
    inner = im.getpixel((int(wr[0] + wr[2] * 0.4), int(wr[1] - wr[2] * 0.4)))
    up, dn = im.getpixel((int(cx), int(cy - rr))), im.getpixel((int(cx), int(cy + rr)))
    rt, lf = im.getpixel((int(cx + rr), int(cy))), im.getpixel((int(cx - rr), int(cy)))
    check("colour wheel ring: up red/magenta, down green/cyan, right blue, left yellow (Resolve)",
          up[0] > up[1] + 20 and dn[1] > dn[0] + 20 and rt[2] > rt[1] + 20 and lf[1] > lf[2] + 20,
          {"up": up, "down": dn, "right": rt, "left": lf})
    check("colour wheel: only a thin hue band at the rim, the inside dark (Resolve)", max(inner) < 60, {"inner": inner})
    ul = t.js(f"var f=F({ni},'slider_temperature'); var u=F(f,'valueUnderline'); return [f.underlineStops.length, u.width]")
    check("Temp field: patterned (blue to orange) underline", ul[0] >= 2 and ul[1] > 10, {"ul": ul})
    lm = t.js(f"var f=F({ni},'slider_lum-mix'); return f.value")
    check("Lum Mix shows its default 100", lm is not None and abs(lm - 100) < 1e-6, {"lumMix": lm})
    s0 = G.stats(api)
    t.js(f"var f=F({ni},'slider_hue'); f.typed(30); return true"); t.idle()
    p = t.grade("c1")["nodes"][0]["params"]
    check("typed Hue lands in the node (degrees), no rebuild",
          abs(p.get("hue", 0) - 30) < 1e-6 and G.stats(api)["fullRebuilds"] == s0["fullRebuilds"], {"params": p})
    # Temp / Tint / Contrast: typed and scrubbed values reach the engine range, the scrub speed stays -1..1
    lim = {k: t.js(f"var f=F({ni},'slider_{k}'); return [f.clamp(3), f.clamp(9), f.clamp(-9), f.from, f.to]")
           for k in ("temperature", "tint", "contrast")}
    check("Temp / Tint accept -5..5, Contrast 0..8 (engine ranges), scrub span unchanged",
          lim["temperature"] == [3, 5, -5, -1, 1] and lim["tint"] == [3, 5, -5, -1, 1] and lim["contrast"] == [3, 8, 0, 0, 2],
          {"limits": lim})
    t.js(f"var f=F({ni},'slider_temperature'); f.typed(f.clamp(2.5)); return true"); t.idle()
    p = t.grade("c1")["nodes"][0]["params"]
    check("typed Temp 2.5 lands in the node", abs(p.get("temperature", 0) - 2.5) < 1e-6, {"params": p})
    G.set_grade(api, "c1", serial1(), "restore"); t.idle()
    t.click(*t.pt(f"{NE}.nodeScreenCenter('n1')")); t.idle()


def check_log_wheels(api, t, NE):
    """Primaries - Log Wheels (live: in the grade, on the monitor, undoable)."""
    G.set_grade(api, "c1", serial1({"lift-r": 0.1}), "log wheels"); t.idle()
    t.click(*t.pt(f"{NE}.nodeScreenCenter('n1')")); t.idle()
    ni = f"{CL}.nodeInspector"
    title = lambda: t.js(f"return F({ni},'paletteTitle').text")
    val = lambda n: t.js(f"var f=F({ni},{json.dumps(n)}); return f && f.visible ? f.field.text : null")
    typed = lambda n, v: (t.js(f"F({ni},{json.dumps(n)}).typed({v}); return true"), settle())
    u0 = t.undo_count()
    b = t.rect("paletteTab_logWheels", ni)
    t.click(b[0] + b[2] / 2, b[1] + b[3] / 2); settle()
    got = {n: val(n) for n in ("log-shadow_r", "log-midtone_g", "log-highlight_b", "offset_r", "slider_log-low-range",
                               "slider_log-high-range", "slider_mid-detail", "slider_lum-mix", "lift_r", "log-shadow_master")}
    check("Log Wheels page as in Resolve: Shadow / Midtone / Highlights / Offset, R G B only, ranges 0.333 / 0.550, Mid/Detail below, no Lum Mix",
          title() == "Primaries - Log Wheels" and got == {"log-shadow_r": "0.00", "log-midtone_g": "0.00", "log-highlight_b": "0.00",
          "offset_r": "25.00", "slider_log-low-range": "0.333", "slider_log-high-range": "0.550", "slider_mid-detail": "0.00",
          "slider_lum-mix": None, "lift_r": None, "log-shadow_master": None}, {"title": title(), "fields": got})
    w = t.js(f"var w=F({ni},'log-shadowWheel'); var p=w.mapToGlobal(w.width/2,w.height/2); return [p.x,p.y,w.radius]")
    t.drag(w[0], w[1], w[0] + w[2] * 0.5, w[1], steps=6); settle()
    sh = [val("log-shadow_" + c) for c in "rgb"]
    typed("slider_log-low-range", 0.8)
    low = val("slider_log-low-range")
    check("Shadow wheel drag moves its numbers (right = blue); Low Range stops at High Range",
          float(sh[2]) > 0.1 and low == "0.550", {"shadow": sh, "low": low})
    if SHOT:
        api.screenshot(SHOT.replace(".png", "_log.png"))
    p = t.grade("c1")["nodes"][0]["params"]
    check("they land in the node, one undo step each", t.undo_count() == u0 + 2 and p.get("log-low-range") == 0.55
          and abs(p.get("log-shadow-b", 0) - float(sh[2])) < 0.006, {"undo": [u0, t.undo_count()], "params": p})
    t.idle(True)
    f0 = canvas_frame(api, "log_0.rgba").astype(int)
    typed("log-highlight_r", -0.5); t.idle(True)
    f1 = canvas_frame(api, "log_1.rgba").astype(int)
    typed("log-highlight_r", 0); t.idle(True)
    f2 = canvas_frame(api, "log_2.rgba").astype(int)
    d = (f1 - f0)[..., :3]
    check("Highlights R -0.50 darkens red only on the monitor, 0 takes it back",
          int(d[..., 0].min()) < -5 and int(abs(d[..., 1:]).max()) <= 1 and int(abs(f2 - f0).max()) <= 1,
          {"red": int(d[..., 0].min()), "others": int(abs(d[..., 1:]).max()), "back": int(abs(f2 - f0).max())})
    typed("offset_g", 0.1)
    p = t.grade("c1")["nodes"][0]["params"]
    check("Offset on the Log page is the node's Offset (in the grade)", abs(p.get("offset-g", 0) - 0.1) < 1e-6, {"params": p})
    b = t.rect("paletteTab_wheels", ni)
    t.click(b[0] + b[2] / 2, b[1] + b[3] / 2); settle()
    back = {n: val(n) for n in ("lift_r", "offset_g", "slider_lum-mix", "slider_mid-detail", "log-shadow_b")}
    check("back to Color Wheels: Lift kept, Offset shared, Lum Mix back",
          title() == "Primaries - Color Wheels" and back == {"lift_r": "0.10", "offset_g": "30.00", "slider_lum-mix": "100.00",
          "slider_mid-detail": "0.00", "log-shadow_b": None}, {"title": title(), "fields": back})
    G.set_grade(api, "c1", serial1(), "restore"); t.idle()


def check_qualifier_window(api, t, NE):
    """UI-first round: the Qualifier and Window palettes in the middle panel (static values,
    not in the grade), the window outline on the monitor and its drag."""
    G.set_grade(api, "c1", serial1(), "qualifier ui"); t.idle()
    t.click(*t.pt(f"{NE}.nodeScreenCenter('n1')")); t.idle()
    ci = f"{CL}.curvesInspector"
    g0 = json.dumps(t.grade("c1"))
    tab = t.rect("paletteTab_qualifier", f"{CL}.paletteBar")
    check("palette row has Curves, Qualifier and Window", tab is not None and t.rect("paletteTab_window", f"{CL}.paletteBar") is not None
          and t.rect("paletteTab_curves", f"{CL}.paletteBar") is not None, {})
    t.click(tab[0] + tab[2] / 2, tab[1] + tab[3] / 2); settle()
    title = t.js(f"return F({ci},'paletteTitle').text")
    check("Qualifier tab: panel shown, title 'Qualifier - HSL', remembered",
          api.eval(f"{ci}.paletteKind") == "qualifier" and title == "Qualifier - HSL"
          and str(api.eval('Backend.getSetting("colour/middlePalette", "")')) == "qualifier", {"title": title})
    bar = t.rect("qualBar_hue", ci)
    t.drag(bar[0] + bar[2] * 0.5, bar[1] + bar[3] / 2, bar[0] + bar[2] * 0.56, bar[1] + bar[3] / 2, steps=6)
    settle()
    q = api.eval(f"JSON.stringify({CL}.staticStore.qualifier('c1','n1'))")
    q = json.loads(q)
    check("dragging on an empty hue bar starts a range there (switch on, centre ~50, width > 0)",
          q["hue"]["on"] is True and 45 < q["hue"]["center"] < 55 and q["hue"]["width"] > 5, {"hue": q["hue"]})
    if SHOT:
        api.screenshot(SHOT.replace(".png", "_qualifier.png"))
    mr = t.rect("paletteTab_modeRgb", ci)
    t.click(mr[0] + mr[2] / 2, mr[1] + mr[3] / 2); settle()
    vis = t.js(f"return [F({ci},'qualRow_red').visible, F({ci},'qualRow_hue').visible, F({ci},'paletteTitle').text]")
    check("RGB mode shows the Red / Green / Blue rows", vis == [True, False, "Qualifier - RGB"], {"vis": vis})
    settle(True)                       # staged edits are written after 450 ms without changes
    n1 = next(n for n in t.grade("c1")["nodes"] if n["id"] == "n1")
    gq = n1.get("params", {}).get("qualifier", {})
    sym = t.js(f"var f=F({ci},'qual_hue_sym'); return [f.shown(0), f.shown(-100), f.shown(100), f.notYet]")
    check("Hue Sym: 50 in the middle, 0..100", sym == ["50.0", "0.0", "100.0", False], {"shown": sym})
    check("qualifier values are written into the grade node (mode, hue range; no palette-only fields)",
          gq.get("mode") == "rgb" and gq.get("hue", {}).get("on") is True and abs(gq["hue"]["center"] - q["hue"]["center"]) < 1e-6
          and "tool" not in gq and "finessePage" not in gq, {"qualifier": gq})
    api.eval(f"{CL}.timelinePanel.undo()"); settle()
    m = json.loads(api.eval(f"JSON.stringify({CL}.staticStore.qualifier('c1','n1'))"))["mode"]
    check("undo takes the last qualifier step back (RGB -> HSL)", m == "hsl", {"mode": m})
    api.eval(f"{CL}.timelinePanel.redo()"); settle()
    # Window
    wt = t.rect("paletteTab_window", f"{CL}.paletteBar")
    t.click(wt[0] + wt[2] / 2, wt[1] + wt[3] / 2); settle()
    add = t.rect("winAdd_circle", ci)
    t.click(add[0] + add[2] / 2, add[1] + add[3] / 2); settle()
    w = json.loads(api.eval(f"JSON.stringify({CL}.staticStore.windows('c1','n1'))"))
    ov = api.eval(f"{CL}.windowOverlay.visible")
    check("+ Circle adds 'Circle 1', selected, overlay shown on the monitor",
          len(w) == 1 and w[0]["name"] == "Circle 1" and api.eval(f"{CL}.staticStore.selectedWindow('c1','n1')") == 0 and ov is True,
          {"windows": w, "overlay": ov})
    pic = api.eval(f"(function(){{var r={CL}.projectMonitor.pictureRect; var p={CL}.projectMonitor.overlayLayer.mapToGlobal(r.x + r.width/2, r.y + r.height/2); return [p.x, p.y, r.width, r.height]}})()")
    t.drag(pic[0], pic[1], pic[0] + pic[2] * 0.1, pic[1] - pic[3] * 0.1, steps=8); settle()
    w = json.loads(api.eval(f"JSON.stringify({CL}.staticStore.windows('c1','n1'))"))
    check("dragging the window on the monitor moves it (Pan up, Tilt up)",
          58 < w[0]["pan"] < 62 and 58 < w[0]["tilt"] < 62, {"pan": w[0]["pan"], "tilt": w[0]["tilt"]})
    lin = t.rect("winAdd_linear", ci)
    t.click(lin[0] + lin[2] / 2, lin[1] + lin[3] / 2); settle()
    f = t.js(f"return F({ci},'win_size').value")
    check("+ Linear adds a second window, selected, Transform shows its Size", api.eval(f"{CL}.staticStore.selectedWindow('c1','n1')") == 1 and f == 50, {"size": f})
    soft = lambda: {n: t.js(f"var f=F({ci},'win_{n}'); return f.enabled ? f.value : null")  # noqa: E731
                    for n in ("soft1", "soft2", "soft3", "soft4", "inside", "outside")}
    t.js(f"var f=F({ci},'win_soft2'), v=f; while (v && v.contentY === undefined) v=v.parent;"
         " v.contentY = Math.max(0, v.contentHeight - v.height); return true"); settle()
    s2 = t.rect("win_soft2", ci)
    t.drag(s2[0] + s2[2] - 20, s2[1] + s2[3] / 2, s2[0] + s2[2] + 60, s2[1] + s2[3] / 2, steps=5); settle()
    got = soft()
    check("Linear: Soft 1-4 can be set one by one, Inside / Outside are not for it",
          got["soft2"] > 20 and (got["soft1"], got["soft3"], got["soft4"], got["inside"], got["outside"]) == (5, 5, 5, None, None), got)
    # the shape buttons and Delete stay beside Transform / Softness, whatever the width of the palette
    w0, bad = api.eval(f"{ci}.width"), {}
    for width in (260, 290, 330, 400, 480, 600, 660, 740, 830, 900):
        t.js(f"{ci}.width = {width}; return true"); settle()
        r = [t.rect(n, ci) for n in ("winAdd_linear", "winAdd_circle", "winAdd_polygon", "winAdd_curve", "winAdd_gradient", "winDelete")]
        box = t.rect("windowPanel", ci)
        end = box[0] + box[2] - t.js(f"var p=F({ci},'windowPanel'); return p.narrow ? 0 : p.propsWidth")   # Transform beside the list
        if SHOT and width in (260, 660):
            api.screenshot(SHOT.replace(".png", f"_window_{width}.png"))
        if any(a[0] + a[2] > b[0] + 0.5 for a, b in zip(r, r[1:])) or r[-1][0] + r[-1][2] > end:
            bad[width] = {"buttons": [[round(a[0] - box[0]), round(a[0] + a[2] - box[0])] for a in r], "end": round(end - box[0])}
    t.js(f"{ci}.width = {w0}; return true"); settle()
    check("Window palette: no button lies on another or under Transform, 260 to 900 wide", bad == {}, bad)
    if SHOT:
        api.screenshot(SHOT.replace(".png", "_window.png"))
    d = t.rect("winDelete", ci)
    t.click(d[0] + d[2] / 2, d[1] + d[3] / 2); settle()
    check("Delete removes the selected window", len(json.loads(api.eval(f"JSON.stringify({CL}.staticStore.windows('c1','n1'))"))) == 1, {})
    settle(True)
    n1 = next(n for n in t.grade("c1")["nodes"] if n["id"] == "n1")
    gw = n1.get("params", {}).get("windows", [])
    check("window values are written into the grade node (one window left, moved)",
          len(gw) == 1 and 58 < gw[0]["pan"] < 62, {"windows": gw})
    # a window from before Soft 2-4 / Outside: Soft 1 went all around, and still does
    old = {"on": True, "invert": False, "size": 50, "aspect": 50, "pan": 50, "tilt": 50, "rotate": 0, "opacity": 100,
           "soft1": 12, "soft2": 0, "soft3": 0, "soft4": 0, "inside": 0, "outside": 0}
    G.set_grade(api, "c1", serial1({"gain-master": 1.5, "windows": [dict(old, type="linear"), dict(old, type="polygon",
                points=[[-0.5, -0.5], [0.5, -0.5], [0, 0.5]])]}), "old windows"); t.idle(True)
    before = canvas_frame(api, "oldwin_0.rgba").astype(int)
    t.click(*t.pt(f"{NE}.nodeScreenCenter('n1')")); t.idle()
    ws = json.loads(api.eval(f"JSON.stringify({CL}.staticStore.windows('c1','n1'))"))
    api.eval(f"{CL}.staticStore.setWindow('c1','n1',0,'soft1',12)"); settle(True); t.idle(True)
    kept = next(n for n in t.grade("c1")["nodes"] if n["id"] == "n1")["params"]["windows"]
    d = int(abs(canvas_frame(api, "oldwin_1.rgba").astype(int) - before).max())
    check("windows made before Soft 2-4 keep their look when they are edited",
          [ws[0][k] for k in ("soft2", "soft3", "soft4")] == [12, 12, 12] and ws[1]["outside"] == 12
          and kept[0].get("softSides") is True and d <= 1, {"shown": ws, "max": d})
    cu = t.rect("paletteTab_curves", f"{CL}.paletteBar")
    t.click(cu[0] + cu[2] / 2, cu[1] + cu[3] / 2); settle()
    check("back to Curves: curve editor shown, overlay hidden",
          api.eval(f"{ci}.paletteKind") == "curves" and api.eval(f"{CL}.windowOverlay.visible") is False, {})


def check_window_points(api, t, NE):
    """Polygon window points on the monitor: drag a point, double-click the outline to add
    one, right-click a point to remove it (3 stay at least)."""
    G.set_grade(api, "c1", serial1(), "window points"); t.idle()
    t.click(*t.pt(f"{NE}.nodeScreenCenter('n1')")); t.idle()
    ci = f"{CL}.curvesInspector"
    st = f"{CL}.staticStore"
    wt = t.rect("paletteTab_window", f"{CL}.paletteBar")
    t.click(wt[0] + wt[2] / 2, wt[1] + wt[3] / 2); settle()
    api.eval(f"(function(){{while({st}.windows('c1','n1').length) {{ {st}.selectWindow('c1','n1',0); {st}.deleteWindow('c1','n1') }} }})()")
    add = t.rect("winAdd_polygon", ci)
    t.click(add[0] + add[2] / 2, add[1] + add[3] / 2); settle()
    ov = f"{CL}.windowOverlay"
    def pts():
        return json.loads(api.eval(f"JSON.stringify({st}.windows('c1','n1')[0].points)"))
    def scr(k):
        return api.eval(f"(function(){{var o={ov}; var w={st}.windows('c1','n1')[0]; var q=o.pointItem(o.geo(w), w.points[{k}]); var p=o.mapToGlobal(q.x,q.y); return [p.x,p.y]}})()")
    p0 = pts()
    a = scr(1)
    t.drag(a[0], a[1], a[0] + 30, a[1] - 20, steps=8); settle()
    p1 = pts()
    moved = [i for i in range(len(p0)) if p0[i] != p1[i]]
    check("dragging a polygon point moves only that point", moved == [1] and p1[1][0] > p0[1][0] and p1[1][1] < p0[1][1], {"before": p0, "after": p1})
    b, c = scr(2), scr(3)
    mx, my = (b[0] + c[0]) / 2, (b[1] + c[1]) / 2
    xd("mousemove", int(mx), int(my)); settle()
    xd("click", "--repeat", "2", "--delay", "90", "1"); settle()
    p2 = pts()
    check("double-click on the outline adds a point there", len(p2) == len(p1) + 1, {"points": p2})
    d = scr(0)
    xd("mousemove", int(d[0]), int(d[1])); settle()
    xd("click", "3"); settle()
    p3 = pts()
    check("right-click on a point removes it", len(p3) == len(p2) - 1 and p3[0] != p2[0], {"points": p3})
    if SHOT:
        api.screenshot(SHOT.replace(".png", "_polygon.png"))
    api.eval(f"{st}.flush()"); t.idle()      # the last edit is written a moment later: not into the next test's grade
    cu = t.rect("paletteTab_curves", f"{CL}.paletteBar")
    t.click(cu[0] + cu[2] / 2, cu[1] + cu[3] / 2); settle()


def check_key_ui(api, t, NE):
    """Blue key ports on corrector nodes, a Key Mixer, key links dragged with the mouse (cycle refused,
    also over the picture's links), the inputs' modes, the Key palette's fields and its preview of the
    node's key; all of it in the grade, one undo step each."""
    G.set_grade(api, "c1", serial_grade(), "key ui"); t.idle()
    fit_view(api, t, NE)
    t.click(*t.pt(f"{NE}.nodeScreenCenter('n2')")); t.idle()
    g0 = t.grade("c1")
    st = f"{CL}.staticStore"
    vis = t.js(f"return [F({NE},'nodeKeyIn_n1').visible, F({NE},'nodeKeyOut_n1').visible]")
    check("corrector nodes show a blue key input and key output", vis == [True, True], {"vis": vis})
    a = t.pt(f"{NE}.keyPortScreen('n1', true)")
    b = t.pt(f"{NE}.keyPortScreen('n2', false, 0)")
    t.drag(a[0], a[1], b[0], b[1], steps=10); t.idle()
    kg = json.loads(api.eval(f"JSON.stringify({st}.keyGraph('c1'))"))
    check("dragging key out of node 1 onto key in of node 2 makes a key link",
          [(l["from"], l["to"], l["port"]) for l in kg["links"]] == [("n1", "n2", 0)], {"kg": kg})
    a = t.pt(f"{NE}.keyPortScreen('n2', true)")
    b = t.pt(f"{NE}.keyPortScreen('n1', false, 0)")
    t.drag(a[0], a[1], b[0], b[1], steps=10); t.idle()
    kg = json.loads(api.eval(f"JSON.stringify({st}.keyGraph('c1'))"))
    check("a key link that would close a loop is refused", len(kg["links"]) == 1, {"kg": kg})
    check("the key link is in the grade", t.grade("c1").get("keyLinks") == [{"from": "n1", "to": "n2", "port": 0}], {"grade": t.grade("c1")})
    km = api.eval(f"{st}.addKeyMixer('c1', 100, 130)")
    t.idle()
    api.eval(f"{NE}.fit()"); settle()
    m = t.pt(f"{NE}.keyMixerScreen('{km}')")
    vis = t.js(f"return F({NE},'keyMixer_{km}') ? F({NE},'keyMixer_{km}').visible : null")
    check("a Key Mixer node is drawn with two key inputs", m is not None and vis is True
          and len(json.loads(api.eval(f"JSON.stringify({NE}.klay.ports['{km}'].kin.map(function(p){{return p.port}}))"))) == 2, {"vis": vis})
    t.drag(m[0], m[1], m[0] + 40, m[1] + 20, steps=8); t.idle()
    kg = json.loads(api.eval(f"JSON.stringify({st}.keyGraph('c1'))"))
    mx = [x for x in kg["mixers"] if x["id"] == km][0]
    check("dragging the Key Mixer moves it", mx["x"] > 110 and mx["y"] > 135, {"mixer": mx})
    a = t.pt(f"{NE}.keyPortScreen('n1', true)")
    b = t.pt(f"{NE}.keyPortScreen('{km}', false, 1)")
    t.drag(a[0], a[1], b[0], b[1], steps=10); t.idle()
    kg = json.loads(api.eval(f"JSON.stringify({st}.keyGraph('c1'))"))
    nin = api.eval(f"{NE}.klay.mixers['{km}'].nin")
    check("key link into the mixer's second input; a spare third input appears",
          ("n1", km, 1) in [(l["from"], l["to"], l["port"]) for l in kg["links"]] and nin == 3, {"kg": kg, "nin": nin})
    # right-click on the second input: subtract, inverted
    b = t.pt(f"{NE}.keyPortScreen('{km}', false, 1)")
    for item in ("subtract", "invert"):
        xd("mousemove", int(b[0]), int(b[1])); settle(); xd("click", "3"); settle(True)
        if SHOT and item == "invert":
            api.screenshot(SHOT.replace(".png", "_key_input_menu.png"))
        r = t.js(f"var m=F({NE},'keyInput_{item}'); if(!m) return null; var p=m.mapToGlobal(m.width/2, m.height/2); return [p.x,p.y]")
        if r is None:           # a popup's items are not under the editor: found through the menu
            r = api.eval(f"(function(){{var m={NE}.keyInputMenuRef; for(var i=0;i<m.count;i++) if(m.itemAt(i).objectName==='keyInput_{item}') {{var p=m.itemAt(i).mapToGlobal(20, m.itemAt(i).height/2); return [p.x,p.y]}} return null}})()")
        t.click(r[0], r[1]); t.idle()
    ins = t.grade("c1")["keyMixers"][0]["params"]["inputs"]
    check("right-click on a mixer input sets its mode and invert", ins[1] == {"mode": "subtract", "invert": True} and ins[0] == {"mode": "add"}, {"inputs": ins})
    # Key palette
    ci = f"{CL}.curvesInspector"
    kt = t.rect("paletteTab_key", f"{CL}.paletteBar")
    t.click(kt[0] + kt[2] / 2, kt[1] + kt[3] / 2); settle()
    title = t.js(f"return F({ci},'paletteTitle').text")
    f = t.rect("key_inGain", ci)
    check("Key tab shows the Key palette (Key Input / Key Output / Qualifier)", title == "Key" and f is not None, {"title": title})
    api.eval(f"{st}.setKey('c1', 'n2', 'outGain', 0.5)"); settle()
    v = t.js(f"return F({ci},'key_outGain').value")
    check("Key palette fields show the node's values", abs(v - 0.5) < 1e-6, {"v": v})
    if SHOT:
        api.screenshot(SHOT.replace(".png", "_key.png"))
    api.eval(f"{st}.flush()"); t.idle()
    n2 = [n for n in t.grade("c1")["nodes"] if n["id"] == "n2"][0]
    check("the key values are in the node's key param, only the changed ones", n2["params"].get("key") == {"outGain": 0.5}, {"n2": n2})
    # the preview: n2's key = n1's key (all white) * 0.5
    img = f"F({ci},'keyPreviewImage')"
    for _ in range(40):
        kn = api.eval("Matte.keyNode")
        if kn == "n2":
            break
        settle()
    settle(True)
    path = os.path.join(WORK, "gcs_key_preview.png")
    if os.path.exists(path):
        os.remove(path)
    t.js(f"{img}.grabToImage(function(r){{ r.saveToFile('{path}') }}); return true")
    saved(path)
    mid = None
    if os.path.exists(path):
        from PIL import Image
        im = Image.open(path).convert("RGB")
        mid = im.getpixel((im.width // 2, im.height // 2))
    check("the Key palette shows the node's key (a grey of one half)", kn == "n2" and mid is not None and all(abs(c - 128) <= 3 for c in mid), {"node": kn, "mid": mid})
    # the Highlight shows the same key, the Key palette's values included
    api.exec(f"{CL}.highlightMode = 'bw'; return true;")
    api.wait_for("Matte.mode === 'bw' && Matte.usingProbe()"); settle(True); settle(True)
    hp = os.path.join(WORK, "gcs_key_highlight.png")
    api.eval(f"{CL}.highlightImage.grabToImage(function(r){{ r.saveToFile('{hp}') }})")
    saved(hp)
    hm = None
    if os.path.exists(hp):
        from PIL import Image
        im = Image.open(hp).convert("RGB")
        hm = im.getpixel((im.width // 2, im.height // 2))
    check("Matte B/W shows the node's whole key (also one half)", hm is not None and all(abs(c - 128) <= 3 for c in hm), {"mid": hm})
    api.exec(f"{CL}.highlightMode = ''; return true;"); settle()
    api.eval("editingWorkspaceLoader.item.timelinePanel.undo()" if api.eval("typeof editingWorkspaceLoader.item.timelinePanel.undo") == "function" else "null")
    t.idle()
    n2 = [n for n in t.grade("c1")["nodes"] if n["id"] == "n2"][0]
    check("undo takes the key value back", "key" not in n2["params"], {"n2": n2})
    api.eval(f"{NE}.selectKeyMixer('{km}')"); api.eval(f"{NE}.deleteSelected()"); settle()
    kg = json.loads(api.eval(f"JSON.stringify({st}.keyGraph('c1'))"))
    check("deleting the Key Mixer removes it and its key links", kg["mixers"] == [] and len(kg["links"]) == 1
          and "keyMixers" not in t.grade("c1"), {"kg": kg})
    api.eval(f"{CL}.gradeOps.removeNode('n1')"); t.idle()
    check("deleting a node removes its key links", "keyLinks" not in t.grade("c1") and len(t.grade("c1")["nodes"]) == len(g0["nodes"]) - 1, {"grade": t.grade("c1")})
    cu = t.rect("paletteTab_curves", f"{CL}.paletteBar")
    t.click(cu[0] + cu[2] / 2, cu[1] + cu[3] / 2); settle()


def check_flush_on_timeline_switch(api, t):
    """A palette change is written to the grade 450 ms after it stops; a timeline switch inside
    that window must still put it on THIS timeline's clip (TimelineStore.flushPending)."""
    st = f"{CL}.staticStore"
    api.eval(f"{st}.setQualifier('c1','n1','mode','rgb')"); settle(True)
    api.eval(f"{st}.setQualifier('c1','n1','mode','lum')")   # staged, not yet written
    r = json.loads(api.eval("JSON.stringify(root.timelineStoreRef.create('Flush test', ''))"))
    t.idle(True)
    back = json.loads(api.eval("JSON.stringify(root.timelineStoreRef.switchTo('tl1', null))"))
    for _ in range(60):
        if api.eval(f"{P}.clipsModel.count") > 0:
            break
        settle()
    t.idle(True)
    g = t.grade("c1")
    n1 = [n for n in (g or {}).get("nodes", []) if n.get("id") == "n1"]
    mode = ((n1[0].get("params") or {}).get("qualifier") or {}).get("mode") if n1 else None
    check("a staged qualifier change survives an immediate timeline switch (written before the switch)",
          r.get("ok") and back.get("ok") and mode == "lum", {"create": r, "back": back, "mode": mode})
    api.exec("var s = root.timelineStoreRef; s.remove(s.order[s.order.length - 1]); return true;")
    t.idle()


def check_window_only_matte(api, t, NE, st):
    """A node with ONLY a window (no qualifier): Matte B/W is white inside the circle, black outside;
    Highlight keeps the inside in colour. Measured on the matte image the monitor shows."""
    from PIL import Image
    api.eval(f"{st}.resetQualifier('c1','n1')")
    api.eval(f"(function(){{while({st}.windows('c1','n1').length) {{ {st}.selectWindow('c1','n1',0); {st}.deleteWindow('c1','n1') }} }})()")
    api.eval(f"{st}.addWindow('c1','n1','circle')"); t.idle(True)
    # the thumbnail's selection follows on a timer: wait for this one (only the circle, no qualifier)
    t.wait(f"(function(){{var k=JSON.parse({NE}.thumbKeySig || '[]')[0]; return !!k && k.windows.length === 1 && k.windows[0].type === 'circle'"
           f" && !{st}.qualifierActive('c1','n1')}})()", 20)
    settle()
    th = t.js(f"var i=F({NE},'nodeThumb_n1'); var p=i.mapToItem(null,0,0); return [p.x,p.y,i.width,i.height,i.source.toString(),i.paintedWidth,i.paintedHeight]")
    tshot = os.path.join(WORK, "keyed_thumb.png")
    api.screenshot(tshot); settle()
    from PIL import Image as _I
    ti = _I.open(tshot).convert("RGB")
    tc = ti.getpixel((int(th[0] + th[2] / 2), int(th[1] + th[3] / 2)))
    to = ti.getpixel((int(th[0] + 3), int(th[1] + 3)))
    check("node thumbnail shows the node's selection (Resolve): outside the circle mid grey",
          th[4].count("_") >= 1 and all(abs(c - 128) < 12 for c in to) and max(tc) - min(tc) + abs(sum(tc) / 3 - 128) > 12,
          {"thumb": th, "centre": tc, "corner": to})
    ws = json.loads(api.eval(f"JSON.stringify({st}.windows('c1','n1'))"))
    qs, wsx = f"{st}.qualifier('c1','n1')", f"{st}.windows('c1','n1')"
    mc = api.eval(f"Matte.matteAt(0.5, 0.5, {qs}, {wsx})")
    mo = api.eval(f"Matte.matteAt(0.03, 0.05, {qs}, {wsx})")
    b = t.rect("highlight_bw", f"{CL}.projectMonitor")
    t.click(b[0] + b[2] / 2, b[1] + b[3] / 2); settle(True)
    r = api.eval(f"(function(){{var o={CL}.highlightImage; var p=o.mapToItem(null,0,0); return [p.x,p.y,o.width,o.height,o.status]}})()")
    shot = os.path.join(WORK, "window_matte.png")
    api.screenshot(shot); settle()
    im = Image.open(shot).convert("RGB")
    cpx = im.getpixel((int(r[0] + r[2] / 2), int(r[1] + r[3] / 2)))
    opx = im.getpixel((int(r[0] + r[2] * 0.03), int(r[1] + r[3] * 0.05)))
    check("window only (circle, no qualifier): matte white inside, black outside - computed and on the monitor",
          mc > 0.95 and mo < 0.05 and min(cpx) > 200 and max(opx) < 40,
          {"windows": ws, "matteAt": [mc, mo], "screen": [cpx, opx], "img": r})
    # the clip moved / shrunk by Position and Zoom (Effects tab): the Highlight follows the clip on
    # the monitor, the Effects-tab placement stays, the matte is laid on top of it
    fx0 = api.eval(f"JSON.stringify({P}.clipEffects('c1'))")
    cw, chh = api.eval(f"{E}.canvasWidth"), api.eval(f"{E}.canvasHeight")
    tf = [{"id": "fx_pz", "type": "transform", "name": "Position and Zoom", "enabled": True,
           "params": {"fposx": cw * 0.25, "fposy": chh * 0.25, "fwidth": cw * 0.5, "fheight": chh * 0.5}}]
    api.exec(f"{P}.setClipEffects('c1', JSON.parse({json.dumps(fx0)}).concat({json.dumps(tf)}), true); return true;")
    t.idle(True)
    pr = api.eval(f"(function(){{var r={CL}.placedRect, m={CL}.monitorPic, o={CL}.highlightImage, p=o.mapToItem(null,0,0), q={CL}.projectMonitor.overlayLayer.mapToItem(null,r.x,r.y);"
                  f"return [q.x,q.y,r.width,r.height,p.x,p.y,o.width,o.height,m.width,m.height]}})()")
    shot2 = os.path.join(WORK, "window_matte_placed.png")
    api.screenshot(shot2); settle()
    im2 = Image.open(shot2).convert("RGB")
    ctr = im2.getpixel((int(pr[0] + pr[2] / 2), int(pr[1] + pr[3] / 2)))
    cor = im2.getpixel((int(pr[0] + pr[2] * 0.04), int(pr[1] + pr[3] * 0.06)))
    check("Position and Zoom on the clip: the Highlight / matte sits on the clip's placed picture (half size, centred)",
          abs(pr[2] - pr[8] / 2) < 3 and abs(pr[3] - pr[9] / 2) < 3 and abs(pr[4] - pr[0]) < 3 and abs(pr[5] - pr[1]) < 3
          and abs(pr[6] - pr[2]) < 4 and min(ctr) > 200 and max(cor) < 40, {"rects": pr, "centre": ctr, "corner": cor})
    po = f"{CL}.pickOverlay"
    pg = api.eval(f"(function(){{var o={po}; var p=o.mapToItem(null,0,0); return [p.x,p.y,o.width,o.height]}})()")
    check("the picker area is the clip's placed picture too", abs(pg[0] - pr[0]) < 2 and abs(pg[2] - pr[2]) < 2, {"picker": pg, "placed": pr})
    api.exec(f"{P}.setClipEffects('c1', JSON.parse({json.dumps(fx0)}), true); return true;")
    t.idle(True)
    b = t.rect("highlight_off", f"{CL}.projectMonitor")
    t.click(b[0] + b[2] / 2, b[1] + b[3] / 2); settle()
    api.eval(f"(function(){{while({st}.windows('c1','n1').length) {{ {st}.selectWindow('c1','n1',0); {st}.deleteWindow('c1','n1') }} }})()")


def check_picker_highlight(api, t, NE):
    """The qualifier picker on the monitor picture (a click on the yellow bar switches on a hue range
    around yellow) and the Highlight view (image://matte over the picture, B/W matte white on the
    yellow bar only). Values in ColourStaticStore, the grade stays unchanged."""
    G.set_grade(api, "c1", serial1(), "picker"); t.idle()
    t.click(*t.pt(f"{NE}.nodeScreenCenter('n1')")); t.idle()
    # n1 turns the hues by 120 degrees: the monitor shows the yellow bar in another colour, but
    # the picker samples n1's INPUT (Resolve), where it is still yellow
    api.eval(f"{CL}.gradeOps.setNodeParam('n1', 'hue', 120, 'test hue')"); t.idle()
    st = f"{CL}.staticStore"
    api.eval(f"{st}.resetQualifier('c1','n1')"); api.eval(f"{st}.setQualifier('c1','n1','mode','hsl')")
    # the window left on n1 by check_qualifier_window would limit the matte to its shape
    api.eval(f"(function(){{while({st}.windows('c1','n1').length) {{ {st}.selectWindow('c1','n1',0); {st}.deleteWindow('c1','n1') }} }})()")
    api.eval(f"{st}.setQualifier('c1','n1','tool','picker')")
    ci = f"{CL}.curvesInspector"
    tab = t.rect("paletteTab_qualifier", f"{CL}.paletteBar")
    t.click(tab[0] + tab[2] / 2, tab[1] + tab[3] / 2); settle()
    g0 = json.dumps(t.grade("c1"))
    for _ in range(40):
        pi = api.eval(f"{CL}.timelineEngine.gradeProbeInfo()")
        if pi and pi.get("node") == "n1" and pi.get("width", 0) > 0:
            break
        settle()
    sm = api.eval("Matte.sample(0.42, 0.92, 2)")
    check("the picker samples n1's input picture (the grade element's probe), not the graded monitor",
          pi.get("node") == "n1" and pi.get("width", 0) >= 320 and api.eval("Matte.usingProbe()") is True
          and abs(sm.get("hue", -99) - 38.9) < 4, {"probe": pi, "sample": sm})
    po = f"{CL}.pickOverlay"
    vis = api.eval(f"{po}.visible")
    p = api.eval(f"(function(){{var o={po}; var a=o.mapToGlobal(o.width*0.42, o.height*0.92); var b=o.mapToGlobal(o.width*0.43, o.height*0.95); return [a.x,a.y,b.x,b.y]}})()")
    t.drag(p[0], p[1], p[2], p[3], steps=4); settle()
    q = json.loads(api.eval(f"JSON.stringify({st}.qualifier('c1','n1'))"))
    # yellow = 60 deg -> hue bar (60 - 280 + 360) / 3.6 = 38.9
    check("picker stroke on the yellow bar: hue range on around yellow, sat / lum ranges on",
          vis is True and q["hue"]["on"] and abs(q["hue"]["center"] - 38.9) < 3 and q["hue"]["width"] < 15
          and q["sat"]["on"] and q["lum"]["on"], {"vis": vis, "hue": q["hue"], "sat": q["sat"], "lum": q["lum"]})
    qs = f"{st}.qualifier('c1','n1')"
    ws = f"{st}.windows('c1','n1')"
    my = api.eval(f"Matte.matteAt(0.42, 0.92, {qs}, {ws})")
    mb = api.eval(f"Matte.matteAt(0.58, 0.92, {qs}, {ws})")
    mr = api.eval(f"Matte.matteAt(0.08, 0.92, {qs}, {ws})")
    check("matte: yellow selected, blue and red not", my > 0.9 and mb < 0.05 and mr < 0.05, {"yellow": my, "blue": mb, "red": mr})
    check("picking does NOT turn the highlight on (as in Resolve)",
          api.eval(f"{CL}.highlightMode") == "", {"mode": api.eval(f"{CL}.highlightMode")})
    zp = api.eval(f"(function(){{function F(o,n){{if(!o)return null;if(o.objectName===n)return o;var c=o.children||[];"
                  f"for(var i=0;i<c.length;i++){{var r=F(c[i],n);if(r)return r}}return null}}"
                  f"var z=F({CL}.projectMonitor,'zoomPanArea'), l={CL}.projectMonitor.overlayLayer; return [z.z, l.z, z.parent===l.parent]}})()")
    check("the zoom pan area sits below the overlay layer (the picker's cross cursor wins)",
          zp[0] < zp[1] and zp[2] is True, {"z": zp})
    # picker - on the green bar does nothing (not selected); picker + on green widens the hue range
    api.eval(f"{st}.setQualifier('c1','n1','tool','pickerPlus')")
    p = api.eval(f"(function(){{var o={po}; var a=o.mapToGlobal(o.width*0.25, o.height*0.92); return [a.x,a.y]}})()")
    t.click(p[0], p[1]); settle()
    q2 = json.loads(api.eval(f"JSON.stringify({st}.qualifier('c1','n1'))"))
    mg = api.eval(f"Matte.matteAt(0.25, 0.92, {qs}, {ws})")
    check("picker + on the green bar adds green to the range", q2["hue"]["width"] > q["hue"]["width"] + 10 and mg > 0.9 and
          api.eval(f"Matte.matteAt(0.42, 0.92, {qs}, {ws})") > 0.9, {"hue": q2["hue"], "green": mg})
    api.eval(f"{st}.setQualifier('c1','n1','tool','pickerMinus')")
    t.click(p[0], p[1]); settle()
    mg2 = api.eval(f"Matte.matteAt(0.25, 0.92, {qs}, {ws})")
    check("picker - on the green bar takes green out again, yellow stays", mg2 < 0.05 and
          api.eval(f"Matte.matteAt(0.42, 0.92, {qs}, {ws})") > 0.9, {"hue": json.loads(api.eval(f"JSON.stringify({qs}.hue)")), "green": mg2})
    # Highlight
    r0 = api.eval("Matte.revision")
    b = t.rect("highlight_bw", f"{CL}.projectMonitor")
    t.click(b[0] + b[2] / 2, b[1] + b[3] / 2)
    for _ in range(50):
        if api.eval("Matte.revision") > r0 + 1:
            break
        settle()
    settle(True)
    hv = api.eval(f"{CL}.highlightImage.visible")
    path = os.path.join(WORK, "gcs_matte_bw.png")
    ok = api.eval(f"{CL}.highlightImage.grabToImage(function(r){{ r.saveToFile('{path}') }})")
    saved(path)
    stats = None
    try:
        from PIL import Image
        im = Image.open(path).convert("L")
        w, h = im.size
        # y 0.80: inside the bars (lower, the picture's slightly turned edge mixes red and green
        # into a thin yellow line - rightly selected, but not a bar)
        row = [im.getpixel((int(w * f), int(h * 0.80))) for f in (0.08, 0.25, 0.42, 0.58, 0.75, 0.92)]
        stats = row
    except Exception as e:
        stats = str(e)
    check("Matte B/W highlight over the picture: white on the yellow bar only",
          hv is True and api.eval("Matte.mode") == "bw" and isinstance(stats, list) and stats[2] > 200
          and all(v < 40 for i, v in enumerate(stats) if i != 2), {"visible": hv, "row": stats})
    # the Highlight picture is the same matte matteAt() computes (both from n1's input probe)
    ma = [api.eval(f"Matte.matteAt({f}, 0.80, {qs}, {ws})") for f in (0.08, 0.25, 0.42, 0.58, 0.75, 0.92)]
    check("Highlight matches matteAt() point by point (same source picture, same maths)",
          isinstance(stats, list) and all(abs(v / 255.0 - m) < 0.2 for v, m in zip(stats, ma)),
          {"highlight": stats, "matteAt": ma})
    if SHOT:
        api.screenshot(SHOT.replace(".png", "_highlight.png"))
    b = t.rect("highlight_colour", f"{CL}.projectMonitor")
    t.click(b[0] + b[2] / 2, b[1] + b[3] / 2); settle(True)
    check("Highlight (colour) mode", api.eval("Matte.mode") == "colour", {})
    b = t.rect("highlight_off", f"{CL}.projectMonitor")
    t.click(b[0] + b[2] / 2, b[1] + b[3] / 2); settle()
    check("Highlight off hides the matte image", api.eval(f"{CL}.highlightImage.visible") is False and api.eval("Matte.mode") == "", {})
    hb = (f"(function(){{function F(o){{if(!o)return null;if(o.objectName==='highlightButtons')return o;var c=o.children||[];"
          f"for(var i=0;i<c.length;i++){{var r=F(c[i]);if(r)return r}}return null}} var b=F({CL}.projectMonitor);"
          f" return [b.visible, b.enabled, b.parent.objectName]}})()")
    shown_sel = api.eval(hb)
    api.exec(f"{NE}.selectedNodeId = ''; return true;"); settle()
    shown_none = api.eval(hb)
    api.exec(f"{NE}.selectedNodeId = 'n1'; return true;"); settle()
    check("Off / Highlight / Matte B/W in the monitor header, always shown, enabled only with a corrector node selected",
          shown_sel == [True, True, "monitorHeaderRight"] and shown_none == [True, False, "monitorHeaderRight"]
          and api.eval(hb)[1] is True, {"selected": shown_sel, "none": shown_none})
    settle(True)
    sq = json.loads(api.eval(f"JSON.stringify({CL}.staticStore.qualifier('c1','n1'))"))
    gq = next(n for n in t.grade("c1")["nodes"] if n["id"] == "n1").get("params", {}).get("qualifier", {})
    check("picker result is in the grade (the same ranges as the palette shows)",
          all(gq.get(r) == sq[r] for r in ("hue", "sat", "lum")), {"grade": {r: gq.get(r) for r in ("hue", "sat", "lum")}})
    check_window_only_matte(api, t, NE, st)
    tl = t.rect("qualTool_picker", ci)
    api.eval(f"{st}.setQualifier('c1','n1','tool','picker')"); settle()
    t.click(tl[0] + tl[2] / 2, tl[1] + tl[3] / 2); settle()
    off1 = (api.eval(f"{st}.qualifier('c1','n1').tool"), api.eval(f"{po}.visible"))
    t.click(tl[0] + tl[2] / 2, tl[1] + tl[3] / 2); settle()
    on1 = (api.eval(f"{st}.qualifier('c1','n1').tool"), api.eval(f"{po}.visible"))
    xd("key", "Escape"); settle()
    off2 = (api.eval(f"{st}.qualifier('c1','n1').tool"), api.eval(f"{po}.visible"))
    check("picker off: click the lit tool again (and Esc) - no tool, no picking on the monitor",
          off1 == ("", False) and on1 == ("picker", True) and off2 == ("", False), {"click": off1, "again": on1, "esc": off2})
    fx = t.js(f"var a=F({ci},'finesse_blackClip'), b=F({ci},'qual_hue_center'); var pa=a.mapToItem(null,0,0), pb=b.mapToItem(null,0,0); return [pa.x,pa.y,pb.x,pb.y]")
    check("Matte Finesse sits beside the ranges (right of them), not under", fx[0] > fx[2] + 100, {"pos": fx})
    api.eval(f"{st}.setQualifier('c1','n1','finessePage',1)"); settle()
    t.js(f"var f=F({ci},'qualifierFlick'); f.contentX = Math.max(0, f.contentWidth - f.width); return true"); settle()   # Matte Finesse scrolled into view
    fr = t.rect("finesse_blackClip", ci)
    b0 = api.eval(f"{st}.qualifier('c1','n1').finesse.blackClip")
    xd("mousemove", int(fr[0] + fr[2] / 2), int(fr[1] + fr[3] / 2)); settle()
    xd("click", "--repeat", 6, "--delay", 40, 4); settle(True)
    b1 = api.eval(f"{st}.qualifier('c1','n1').finesse.blackClip")
    check("wheel over a Matte Finesse slider: 6 notches up = +6 (a hundredth of 0..100 each)", abs(b1 - (b0 + 6)) < 0.01, {"before": b0, "after": b1})
    t.js(f"F({ci},'qualifierFlick').contentX = 0; return true")
    qf = t.js(f"var f=F({ci},'qualifierFlick'); var a=F({ci},'qualTool_featherPlus'), b=F({ci},'finesse_blackClip');"
              f"var pa=a.mapToItem(f.contentItem,0,0), pb=b.mapToItem(f.contentItem,0,0); return [f.width,f.contentWidth,pa.x+a.width,pb.x]")
    check("narrow palette: scrolls sideways, the tools never run into Matte Finesse",
          qf[3] > qf[2] + 20 and (qf[0] >= 640 or qf[1] >= 640), {"flick": qf})
    api.eval(f"{st}.setQualifier('c1','n1','tool','picker')")
    cu = t.rect("paletteTab_curves", f"{CL}.paletteBar")
    t.click(cu[0] + cu[2] / 2, cu[1] + cu[3] / 2); settle()


def check_qualifier_3d(api, t, NE):
    """The 3D mode: lines on the monitor become the strokes list (one undo step each), a subtracting one
    takes its colour out, a patch switches one off, the trash can removes it; the values reach the grade."""
    G.set_grade(api, "c1", serial1(), "3d"); t.idle()
    t.click(*t.pt(f"{NE}.nodeScreenCenter('n1')")); t.idle()
    st, ci, po = f"{CL}.staticStore", f"{CL}.curvesInspector", f"{CL}.pickOverlay"
    tab = t.rect("paletteTab_qualifier", f"{CL}.paletteBar")
    t.click(tab[0] + tab[2] / 2, tab[1] + tab[3] / 2); settle()
    m3 = t.rect("paletteTab_mode3d", ci)
    t.click(m3[0] + m3[2] / 2, m3[1] + m3[3] / 2); settle()
    api.eval(f"{st}.setQualifier('c1','n1','tool','picker')")
    for _ in range(60):
        pi = api.eval(f"{CL}.timelineEngine.gradeProbeInfo()")
        if pi and pi.get("node") == "n1" and pi.get("width", 0) > 0:
            break
        settle()
    qs, ws = f"{st}.qualifier('c1','n1')", f"{st}.windows('c1','n1')"
    qual = lambda: json.loads(api.eval(f"JSON.stringify({qs})"))
    stored = lambda: (next(n for n in t.grade("c1")["nodes"] if n["id"] == "n1").get("params") or {}).get("qualifier") or {}
    at = lambda x: api.eval(f"Matte.matteAt({x}, 0.92, {qs}, {ws})")
    line = lambda x: api.eval(f"(function(){{var o={po}; var a=o.mapToGlobal(o.width*{x}, o.height*0.92); var b=o.mapToGlobal(o.width*{x + 0.02}, o.height*0.95); return [a.x,a.y,b.x,b.y]}})()")
    check("3D mode: its icon switches the palette, nothing is selected yet (the node works on everything)",
          qual()["mode"] == "3d" and api.eval(f"{st}.qualifierActive('c1','n1')") is False, {"mode": qual()["mode"]})
    t.drag(*line(0.42), steps=5); settle()
    s = stored().get("d3", {}).get("strokes", [])
    c = s[0]["colors"][0] if s else [0, 0, 0]
    check("3D: a line over the yellow bar is one entry of the list, with its colour and its path; yellow is selected, blue and red are not",
          len(s) == 1 and not s[0].get("sub") and c[0] > 0.6 and c[1] > 0.6 and c[2] < 0.3 and len(s[0]["points"]) > 1
          and at(0.42) > 0.9 and at(0.58) < 0.05 and at(0.08) < 0.05, {"strokes": s, "m": [at(0.42), at(0.58), at(0.08)]})
    check("3D: Show Paths draws the line on the monitor", api.eval(f"{CL}.qualifierPaths.visible") is True, {})
    t.drag(*line(0.25), steps=5); settle()
    g1 = at(0.25)
    p = line(0.25)
    xd("keydown", "ctrl"); t.drag(*p, steps=5); xd("keyup", "ctrl"); settle()
    s = stored()["d3"]["strokes"]
    check("3D: a second line adds green, with Ctrl it takes green out again; yellow stays",
          len(s) == 3 and s[2]["sub"] is True and g1 > 0.9 and at(0.25) < 0.5 and at(0.42) > 0.9, {"n": len(s), "green": [g1, at(0.25)], "yellow": at(0.42)})
    r = t.rect("q3Patch_2", ci)
    t.click(r[0] + r[2] / 2, r[1] + r[3] / 2); settle()
    check("3D: a click on a colour patch leaves that line out", stored()["d3"]["strokes"][2]["on"] is False and at(0.25) > 0.9, {"green": at(0.25)})
    if SHOT:
        api.screenshot(SHOT.replace(".png", "_qualifier3d.png"))
    r = t.rect("q3Delete_1", ci)
    t.click(r[0] + r[2] / 2, r[1] + r[3] / 2); settle()
    n1 = len(stored()["d3"]["strokes"])
    api.exec(f"{P}.undo(); return true;"); t.idle()
    n2 = len(stored()["d3"]["strokes"])
    check("3D: the trash can removes a line, undo brings it back", (n1, n2) == (2, 3), {"after": n1, "undone": n2})
    r = t.rect("q3Kind_luma", ci)
    t.click(r[0] + r[2] / 2, r[1] + r[3] / 2); settle()
    api.eval(f"{st}.setQualifier('c1','n1','d3.tol',33)"); api.eval(f"{st}.flush()")
    d = stored()["d3"]
    check("3D: Luma and the tolerance are in the grade", d["kind"] == "luma" and d["tol"] == 33, {"kind": d["kind"], "tol": d["tol"]})
    api.eval(f"{st}.resetQualifier('c1','n1')"); api.eval(f"{st}.setQualifier('c1','n1','mode','hsl')")
    cu = t.rect("paletteTab_curves", f"{CL}.paletteBar")
    t.click(cu[0] + cu[2] / 2, cu[1] + cu[3] / 2); settle()


def check_live_curve(api, t, NE):
    """A curve point dragged with the real mouse on a PAUSED monitor: the monitor follows the drag
    before release (the dragged point is part of the live value), and the release stores one undo step."""
    pts = "m:0,0;0.5,0.5;1,1|r:0,0;1,1|g:0,0;1,1|b:0,0;1,1"
    G.set_grade(api, "c1", serial1({"curve-points": pts}), "live curve"); t.idle()
    t.click(*t.pt(f"{NE}.nodeScreenCenter('n1')")); t.idle(True)
    pr = t.rect("curvePlot", f"{CL}.curvesInspector")
    look = t.js(f"var ce=F({CL}.curvesInspector,'gradeCurveEditor'); return [ce.resolveLook, ce.histogram.length, ce.plotHeight]")
    check("Colour curves: Resolve look - picture histogram behind the curve, fine grid, plot fills the palette",
          look[0] is True and look[1] == 768 and look[2] >= 160, {"look": look})
    side = t.js(f"var p=F({CL}.curvesInspector,'curveEditPanel'), ce=F({CL}.curvesInspector,'gradeCurveEditor');"
                f" var q=p.mapToItem(null,0,0), c=ce.mapToItem(null,0,0); return [p.visible, q.x > c.x + ce.width - 2, ce.width]")
    # gang (Resolve's chain before Y R G B): on by default - a Y edit acts on R, G and B through the Y curve
    ci_ = f"{CL}.curvesInspector"
    gang0 = t.js(f"return {ci_}.curveGang")
    u0 = t.undo_count()
    t.js(f"var ce=F({ci_},'gradeCurveEditor'); ce.addPointAt(ce.xForI(0.25), ce.yForO(0.4)); return true"); t.idle()
    cp = t.grade("c1")["nodes"][0]["params"].get("curve-points", "")
    segs = dict(p.split(":", 1) for p in cp.split("|"))
    # once: the engine puts the Y curve on R, G and B; a copy in r / g / b would apply it twice
    ganged = "0.25" in segs.get("m", "") and all("0.25" not in segs.get(c, "") for c in "rgb")
    rb = t.js(f"var b=F({ci_},'curveChan_r'); var p=b.mapToGlobal(b.width/2,b.height/2); return [p.x,p.y]")
    t.click(rb[0], rb[1]); settle()
    chan = t.js(f"return F({ci_},'gradeCurveEditor').activeChannel")
    gang1 = t.js(f"return {ci_}.curveGang")
    t.js(f"var ce=F({ci_},'gradeCurveEditor'); ce.addPointAt(ce.xForI(0.75), ce.yForO(0.9)); return true"); t.idle()
    cp2 = t.grade("c1")["nodes"][0]["params"].get("curve-points", "")
    segs2 = dict(p.split(":", 1) for p in cp2.split("|"))
    check("curve gang: on by default, a Y edit is stored once (Y acts on R G B together); clicking R ungangs and edits R alone",
          gang0 is True and ganged and gang1 is False and chan == "r" and "0.75" in segs2["r"]
          and all("0.75" not in segs2[c] for c in "mgb"), {"cp": cp, "cp2": cp2, "gang": [gang0, gang1]})
    gb = t.js(f"var b=F({ci_},'curveGang'); var p=b.mapToGlobal(b.width/2,b.height/2); return [p.x,p.y]")
    t.click(gb[0], gb[1]); settle()
    check("curve gang: the chain button gangs again (Y edited)", t.js(f"return {ci_}.curveGang") is True
          and t.js(f"return F({ci_},'gradeCurveEditor').activeChannel") == "m", {})
    # the chain is a switch: a second click ungangs, Y alone stays lit; a third gangs again
    lit = lambda: t.js(f"return ['m','r','g','b'].map(function(c){{return F({ci_},'curveChan_'+c).lit}}).concat([F({ci_},'curveGang').icon.color.toString()])")  # noqa: E731
    on1 = lit(); t.click(*gb); settle()
    off1 = lit(); offch = t.js(f"return F({ci_},'gradeCurveEditor').activeChannel")
    if SHOT:
        api.screenshot(SHOT.replace(".png", "_ungang.png"))
    t.click(*gb); settle(); on2 = lit()
    check("curve gang: the chain button is a switch - off = grey chain, only Y lit; on = white chain, all four lit",
          on1 == on2 == [True] * 4 + ["#ffffff"] and off1 == [True, False, False, False, "#888888"] and offch == "y",
          {"on": on1, "off": off1, "on2": on2, "channel": offch})
    # chain off: a Y edit is the luma-only curve - stored beside the others, brightness changes, colours stay
    flat = "m:0.0000,0.0000;1.0000,1.0000|r:0.0000,0.0000;1.0000,1.0000|g:0.0000,0.0000;1.0000,1.0000|b:0.0000,0.0000;1.0000,1.0000"
    G.set_grade(api, "c1", serial1({"curve-points": flat}), "luma curve base"); t.idle(True)
    y0 = canvas_frame(api, "cv_y0.rgba").astype(int)
    t.click(*gb); settle()
    t.js(f"var ce=F({ci_},'gradeCurveEditor'); ce.addPointAt(ce.xForI(0.4), ce.yForO(0.5)); return true"); t.idle(True)
    cpy = t.grade("c1")["nodes"][0]["params"].get("curve-points", "")
    dy = (canvas_frame(api, "cv_y1.rgba").astype(int) - y0)[..., :3]
    y1 = y0[..., :3] + dy
    free = (y1.min(-1) > 3) & (y1.max(-1) < 252) & (y0[..., :3].min(-1) > 3) & (y0[..., :3].max(-1) < 252)
    spread = int((dy.max(-1) - dy.min(-1))[free].max()) if free.any() else -1
    check("curve gang off: Y edits the luma-only curve (own section, R G B move together on the monitor)",
          cpy.startswith(flat + "|y:") and int(abs(dy).max()) > 8 and 0 <= spread <= 2,
          {"cp": cpy, "max": int(abs(dy).max()), "spread": spread, "px": int(free.sum())})
    t.click(*gb); settle()
    G.set_grade(api, "c1", serial1({"curve-points": pts}), "curves back"); t.idle()
    t.click(*t.pt(f"{NE}.nodeScreenCenter('n1')")); t.idle()
    check("Colour curves: Edit panel (Y R G B, intensity, Soft Clip) right of the plot like Resolve; R picks the red curve",
          side[0] is True and side[1] is True and side[2] > 150 and chan == "r", {"side": side, "chan": chan})
    st = t.js(f"var ce=F({CL}.curvesInspector,'gradeCurveEditor'); return [ce.value, ce.dragging, JSON.stringify(ce.curves.m), {CL}.curvesInspector.nodeId, {P}.selectedClipId]")
    check("curve editor shows the stored curve after earlier curve edits (value binding intact)", pr is not None and st and st[0] == pts and "0.5" in st[2], {"editor": st})
    if pr is None:
        return
    base = canvas_frame(api, "lc_base.rgba")
    x, y = pr[0] + pr[2] * 0.5, pr[1] + pr[3] * 0.5
    u0 = t.undo_count()
    xd("mousemove", int(x), int(y)); settle()
    xd("mousedown", 1)
    for i in range(1, 9):
        xd("mousemove", int(x), int(y - 5 * i)); settle()
    settle(True)
    g1 = canvas_frame(api, "lc_g1.rgba")
    u1 = t.undo_count()
    xd("mouseup", 1); t.idle(True)
    p = t.grade("c1")["nodes"][0]["params"].get("curve-points", "")
    check("curve drag: monitor follows BEFORE release, nothing stored during the drag",
          base is not None and g1 is not None and G.mean_diff(g1, base) > 1.0 and u1 == u0,
          {"d": None if g1 is None or base is None else G.mean_diff(g1, base), "undo": [u0, u1]})
    check("curve drag: release stores the moved point (one undo step)",
          p != pts and t.undo_count() == u0 + 1, {"points": p, "undo": [u0, t.undo_count()]})
    G.set_grade(api, "c1", serial1(), "restore"); t.idle()
    t.click(*t.pt(f"{NE}.nodeScreenCenter('n1')")); t.idle()


def check_curve_panel(api, t, NE):
    """Curves palette: curve intensity and Soft Clip (gang, channels, reset) reach the grade and the picture."""
    ci = f"{CL}.curvesInspector"
    par = lambda: t.grade("c1")["nodes"][0].get("params", {})  # noqa: E731
    centre = lambda n: t.js(f"var b=F({ci},'{n}'); var p=b.mapToGlobal(b.width/2,b.height/2); return [p.x,p.y]")  # noqa: E731
    cv = "m:0,0;0.5,0.8;1,1|r:0,0;1,1|g:0,0;1,1|b:0,0;1,1"
    G.set_grade(api, "c1", serial1(), "panel base"); t.idle()
    plain = canvas_frame(api, "cp_plain.rgba")
    G.set_grade(api, "c1", serial1({"curve-points": cv}), "panel curve"); t.idle()
    t.click(*t.pt(f"{NE}.nodeScreenCenter('n1')")); t.idle()
    full = canvas_frame(api, "cp_full.rgba")
    u0 = t.undo_count()
    t.js(f"F({ci},'curveIntensity_m').typed(0); return true"); t.idle(True)
    off = canvas_frame(api, "cp_off.rgba")
    v0 = par().get("curve-intensity-master")
    x, y = centre("curveIntensityReset_m"); t.click(x, y); t.idle(True)
    back = canvas_frame(api, "cp_back.rgba")
    check("curve intensity: Y at 0 switches the curve off on the monitor, its reset icon brings it back (two undo steps)",
          v0 == 0 and par().get("curve-intensity-master") == 100 and G.mean_diff(plain, full) > 2
          and G.max_diff(off, plain) <= 1 and G.max_diff(back, full) <= 1 and t.undo_count() == u0 + 2,
          {"stored": v0, "curve": G.mean_diff(plain, full), "off": G.max_diff(off, plain), "back": G.max_diff(back, full)})
    G.set_grade(api, "c1", serial1(), "panel soft clip"); t.idle()
    t.click(*t.pt(f"{NE}.nodeScreenCenter('n1')")); t.idle()
    r = centre("softClip_clip-high")
    u0 = t.undo_count()
    xd("mousemove", int(r[0] + 12), int(r[1] - 4)); settle()
    xd("click", "--repeat", 20, "--delay", 30, 5); t.idle(True)
    p1, u1 = dict(par()), t.undo_count()
    f1 = canvas_frame(api, "cp_high.rgba")
    top = [int(f1[..., c].max()) for c in range(3)]
    want = 255 * (1 + (p1.get("clip-high-r", 50) - 50) / 100)
    check("Soft Clip High: 20 wheel notches down, ganged R G B, the picture's brightest level follows (one undo step)",
          abs(p1.get("clip-high-r", 50) - 30) < 0.01 and p1.get("clip-high-g") == p1.get("clip-high-b") == p1["clip-high-r"]
          and all(abs(v - want) <= 2 for v in top) and u1 == u0 + 1, {"params": p1, "top": top, "want": want, "undo": [u0, u1]})
    x, y = centre("softClipChan_g"); t.click(x, y); settle()
    t.js(f"F({ci},'softClip_clip-low').typed(80); return true"); t.idle()
    p2 = dict(par()); gang = t.js(f"return {ci}.softClipGang")
    x, y = centre("softClipGang"); t.click(x, y); settle()
    gang2 = t.js(f"return {ci}.softClipGang")
    check("Soft Clip: a channel button ungangs (G alone changes), the chain gangs again",
          gang is False and p2.get("clip-low-g") == 80 and p2.get("clip-low-r", 50) == 50 and p2.get("clip-low-b", 50) == 50
          and gang2 is True, {"params": p2})
    lit = lambda: t.js(f"return ['r','g','b'].map(function(c){{return F({ci},'softClipChan_'+c).lit}})")  # noqa: E731
    on1 = lit(); t.click(x, y); settle(); off1 = lit()
    t.js(f"F({ci},'softClip_clip-high').typed(40); return true"); t.idle()
    p2b = dict(par()); t.click(x, y); settle(); on2 = lit()
    check("Soft Clip: the chain is a switch - off = only R lit and only R changes, on = all three lit",
          on1 == on2 == [True] * 3 and off1 == [True, False, False] and p2b.get("clip-high-r") == 40
          and p2b.get("clip-high-g") == p2.get("clip-high-g") and p2b.get("clip-high-b") == p2.get("clip-high-b"),
          {"on": on1, "off": off1, "on2": on2, "params": p2b})
    if SHOT:
        api.screenshot(SHOT.replace(".png", "_curvepanel.png"))
    x, y = centre("softClipReset"); t.click(x, y); t.idle(True)
    p3 = par()
    f3 = canvas_frame(api, "cp_reset.rgba")
    check("Soft Clip reset: every value at its default, the picture is the plain one",
          all(v == (0 if "-soft-" in k else 50) for k, v in p3.items() if k.startswith("clip-")) and G.max_diff(f3, plain) <= 1,
          {"params": p3, "d": G.max_diff(f3, plain)})
    G.set_grade(api, "c1", serial1(), "restore"); t.idle()


def check_point_pickers(api, t, NE):
    """Lift's black point and Gain's white point picker: a real click makes that point black / white."""
    ni, po = f"{CL}.nodeInspector", f"{CL}.pointOverlay"
    # n1 makes a flat, slightly tinted picture (a strong tint needs a gain that turns one 8-bit step into many); the pickers work in n2 (its INPUT is n1's output)
    g = {"id": "grade", "type": "grade", "enabled": True,
         "nodes": [cnode("n1", {"contrast": 0.4, "pivot": 0.45, "saturation": 0.12, "offset-r": 0.02, "lum-mix": 0}, 0, 0),
                   cnode("n2", {"temperature": 0.2}, 200, 0)],
         "links": [{"from": "src", "to": "n1", "port": 0}, {"from": "n1", "to": "n2", "port": 0},
                   {"from": "n2", "to": "out", "port": 0}]}
    G.set_grade(api, "c1", g, "point pickers"); t.idle()
    fit_view(api, t, NE)
    t.click(*t.pt(f"{NE}.nodeScreenCenter('n2')")); t.idle()
    par = lambda: t.grade("c1")["nodes"][1].get("params", {})  # noqa: E731
    btn = lambda k: t.js(f"var b=F({ni},'{k}PointPicker'); var p=b.mapToGlobal(b.width/2,b.height/2); return [p.x,p.y]")  # noqa: E731

    def at(img, fx, fy):
        h, w = img.shape[:2]
        x, y = int(fx * w), int(fy * h)
        return [float(v) for v in img[y - 1:y + 2, x - 1:x + 2, :3].reshape(-1, 3).mean(0)]

    before = canvas_frame(api, "pp_0.rgba")
    lum = lambda f: 0.2126 * f[0] + 0.7152 * f[1] + 0.0722 * f[2]  # noqa: E731
    bars = sorted((0.08, 0.25, 0.42, 0.58, 0.75, 0.92), key=lambda f: lum(at(before, f, 0.8)))
    dark, bright = bars[0], bars[-1]
    x, y = btn("lift"); t.click(x, y); settle()
    on = (t.js(f"return {ni}.pointTool"), api.eval(f"{po}.visible"))
    xd("key", "Escape"); settle()
    esc = (t.js(f"return {ni}.pointTool"), api.eval(f"{po}.visible"))
    check("black point picker: the Lift button turns it on, Esc off, nothing stored",
          on == ("black", True) and esc == ("", False) and "lift-master" not in par(), {"on": on, "esc": esc})
    res = {}
    for kind, tool, f in (("lift", "black", dark), ("gain", "white", bright)):
        u0 = t.undo_count()
        x, y = btn(kind); t.click(x, y); settle()
        q = t.js(f"var o={po}; var p=o.mapToGlobal(o.width*{f},o.height*0.8); return [p.x,p.y]")
        t.click(q[0], q[1]); t.idle(True)
        res[tool] = {"px": at(canvas_frame(api, f"pp_{tool}.rgba"), f, 0.8), "was": at(before, f, 0.8),
                     "undo": t.undo_count() - u0, "tool": t.js(f"return {ni}.pointTool"),
                     "params": {k: v for k, v in par().items() if k.startswith(kind)}}
    check("black point: the clicked tinted grey becomes black in R, G and B, one undo step, the tool ends",
          max(res["black"]["px"]) <= 4 and min(res["black"]["was"]) > 20 and res["black"]["undo"] == 1 and res["black"]["tool"] == "",
          res["black"])
    check("white point: the clicked point becomes white in R, G and B, one undo step",
          min(res["white"]["px"]) >= 250 and min(res["white"]["was"]) < 240 and res["white"]["undo"] == 1, res["white"])
    if SHOT:
        api.screenshot(SHOT.replace(".png", "_points.png"))
    G.set_grade(api, "c1", serial1(), "restore"); t.idle()
    t.click(*t.pt(f"{NE}.nodeScreenCenter('n1')")); t.idle()


def check_rgb_mixer(api, t, NE):
    """RGB Mixer palette: sliders, Auto Normalize, swap, Monochrome, Preserve Luminance, reset, on the picture too."""
    ci, bar = f"{CL}.curvesInspector", f"{CL}.paletteBar"
    par = lambda: t.grade("c1")["nodes"][0].get("params", {})  # noqa: E731

    def press(name, root=ci):
        r = t.rect(name, root)
        t.click(r[0] + r[2] / 2, r[1] + r[3] / 2); t.idle()

    def up(name, d):
        b = t.rect(name, ci)
        x, y = b[0] + b[2] / 2, b[1] + b[3] / 2
        t.drag(x, y, x, y - d, steps=5); t.idle()
    G.set_grade(api, "c1", serial1(), "mixer"); t.idle()
    t.click(*t.pt(f"{NE}.nodeScreenCenter('n1')")); t.idle(True)
    f0 = canvas_frame(api, "mix_0.rgba")[..., :3].astype(int)
    press("paletteTab_mixer", bar)
    check("the palette opens", t.js(f"return F({ci},'rgbMixerPanel').visible") is True
          and t.js(f"return F({ci},'paletteTitle').text") == "RGB Mixer", {})
    fits = t.js(f"var p=F({ci},'rgbMixerPanel'), s=F({ci},'mixSwap_rb'), q=s.mapToItem(p,0,0), m=F({ci},'mix_b_b'), r=m.mapToItem(p,0,0);"
                "return [p.width, p.height, q.x+s.width, q.y+s.height, r.x+m.width, F(p,'mixBar_r_r').height]")
    check("everything fits into the panel", fits[2] <= fits[0] and fits[3] <= fits[1] and fits[4] <= fits[0] and fits[5] >= 30, {"sizes": fits})
    u0 = t.undo_count()
    up("mixBar_r_g", 15)
    p = par()
    check("a slider up: only its own value, one undo step", set(p) == {"mix-r-g"} and p["mix-r-g"] > 0.1 and t.undo_count() == u0 + 1, {"params": p})
    press("mixNormalize_g")
    up("mixBar_g_g", -12)
    p = par()
    check("Auto Normalize: the sum of the group stays", p["mix-g-g"] < 0.95 and abs(p["mix-g-r"] + p["mix-g-g"] + p["mix-g-b"] - 1) < 1e-6
          and t.undo_count() == u0 + 2, {"params": p})
    if SHOT:
        api.screenshot(SHOT.replace(".png", "_mixer.png"))
    dot = t.js(f"return F({bar},'paletteDot_mixer').visible")
    press("resetMixerButton")
    check("reset; the dot of the palette", par() == {} and dot is True and t.js(f"return F({bar},'paletteDot_mixer').visible") is False, {"params": par(), "dot": dot})
    press("mixLum"); press("mixSwap_rb"); t.idle(True)
    f1 = canvas_frame(api, "mix_1.rgba")[..., :3].astype(int)
    off = float(abs(f1 - f0[..., ::-1]).mean())
    check("swap red and blue, without Preserve Luminance", off < 1.5 and abs(f1 - f0).mean() > 5, {"mean difference": off, "params": par()})
    press("mixMono"); t.idle(True)
    f2 = canvas_frame(api, "mix_2.rgba")[..., :3].astype(int)
    grey = float((f2.max(-1) - f2.min(-1)).mean())
    shut = t.js(f"return [F({ci},'mix_r_g').parent.enabled, F({ci},'mix_g_g').parent.enabled, F({ci},'mix_g_g').field.text]")
    check("Monochrome: grey, one slider in each group at Rec.709's weights", grey < 1 and shut == [False, True, "0.72"], {"grey": grey, "fields": shut})
    api.eval(f"{CL}.timelinePanel.undo()"); t.idle()
    check("Monochrome undone: the mixer is as it was", "mix-mono" not in par() and par().get("mix-r-b") == 1, {"params": par()})
    G.set_grade(api, "c1", serial1(), "mixer off"); t.idle()
    press("paletteTab_curves", bar)


def check_primaries_pages(api, t, NE):
    """Color Wheels / Color Bars / Log Wheels: the wheels keep their places, the bars, white balance, auto balance,
    the colour under the pointer, reset all, and the height the bottom row starts with."""
    ni, po = f"{CL}.nodeInspector", f"{CL}.pointOverlay"
    par = lambda i=0: t.grade("c1")["nodes"][i].get("params", {})  # noqa: E731

    def press(name, root=ni):
        r = t.rect(name, root)
        t.click(r[0] + r[2] / 2, r[1] + r[3] / 2); t.idle()

    G.set_grade(api, "c1", serial1({"curve-points": "m:0,0;0.5,0.6;1,1"}), "pages"); t.idle()
    t.click(*t.pt(f"{NE}.nodeScreenCenter('n1')")); t.idle()
    h = api.eval(f"[{ni}.height, {ni}.naturalHeight]")
    check("the bottom row starts as high as its content needs", abs(h[0] - h[1]) <= 2, {"h": h})
    places, titles = {}, {}
    for page, first in (("wheels", ("lift", "gamma", "gain", "offset")), ("bars", ("lift", "gamma", "gain", "offset")),
                        ("logWheels", ("log-shadow", "log-midtone", "log-highlight", "offset"))):
        press("paletteTab_" + page)
        titles[page] = t.js(f"return F({ni},'paletteTitle').text")
        kind = "Bars" if page == "bars" else "Wheel"
        places[page] = [t.js(f"var i=F({ni},'{k}{kind}'); var p=i.mapToGlobal(i.width/2,i.height/2); return i.visible ? [Math.round(p.x),Math.round(p.y)] : null") for k in first]
        if page == "wheels":
            size = t.js(f"return F({ni},'liftWheel').height")
    check("three pages, the wheels / bars stay in their places", titles == {"wheels": "Primaries - Color Wheels", "bars": "Primaries - Color Bars",
          "logWheels": "Primaries - Log Wheels"} and places["wheels"] == places["bars"] == places["logWheels"] and None not in places["wheels"] and size <= 100,
          {"places": places, "size": size})

    # --- bars
    press("paletteTab_bars")
    u0 = t.undo_count()
    b = t.rect("gainBar_r", ni)
    x, y = b[0] + b[2] / 2, b[1] + b[3] / 2
    t.drag(x, y, x, y - 20, steps=5); t.idle()
    v = par().get("gain-r", 0)
    b = t.rect("offsetBar_g", ni)
    t.click(b[0] + b[2] / 2, b[1] + 7); t.idle()
    check("Color Bars: a bar up raises its number, the arrow of Offset is one point, one undo step each",
          v > 1.2 and "gain-g" not in par() and abs(par().get("offset-g", 0) - 0.02) < 1e-6 and t.undo_count() == u0 + 2, {"params": par()})
    # the numbers: the jog wheel (master) is in all four, Y is the brightness only
    api.eval(f"{CL}.timelinePanel.undo()"); api.eval(f"{CL}.timelinePanel.undo()"); t.idle()
    num = lambda n: t.js(f"return F({ni},{json.dumps(n)}).field.text")  # noqa: E731
    typed = lambda n, v: (t.js(f"F({ni},{json.dumps(n)}).typed({v}); return true"), t.idle())  # noqa: E731
    j = t.rect("liftJog", ni)
    t.drag(j[0] + j[2] / 2, j[1] + j[3] / 2, j[0] + j[2] / 2 + 30, j[1] + j[3] / 2, steps=5); t.idle()
    row, p = [num("lift_" + c) for c in "yrgb"], par()
    typed("lift_r", 0.3)
    q = par()
    check("the jog wheel moves Y R G B together; a typed R is the number shown, its own part is stored",
          len(set(row)) == 1 and float(row[0]) > 0.05 and [k for k in p if k.startswith("lift")] == ["lift-master"]
          and num("lift_r") == "0.30" and abs(q["lift-r"] + q["lift-master"] - 0.3) < 1e-6, {"row": row, "params": q})
    press("liftReset")
    G.set_grade(api, "c1", serial1(), "no curve"); t.idle(True)
    f0 = canvas_frame(api, "y_0.rgba").astype(int)
    typed("gain_y", 1.2); t.idle(True)
    d = (canvas_frame(api, "y_1.rgba").astype(int) - f0)[..., :3]
    mid = (f0[..., :3].min(-1) > 30) & (f0[..., :3].max(-1) < 180)
    spread = int((d.max(-1) - d.min(-1))[mid].max()) if mid.any() else -1
    check("Gain Y: brighter, the colour differences stay (gain-y)", par().get("gain-y") == 1.2 and "gain-master" not in par()
          and d[mid].mean() > 3 and spread <= 3, {"params": par(), "mean": float(d[mid].mean()), "spread": spread})
    if SHOT:
        api.screenshot(SHOT.replace(".png", "_bars.png"))
    G.set_grade(api, "c1", serial1({"curve-points": "m:0,0;0.5,0.6;1,1", "gain-y": 1.2}), "pages again"); t.idle()
    press("resetNodeButton")
    check("reset all: the Primaries are neutral, the curve stays", par() == {"curve-points": "m:0,0;0.5,0.6;1,1"}, {"params": par()})
    press("paletteTab_wheels")

    # --- a wheel drag is relative to the dot (Shift: jumps)
    w = t.js(f"var w=F({ni},'gammaWheel'); var p=w.mapToGlobal(w.width/2,w.height/2); return [p.x,p.y,w.radius]")
    t.drag(w[0] + w[2] * 0.5, w[1] + w[2] * 0.5, w[0] + w[2] * 0.5 + 8, w[1] + w[2] * 0.5, steps=4); t.idle()
    uv = t.js(f"var w=F({ni},'gammaWheel'); return [w.u*w.radius, w.v*w.radius]")
    check("a wheel drag moves the dot by as much as the pointer", abs(uv[0] - 8) < 1.5 and abs(uv[1]) < 1.5, {"uv": uv})

    # --- pickers on n2, whose input is a flat, tinted picture
    g = {"id": "grade", "type": "grade", "enabled": True,
         "nodes": [cnode("n1", {"contrast": 0.4, "pivot": 0.45, "saturation": 0.1, "offset-r": 0.05, "offset-b": -0.03, "lum-mix": 0}, 0, 0),
                   cnode("n2", {}, 200, 0)],
         "links": [{"from": "src", "to": "n1", "port": 0}, {"from": "n1", "to": "n2", "port": 0}, {"from": "n2", "to": "out", "port": 0}]}
    G.set_grade(api, "c1", g, "balance"); t.idle()
    fit_view(api, t, NE)
    t.click(*t.pt(f"{NE}.nodeScreenCenter('n2')")); t.idle()

    def at(img, fx, fy):
        ih, iw = img.shape[:2]
        px, py = int(fx * iw), int(fy * ih)
        return [float(c) for c in img[py - 1:py + 2, px - 1:px + 2, :3].reshape(-1, 3).mean(0)]
    before = canvas_frame(api, "bal_0.rgba")
    press("whiteBalancePicker")
    q = t.js(f"var o={po}; var p=o.mapToGlobal(o.width*0.42,o.height*0.8); return [p.x,p.y]")
    xd("mousemove", int(q[0]) - 3, int(q[1])); xd("mousemove", int(q[0]), int(q[1])); settle()
    R.wait_until(lambda: api.eval(f"{po}.readout !== null") is True, 10, "colour under the pointer")
    seen, real = api.eval(f"{po}.readout"), at(before, 0.42, 0.8)
    check("the tool shows the colour under it (R G B)", all(abs(a - c) <= 3 for a, c in zip(seen, real)), {"shown": seen, "picture": real})
    if SHOT:
        api.screenshot(SHOT.replace(".png", "_balance.png"))
    u0 = t.undo_count()
    t.click(q[0], q[1]); t.idle(True)
    px = at(canvas_frame(api, "bal_1.rgba"), 0.42, 0.8)
    check("white balance: the clicked colour is neutral, through Temp and Tint, one undo step",
          max(real) - min(real) > 8 and max(px) - min(px) <= 2.5 and set(par(1)) == {"temperature", "tint"} and t.undo_count() == u0 + 1
          and t.js(f"return {ni}.pointTool") == "", {"was": real, "is": px, "params": par(1)})
    press("resetNodeButton")
    u0 = t.undo_count()
    press("autoBalanceButton")
    R.wait_until(lambda: api.eval(f"{ni}.pointTool") == "", 10, "auto balance")
    t.idle(True)
    a = canvas_frame(api, "bal_2.rgba")[..., :3].astype(float)
    lum = a @ [0.2126, 0.7152, 0.0722]
    lum0 = before[..., :3].astype(float) @ [0.2126, 0.7152, 0.0722]
    ends = lambda z: (lambda o, n: [float(o[:n].mean()), float(o[-n:].mean())])(np.sort(z.ravel()), max(1, z.size // 200))  # noqa: E731
    span = [ends(lum0), ends(lum)]                 # the mean of the darkest and of the brightest half per cent
    check("auto balance: the darkest is black, the brightest white, one undo step",
          span[1][0] < 8 and span[1][1] > 247 and span[0][1] - span[0][0] < 140 and t.undo_count() == u0 + 1, {"was": span[0], "is": span[1], "params": par(1)})
    G.set_grade(api, "c1", serial1(), "restore"); t.idle()
    t.click(*t.pt(f"{NE}.nodeScreenCenter('n1')")); t.idle()


def check_live_monitor(api, t, NE):
    """Tasks A/B: while a colour control is dragged on a PAUSED monitor, the monitor frame follows the drag
    (before release), the node thumbnails stay fixed until release, and the end value is on the monitor."""
    fr = 12
    G.set_grade(api, "c1", serial1(), "live monitor"); t.idle()
    t.click(*t.pt(f"{NE}.nodeScreenCenter('n1')")); t.idle()
    base = G.grab(api, fr, "lm_base.rgba")
    t.wait(f"({E}.gradeNodeThumbsInfo('c1').rev || 0) > 0", 20, "thumbnails")
    settle(True)
    sr = t.rect("slider_contrast", f"{CL}.nodeInspector")
    sy = sr[1] + 10
    bx = sr[0] + sr[2] - 30
    ni = f"{CL}.nodeInspector"
    rc0 = api.eval(f"{ni}.refresher.refreshCount"); th0 = api.eval(f"{NE}.thumbRev"); u0 = t.undo_count()
    at0 = (api.eval(f"{E}.gradeNodeThumbsInfo('c1')") or {}).get("rev", 0)
    trace = []        # atlas revision, gesture count, seeks so far after every step: says WHEN one was rendered

    def step(what):
        trace.append([what, *api.eval(f"[({E}.gradeNodeThumbsInfo('c1')||{{}}).rev||0, {CL}.gradeOps.gestureCount, {ni}.refresher.refreshCount]")])
    xd("mousemove", int(bx), int(sy)); settle(); step("hover")
    xd("mousedown", 1); settle(); step("press")
    for i in range(1, 9):
        xd("mousemove", int(bx + 4 * i), int(sy)); settle(); step(i)
    settle(True); step("rest")
    g1 = canvas_frame(api, "lm_g1.rgba")
    for i in range(1, 7):
        xd("mousemove", int(bx + 32 + 4 * i), int(sy)); settle(); step(i)
    settle(True); step("rest")
    g2 = canvas_frame(api, "lm_g2.rgba"); step("grabbed")
    rc1 = api.eval(f"{ni}.refresher.refreshCount"); th1 = api.eval(f"{NE}.thumbRev"); dragging = api.eval(f"{ni}.gesturing")
    at1 = (api.eval(f"{E}.gradeNodeThumbsInfo('c1')") or {}).get("rev", 0)
    u1 = t.undo_count()
    xd("mouseup", 1); t.idle(True)
    check("drag still held when sampled, nothing stored yet", dragging is True and u1 == u0, {"gesturing": dragging, "undo": [u0, u1]})
    check("monitor refreshes DURING the drag (paused): frame differs from the start frame, and keeps following",
          g1 is not None and g2 is not None and G.mean_diff(g1, base) > 1.0 and G.mean_diff(g2, g1) > 0.2 and rc1 > rc0 + 1,
          {"d1": None if g1 is None else G.mean_diff(g1, base), "d2": None if g2 is None else G.mean_diff(g2, g1), "refreshes": [rc0, rc1]})
    check("node thumbnails stay fixed during the drag", th1 == th0, {"rev": [th0, th1]})
    check("engine renders no node thumbnail atlas during the drag (none read back for live frames)",
          at1 == at0, {"atlasRev": [at0, at1], "trace": trace if at1 != at0 else ""})
    R.wait_until(lambda: api.eval(f"{NE}.thumbRev") > th0, 10, "thumbnail update after release")
    final = canvas_frame(api, "lm_final.rgba")
    ref = G.grab(api, fr, "lm_ref.rgba")
    check("after release the monitor shows the exact end value, node thumbnails updated",
          final is not None and G.mean_diff(final, ref) < 0.5 and api.eval(f"{NE}.thumbRev") > th0,
          {"d": None if final is None else G.mean_diff(final, ref)})
    G.set_grade(api, "c1", serial1(), "restore"); t.idle()
    t.click(*t.pt(f"{NE}.nodeScreenCenter('n1')")); t.idle()


def check_node_drag(api, t, NE):
    """Real mouse drag that starts ON the thumbnail of a node (pointer mode): the node moves, the thumbnail
    stays a fixed picture inside its box (it never pans / moves relative to the box)."""
    G.set_grade(api, "c1", {**serial1(), "nodes": [cnode("n1", {"saturation": 1.2}, 0, 0)]}, "drag base"); t.idle()
    fit_view(api, t, NE)
    api.exec(f"var v={NE}; v.setZoomAt(v.width / 2, v.height / 2, 0.7); return true;"); settle()   # room around the node: one pushed past the edge moves Output (checked below)
    t.wait(f"({E}.gradeNodeThumbsInfo('c1').rev || 0) > 0", 20, "thumbnails")
    settle(True)
    hb = t.rect("pointerModeButton", NE); t.click(hb[0] + hb[2] / 2, hb[1] + hb[3] / 2)
    cvr = t.rect("nodeCanvas", NE)
    sp0 = t.pt(f"{NE}.portScreen('src', true, 0)"); op0 = t.pt(f"{NE}.portScreen('out', false, 0)")
    check("Source / Output pinned: left / right edge of the view, vertically centred",
          sp0[0] - cvr[0] < 80 and cvr[0] + cvr[2] - op0[0] < 80 and abs(sp0[1] - (cvr[1] + cvr[3] / 2)) < 3 and abs(op0[1] - (cvr[1] + cvr[3] / 2)) < 3,
          {"src": sp0, "out": op0, "view": cvr})
    th = t.js(f"var i=F({NE},'nodeThumb_n1'); var p=i.mapToGlobal(i.width/2,i.height/2); return [p.x,p.y,i.x,i.y,i.width,i.height,i.visible]")
    g0 = next(n for n in t.grade("c1")["nodes"] if n["id"] == "n1"); u0 = t.undo_count(); z = api.eval(f"{NE}.zoom")
    seen = {}

    def during():
        seen["img"] = t.js(f"var i=F({NE},'nodeThumb_n1'); return [i.x,i.y,i.width,i.height]")
        seen["box"] = api.eval(f"{NE}.lay.nodes['n1'].x")
    t.drag(th[0], th[1], th[0] + 50, th[1] + 40, before_release=during)
    t.idle()
    g1 = next(n for n in t.grade("c1")["nodes"] if n["id"] == "n1")
    th1 = t.js(f"var i=F({NE},'nodeThumb_n1'); return [i.x,i.y,i.width,i.height]")
    check("thumbnail drag moves the node (one undo step); the picture stays fixed inside its box",
          abs(g1["x"] - g0["x"] - 50 / z) < 3 and abs(g1["y"] - g0["y"] - 40 / z) < 3 and t.undo_count() == u0 + 1
          and th[6] is True and seen["img"] == th1 and th1 == th[2:6] and abs(seen["box"] - g0["x"] - 50 / z) < 3,
          {"before": g0, "after": g1, "thumb": [th[2:6], seen.get("img"), th1], "zoom": z})
    sp1 = t.pt(f"{NE}.portScreen('src', true, 0)"); op1 = t.pt(f"{NE}.portScreen('out', false, 0)")
    check("dragging the only node does not move Source / Output (screen-fixed)", sp1 == sp0 and op1 == op0, {"src": [sp0, sp1], "out": [op0, op1]})
    t.drag(cvr[0] + cvr[2] * 0.5, cvr[1] + 8, cvr[0] + cvr[2] * 0.5 + 60, cvr[1] + 38)       # pan on empty canvas
    sp2 = t.pt(f"{NE}.portScreen('src', true, 0)"); op2 = t.pt(f"{NE}.portScreen('out', false, 0)")
    check("panning keeps Source / Output pinned to the view", sp2 == sp0 and op2 == op0, {"src": [sp0, sp2], "out": [op0, op2]})
    zb = api.eval(f"{NE}.zoom"); api.exec(f"{NE}.setZoomAt(100, 100, {NE}.zoom * 0.7); return true;"); settle()
    sp4 = t.pt(f"{NE}.portScreen('src', true, 0)"); op4 = t.pt(f"{NE}.portScreen('out', false, 0)")
    check("zooming the view keeps Source / Output at the view edges, centred", abs(sp4[0] - cvr[0]) < 90 and abs(cvr[0] + cvr[2] - op4[0]) < 90 and sp4[1] == sp0[1], {"src": [sp0, sp4], "out": [op0, op4]})
    fit_view(api, t, NE)
    # a node pushed beyond the right edge: Output moves outward (never overlaps), Source stays
    spf = t.pt(f"{NE}.portScreen('src', true, 0)"); opf = t.pt(f"{NE}.portScreen('out', false, 0)")      # at this zoom
    api.exec(f"{CL}.gradeOps.moveNodeTo('n1', {NE}.toWorld({cvr[2]} + 150, 100).x, 40); return true;"); t.idle()
    op3 = t.pt(f"{NE}.portScreen('out', false, 0)"); nb = t.pt(f"{NE}.nodeScreenCenter('n1')"); sp3 = t.pt(f"{NE}.portScreen('src', true, 0)")
    check("a node beyond the view edge pushes Output outward, Source stays", op3[0] > nb[0] and op3[0] > opf[0] and sp3 == spf, {"out": [opf, op3], "node": nb, "src": [spf, sp3]})
    fit_view(api, t, NE)
    api.exec(f"{P}.undo(); return true;"); t.idle()
    # an OLD grade: no links, no stored x/y (auto layout): click a node, then drag it freely - the first drag
    # materialises every position from the shown layout (nothing jumps), only the dragged node moves
    old = {"id": "grade", "type": "grade", "enabled": True,
           "nodes": [{"id": "n1", "type": "corrector", "enabled": True, "label": "", "params": {"saturation": 1.1}},
                     {"id": "n2", "type": "corrector", "enabled": True, "label": "", "params": {}},
                     {"id": "n3", "type": "corrector", "enabled": True, "label": "", "params": {}}]}
    G.set_grade(api, "c1", old, "old grade"); t.idle()
    fit_view(api, t, NE)
    shown = api.eval(f"(function(){{var o={{}}; ['n1','n2','n3'].forEach(function(i){{o[i]=[{NE}.lay.nodes[i].x,{NE}.lay.nodes[i].y]}}); return o}})()")
    n2c = t.pt(f"{NE}.nodeScreenCenter('n2')")
    t.click(n2c[0], n2c[1] + 22); t.idle()
    check("old grade: a click selects the node (orange frame state)", api.eval(f"{NE}.selectedNodeId") == "n2", {})
    u0 = t.undo_count(); z = api.eval(f"{NE}.zoom"); seen = {}
    pan0 = api.eval(f"[{NE}.panX, {NE}.panY]")
    def during2():
        seen["lay2"] = api.eval(f"[{NE}.lay.nodes['n2'].x, {NE}.lay.nodes['n2'].y]")
        seen["lay1"] = api.eval(f"[{NE}.lay.nodes['n1'].x, {NE}.lay.nodes['n1'].y]")
        seen["link"] = api.eval(f"{NE}.lay.links.filter(function(l){{return l.to==='n2'}}).map(function(l){{return [l.x2,l.y2]}})[0]")
    t.drag(n2c[0], n2c[1] + 22, n2c[0] + 70, n2c[1] + 90, before_release=during2)
    t.idle()
    g = t.grade("c1"); pos = {n["id"]: (n.get("x"), n.get("y")) for n in g["nodes"]}
    ok = (all(abs(pos[i][0] - shown[i][0]) < 1.5 and abs(pos[i][1] - shown[i][1]) < 1.5 for i in ("n1", "n3"))
          and abs(pos["n2"][0] - shown["n2"][0] - 70 / z) < 3 and abs(pos["n2"][1] - shown["n2"][1] - 68 / z) < 3)
    check("old grade: dragging a node moves ONLY that node (free x/y stored, others where they were, view not panned, one undo step)",
          ok and t.undo_count() == u0 + 1 and api.eval(f"[{NE}.panX, {NE}.panY]") == pan0
          and abs(seen["lay2"][0] - shown["n2"][0] - 70 / z) < 3 and abs(seen["lay1"][0] - shown["n1"][0]) < 1.5,
          {"pos": pos, "shown": shown, "seen": seen, "zoom": z, "undo": [u0, t.undo_count()]})
    check("links follow the dragged node live (its input end moved with it)", seen["link"] is not None and abs(seen["link"][0] - (shown["n2"][0] - 52 + 70 / z)) < 8, {"link": seen["link"]})
    # a second drag of the same node, from its new place
    n2c = t.pt(f"{NE}.nodeScreenCenter('n2')")
    t.drag(n2c[0], n2c[1] + 22, n2c[0] - 40, n2c[1] + 22 - 60)
    p2 = {n["id"]: (n.get("x"), n.get("y")) for n in t.grade("c1")["nodes"]}
    check("second drag moves it again from its stored place", abs(p2["n2"][0] - pos["n2"][0] + 40 / z) < 3 and abs(p2["n2"][1] - pos["n2"][1] + 60 / z) < 3, {"p2": p2, "pos": pos})
    # the node body (bar area) and the number label drag too
    G.set_grade(api, "c1", serial1(), "restore"); t.idle()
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
    settle()
    ne2 = t.rect("nodeEditor")
    saved = api.eval('Backend.getSetting("colour/nodeEditorWidth", 0)')
    check("splitter drag resizes the node editor and the width is remembered (Backend setting)",
          ne2[2] > w0 + 60 and abs(saved - ne2[2]) < 4, {"before": w0, "after": ne2[2], "saved": saved})
    # bottom row splitter between Primaries and Curves
    pri = t.rect("nodeInspector"); cur = t.rect("curvesInspector")
    hx = cur[0] - 2; hy = cur[1] + cur[3] / 2
    t.drag(hx, hy, hx + 60, hy, steps=8)
    settle()
    sp = api.eval('Backend.getSetting("colour/primariesWidth", 0)')
    pri2 = t.rect("nodeInspector")
    check("bottom splitter: Primaries width changes and is remembered", pri2[2] > pri[2] + 30 and abs(sp - pri2[2]) < 4,
          {"before": pri[2], "after": pri2[2], "saved": sp})


def strip_cells(t):
    """Centres of the thumbnails in the strip (order: c1 c4 c2 c3)."""
    return t.js(f"var o=FA({CL}.thumbnailStrip.list.contentItem, 'thumbImage', []);"
                 " return o.map(function(i){var p=i.mapToGlobal(i.width/2,i.height/2);return [p.x,p.y]})")


def enter_colour(api, t):
    if api.eval(f"{WS}.layoutMode") == "colour":
        return
    api.exec('root.currentWorkspace = "Colour"; return true;')
    t.wait(f'{WS}.layoutMode === "colour" && {CL}.visible', 10, "colour layout")
    t.wait(f"{CL}.clipList.count === 4", 10, "clip list")
    settle(True)


def begin_nodes(api, t):
    """Known start of the node parts: Colour tab, c1 selected with one plain corrector node, all in view."""
    enter_colour(api, t)
    api.exec(f"{P}.undoHistory.limit = 1000; return true;")      # more steps than the default 50 in one run
    t.click(*strip_cells(t)[0]); t.idle(True)
    G.set_grade(api, "c1", serial1(), "start of a part"); t.idle(True)
    NE = f"{CL}.nodeEditor"
    fit_view(api, t, NE)
    t.click(*t.pt(f"{NE}.nodeScreenCenter('n1')")); t.idle(True)
    return NE


# ---- parts: each runs alone ("test_app_colour_tab.py nodes") or after the others in one session (no argument)

def part_scopes(api, t, path):
    # ---------------------------------------------------------------- layout
    check("starts in Editing: timeline visible", api.eval(f"{P}.visible") is True
          and api.eval(f"{WS}.layoutMode") == "editing", {})
    api.exec('root.currentWorkspace = "Colour"; return true;')
    t.wait(f'{WS}.layoutMode === "colour" && {CL}.visible', 10, "colour layout")
    settle(True)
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



def part_strip(api, t, path):
    enter_colour(api, t)
    # thumbnails
    t.wait(f"{CL}.clipList.count === 4", 10, "clip list")
    order = api.eval(f"(function(){{var o=[];var m={CL}.clipList.model;for(var i=0;i<m.count;i++)o.push(m.get(i).clipId);return o}})()")
    check("strip order: time, then tracks top to bottom", order == ["c1", "c4", "c2", "c3"], {"order": order})
    # a click seeks to the clip's FIRST frame: a start between two ms (62.77104 s, a 23.976 fps cut)
    # must round up, or the monitor shows the previous clip's last frame
    sm = [api.eval(f"{CL}.clipList.startMs({v})") for v in (62.77104166666667, 4.0, 3.0000000001, 0)]
    check("clip click seeks to the clip's first frame (start ms rounded up, whole ms kept)",
          sm == [62772, 4000, 3000, 0], {"startMs": sm})
    # an incoming transition (the previous clip still overlaps the start, a dissolve): the click lands after it,
    # on the clip's first own frame, not on the mix that is still mostly the previous clip
    cm = f"{P}.clipsModel"
    row = api.eval(f"{P}.findClipRowById('c2')")
    api.eval(f"{cm}.setProperty({row}, 'startTime', 3.0)"); settle()
    fo = api.eval(f"(function(){{var L={CL}.clipList, o={{}}; for(var i=0;i<L.model.count;i++) o[L.model.get(i).clipId]=L.firstOwnFrameSec(i); return o}})()")
    api.eval(f"{cm}.setProperty({row}, 'startTime', 4.0)"); settle()
    check("clip click after an incoming transition lands on the transition's end (overlap c1 0-4 / c2 3-7 -> 4 s)",
          fo.get("c2") == 4.0 and fo.get("c1") == 0 and fo.get("c4") == 2.0, {"firstOwn": fo})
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
    # fx mark: clips with an effect besides the grade, as on the timeline
    fx_ids = (f"(function(){{var o=[];FA({CL}.thumbnailStrip,'fxMark',o);return o.filter(function(m){{return m.visible}})"
              ".map(function(m){return m.parent.parent.clipId}).sort()})()").replace("FA(", FIND + "FA(")
    check("no fx mark for a grade alone", api.eval(fx_ids) == [], {"marked": api.eval(fx_ids)})
    bright = {"id": "fx_b", "type": "brightness", "name": "brightness", "enabled": True, "params": {"brightness": 0.1}}
    old = {c: api.eval(f"{cm}.get({P}.findClipRowById('{c}')).effects") for c in ("c1", "c2")}
    for c in old:
        fxs = json.dumps(json.loads(old[c] or "[]") + [bright])
        api.exec(f"{cm}.setProperty({P}.findClipRowById('{c}'), 'effects', {json.dumps(fxs)}); return true;")
    t.wait(f"JSON.stringify({fx_ids}) === '[\"c1\",\"c2\"]'", 10, "fx marks on c1 and c2")
    check("fx mark on clips with an effect, beside the grade mark", True, {})
    if os.environ.get("RE_SCREENSHOT"):
        time.sleep(0.5)      # drawn
        subprocess.run(["import", "-window", "root", os.path.join(os.environ.get("GCS_TEST_RESULT_DIR", WORK), "fx_marks.png")], check=False)
    for c in old:
        api.exec(f"{cm}.setProperty({P}.findClipRowById('{c}'), 'effects', {json.dumps(old[c])}); return true;")
    t.wait(f"{fx_ids}.length === 0", 10, "fx marks gone")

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
    cells = strip_cells(t)
    t.click(*cells[2])           # c2
    t.idle()
    check("thumbnail click selects + seeks to the clip start", t.sel() == "c2" and abs(t.pos() - 4000) < 100,
          {"sel": t.sel(), "pos": t.pos()})
    t.click(*cells[1])           # c4 on V2, overlapping c1
    t.idle()
    settle(True)
    check("overlapping upper-track clip: selection sticks", t.sel() == "c4" and abs(t.pos() - 2000) < 100,
          {"sel": t.sel(), "pos": t.pos()})
    # selection follows a seek
    api.exec(f"{E}.seek(9000); return true;"); t.idle()
    check("seek onto another clip: selection follows", t.sel() == "c3", {"sel": t.sel()})
    api.exec(f"{E}.seek(500); return true;"); t.idle()
    check("seek to c1: selection follows", t.sel() == "c1", {"sel": t.sel()})
    # playback across a cut
    api.exec(f"{E}.seek(3500); return true;"); t.idle()
    check("seek within the selected clip (c1, c4 above it): selection stays", t.sel() == "c1", {"sel": t.sel()})
    api.exec(f"{E}.seek(9000); return true;"); t.idle()
    api.exec(f"{E}.seek(3500); return true;"); t.idle()
    check("seek from elsewhere into the overlap: topmost track wins", t.sel() == "c4", {"sel": t.sel()})
    api.exec(f"{E}.play(); return true;")
    time.sleep(1.4)
    api.exec(f"{E}.pause(); return true;"); settle()
    check("playback past the end of c4: selection follows to c2", t.sel() == "c2", {"sel": t.sel(), "pos": t.pos()})
    # selected clip kept in view
    vis = api.eval(f"(function(){{var l={CL}.thumbnailStrip.list; var i={CL}.clipList.indexOfClip({P}.selectedClipId);"
                   " var it=l.itemAtIndex(i); return !!it && it.x + it.width > l.contentX && it.x < l.contentX + l.width}())")
    check("selected clip in view in the strip", vis is True, {})

    # shortcuts: playback keys work, editing keys do not (S would split)
    api.exec(f"{E}.seek(1000); return true;"); t.idle()
    cnt = api.eval(f"{P}.clipsModel.count")
    p0 = t.pos()
    xd("key", "Right"); settle()
    check("Colour tab: arrow key steps a frame", t.pos() > p0, {"before": p0, "after": t.pos()})
    xd("key", "s"); settle()
    check("Colour tab: S (split) does nothing", api.eval(f"{P}.clipsModel.count") == cnt, {})
    xd("key", "Left"); settle()

    check_clipboard(api, t, cells)


def part_nodes(api, t, path):
    enter_colour(api, t)
    NE = f"{CL}.nodeEditor"
    cells = strip_cells(t)
    # ---------------------------------------------------------------- nodes
    t.click(*cells[0])                   # c1
    t.idle()
    check("c1 selected, no grade", t.sel() == "c1" and t.grade("c1") is None, {})
    fr = 12
    base_p = os.path.join(WORK, "base.rgba")
    R.grab(api, fr, base_p)
    base = G.read_rgba(base_p)
    add = t.rect("addSerialButton", f"{CL}.nodeEditor")
    u0 = t.undo_count()
    t.click(add[0] + add[2] / 2, add[1] + add[3] / 2)
    t.idle()
    g = t.grade("c1")
    check("Add Serial creates the grade with one corrector node (one undo step)",
          g and g["id"] == "grade" and len(g["nodes"]) == 1 and g["nodes"][0]["type"] == "corrector"
          and g["nodes"][0]["id"] == "n1" and t.undo_count() == u0 + 1, {"grade": g, "undo": [u0, t.undo_count()]})
    check("new node is selected", api.eval(f"{CL}.nodeEditor.selectedNodeId") == "n1", {})
    ids = [d["id"] for d in reversed(G.debug(api, "c1"))]
    check("engine chain has the grade with n1", ids == ["grade"] and G.gnode(api, "c1", "n1") is not None, {"ids": ids})

    # wheel drag (lift)
    wr = t.rect("liftWheel", f"{CL}.nodeInspector")
    cx, cy = wr[0] + wr[2] / 2, wr[1] + wr[3] / 2
    rad = t.js(f"return F({CL}.nodeInspector,'liftWheel').radius")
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
    sy = sr[1] + 10
    x0 = sr[0] + sr[2] - 30
    x1 = x0 + 50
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
    t.click(sr[0] + sr[2] - 30, sy, n=2)
    t.idle()
    p = t.grade("c1")["nodes"][0]["params"]
    check("double-click on a slider resets it", abs(p.get("contrast", 0) - 1.0) < 1e-6, {"params": p})
    # mouse wheel over the slider: moves it through the drag's path (live + one undo step per burst), Shift = finer
    api.exec(f"{CL}.nodeInspector.commitParams({{'contrast': 1.0}}, 'Reset'); return true;"); t.idle()
    sr = t.rect("slider_contrast", f"{CL}.nodeInspector")
    u0 = t.undo_count()
    xd("mousemove", int(sr[0] + sr[2] / 2), int(sr[1] + sr[3] - 8)); settle()
    xd("click", "--repeat", 5, "--delay", 40, 4); t.idle(True)
    c1 = t.grade("c1")["nodes"][0]["params"].get("contrast", 1.0)
    u1 = t.undo_count()
    xd("keydown", "shift"); xd("click", "--repeat", 5, "--delay", 40, 5); xd("keyup", "shift"); t.idle(True)
    c2 = t.grade("c1")["nodes"][0]["params"].get("contrast", 1.0)
    u2 = t.undo_count()
    check("wheel over a colour slider: up raises it, ONE undo step per burst; Shift + wheel down = a tenth of the step",
          c1 > 1.0 and u1 == u0 + 1 and 0 < (c1 - c2) < (c1 - 1.0) * 0.3 and u2 == u1 + 1,
          {"contrast": [1.0, c1, c2], "undo": [u0, u1, u2]})
    # typed number
    api.exec(f"{CL}.nodeInspector.commitParams({{'gain-r': 1.25}}, 'Set Gain R'); return true;"); t.idle()
    f = t.rect("gain_r", f"{CL}.nodeInspector")
    t.click(f[0] + f[2] / 2, f[1] + f[3] / 2)
    xd("key", "ctrl+a"); xd("type", "1.4"); xd("key", "Return"); t.idle()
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
    api.exec(f"{CL}.showMiddle('lut'); return true;"); t.idle()
    ir = t.rect("slider_intensity", f"{CL}.curvesInspector")
    s0 = G.stats(api); u0 = t.undo_count()
    t.drag(ir[0] + ir[2] * 0.95, ir[1] + ir[3] - 9, ir[0] + ir[2] * 0.4, ir[1] + ir[3] - 9)
    t.idle()
    inten = t.grade("c1")["nodes"][1]["params"].get("intensity")
    check("LUT intensity slider: value changed, one undo step, no rebuild",
          inten is not None and inten < 0.7 and t.undo_count() == u0 + 1 and G.stats(api)["fullRebuilds"] == s0["fullRebuilds"],
          {"intensity": inten})
    check("LUT file shown", t.js(f"return F({CL}.curvesInspector,'nodeLutText').text").endswith("warm.cube"), {})
    api.exec(f"{CL}.showMiddle('curves'); return true;"); t.idle()

    # ---- graph editor: old serial grade, pan/zoom, thumbnails ----
    check_graph_basics(api, t, cells, NE)

    # ---- node move (real drag): x/y saved on release, one undo step ----
    t.click(*cells[0]); t.idle()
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
    xd("key", "ctrl+d"); t.idle()
    g = t.grade("c1")
    act = (G.gnode(api, "c1", "n1") or {}).get("enabled")
    check("Ctrl+D: node disabled, live (no rebuild), one undo step",
          g["nodes"][0]["enabled"] is False and act is False and t.undo_count() == u0 + 1
          and G.stats(api)["fullRebuilds"] == s0["fullRebuilds"], {"active": act})
    op = t.js(f"var b=F({NE},'nodeBox_n1'); return b.opacity")
    check("disabled node is dimmed", op < 0.8, {"opacity": op})
    xd("key", "ctrl+d"); t.idle()
    check("Ctrl+D again enables it", t.grade("c1")["nodes"][0]["enabled"] is True, {})
    gs = t.rect("bypassButton", NE)
    t.click(gs[0] + gs[2] / 2, gs[1] + gs[3] / 2); t.idle()
    g = t.grade("c1")
    act = {d["id"]: d["active"] for d in G.debug(api, "c1")}
    check("Bypass all grades: grade disabled, live (no rebuild)",
          g["enabled"] is False and not any(act.values()) and G.stats(api)["fullRebuilds"] == s0["fullRebuilds"],
          {"active": act})
    t.click(gs[0] + gs[2] / 2, gs[1] + gs[3] / 2); t.idle()
    check("grade toggled back on", t.grade("c1")["enabled"] is True, {})


def part_graph(api, t, path):
    NE = begin_nodes(api, t)
    check_graph_edit(api, t, NE)
    check_node_drag(api, t, NE)
    check_flush_on_timeline_switch(api, t)
    check_app_menu(api, t)


def part_resolve(api, t, path):
    check_resolve_ui(api, t, begin_nodes(api, t))


def part_controls(api, t, path):
    NE = begin_nodes(api, t)
    check_live_monitor(api, t, NE)
    check_live_curve(api, t, NE)
    check_curve_panel(api, t, NE)


def part_primaries(api, t, path):
    NE = begin_nodes(api, t)
    check_primaries_pages(api, t, NE)
    check_rgb_mixer(api, t, NE)
    check_point_pickers(api, t, NE)
    check_new_primaries(api, t, NE)
    check_log_wheels(api, t, NE)


def part_qualifier(api, t, path):
    NE = begin_nodes(api, t)
    check_qualifier_window(api, t, NE)
    check_window_points(api, t, NE)
    check_key_ui(api, t, NE)
    check_picker_highlight(api, t, NE)
    check_qualifier_3d(api, t, NE)


def part_leave(api, t, path):
    NE = begin_nodes(api, t)
    # screenshot of a graded clip
    api.exec(f'{CL}.nodeInspector.commitParams({{"lift-r": 0.06, "lift-b": -0.04, "gain-r": 1.18, "gain-b": 0.9, "saturation": 1.25}}, "x"); return true;')
    t.idle(True)
    if SHOT:
        api.exec(f"{E}.seek(5000); return true;"); t.idle(True)
        api.exec(f"{CL}.scopePanel.viewA.kind = 'parade'; return true;")
        settle(True)
        api.screenshot(SHOT)
        api.exec(f"{CL}.scopePanel.viewA.kind = 'waveform'; return true;")
        api.exec(f"{E}.seek(1000); return true;"); t.idle()

    # reset grade: "No" keeps it, "Yes" removes it (confirmation dialog)
    mb = t.rect("moreButton", f"{CL}.nodeEditor")
    u0 = t.undo_count()
    t.click(mb[0] + mb[2] / 2, mb[1] + mb[3] / 2); settle()
    menu_click(api, t, f"{NE}.moreMenu", "Reset grade")
    t.wait(f"{CL}.nodeEditor.resetDialog.visible", 5, "reset dialog")
    api.exec(f"{CL}.nodeEditor.resetDialog.reject(); return true;"); settle()
    check("Reset grade: 'No' keeps the grade", t.grade("c1") is not None and t.undo_count() == u0, {})
    t.click(mb[0] + mb[2] / 2, mb[1] + mb[3] / 2); settle()
    menu_click(api, t, f"{NE}.moreMenu", "Reset grade")
    t.wait(f"{CL}.nodeEditor.resetDialog.visible", 5, "reset dialog")
    api.exec(f"{CL}.nodeEditor.resetDialog.accept(); return true;"); t.idle()
    check("Reset grade: 'Yes' removes the grade (one undo step)", t.grade("c1") is None and t.undo_count() == u0 + 1, {})
    ids = [d["id"] for d in G.debug(api, "c1")]
    check("engine chain empty after reset", ids == [], {"ids": ids})
    api.exec(f"{P}.undo(); return true;"); t.idle()
    check("undo of the reset brings the grade back", t.grade("c1") is not None, {})

    # ------------------------------------------------------- back to Editing
    api.exec('root.currentWorkspace = "Editing"; return true;')
    t.wait(f'{WS}.layoutMode === "editing"', 10, "editing layout")
    settle(True)
    check("node thumbnails switched off when the Colour tab is left", api.eval(f"{E}.gradeNodeThumbsClip()") == "", {})
    rev_t = (api.eval(f"{E}.gradeNodeThumbsInfo('c1')") or {}).get("rev", 0)
    api.exec(f"{E}.seek(2500); return true;"); t.idle(True)
    api.exec(f"{E}.seek(1500); return true;"); t.idle()
    check("no thumbnail atlases produced while the tab is hidden",
          (api.eval(f"{E}.gradeNodeThumbsInfo('c1')") or {}).get("rev", 0) == rev_t, {"rev": rev_t})
    # Colour-only shortcuts do nothing in Editing
    api.exec(f'{P}.selectOnly("c3"); return true;'); t.idle()
    u0 = t.undo_count()
    xd("key", "alt+s"); xd("key", "alt+p"); xd("key", "alt+l"); xd("key", "ctrl+d"); settle()
    check("Editing tab: Alt+S / Alt+P / Alt+L / Ctrl+D do nothing", t.grade("c3") is None and t.undo_count() == u0, {"undo": [u0, t.undo_count()]})
    pc, uc = api.eval("Scopes.pollCount"), api.eval("Scopes.updateCount")
    check("scopes: engine inactive while the Colour tab is hidden", api.eval("Scopes.active") is False
          and api.eval("Scopes.polling") is False, {})
    api.exec(f"{E}.seek(7000); return true;"); settle(True)
    check("scopes: no scope work (polls/updates) while hidden",
          api.eval("Scopes.pollCount") == pc and api.eval("Scopes.updateCount") == uc, {})
    check("Editing: timeline visible again, monitor back in its slot",
          api.eval(f"{P}.visible") is True and api.eval(f"{WS}.projectMonitor.parent !== {CL}.monitorSlot") is True, {})
    api.exec(f"{E}.seek(4000); return true;"); t.idle()
    api.exec(f'{P}.selectOnly("c3"); return true;')
    check("Editing: timeline engine still works (seek)", abs(t.pos() - 4000) < 100, {"pos": t.pos()})
    # fx badge: a grade-only clip (c2) has none; a clip with a list effect does
    api.exec(f"{P}.setClipEffects('c3', [{{id:'e1', type:'gamma', name:'g', enabled:true, params:{{gamma:1.1}}}}], true); return true;")
    t.idle()
    badges = t.js(f"var o=FA({P},'fxBadge',[]); return o.filter(function(b){{return b.visible}}).length")
    check("fx badge: only the clip with a list effect lights up (grade-only c2 and c1 do not)", badges == 1,
          {"visible badges": badges})
    graded = t.js(f"var o=FA({P},'gradeBadge',[]); return o.filter(function(b){{return b.visible}}).length")
    with_grade = api.eval(f"{P}.clipsArray().filter(function(c) {{ return {P}.hasActiveGrade(c.effects) }}).length")
    check("G badge on the graded clips of the timeline", graded == with_grade and graded >= 1, {"badges": graded, "graded": with_grade})
    if os.environ.get("RE_SCREENSHOT"):
        time.sleep(0.5)      # drawn
        subprocess.run(["import", "-window", "root", os.path.join(os.environ.get("GCS_TEST_RESULT_DIR", WORK), "g_badge.png")], check=False)
    api.exec(f"{P}.undo(); return true;"); t.idle()


PARTS = {"primaries": part_primaries, "scopes": part_scopes, "strip": part_strip, "nodes": part_nodes, "graph": part_graph,
         "resolve": part_resolve, "controls": part_controls, "qualifier": part_qualifier, "leave": part_leave}


def main():
    global API
    names = sys.argv[1:] or list(PARTS)
    unknown = [n for n in names if n not in PARTS]
    if unknown:
        print(f"unknown part {unknown}, known: {' '.join(PARTS)}"); return 2
    api = API = GcsApi(timeout=90)
    t = T(api)
    path, n = make_project(os.path.join(WORK, "proj"))
    R.load(api, path, n)
    gl = api.eval(f"{E}.glMode")
    print(json.dumps({"glMode": gl}), flush=True)
    devs = api.eval("JSON.stringify(Backend.gpuDevices.map(function(d){return [d.name, d.details || '']}))")
    print(json.dumps({"gpuDevices": json.loads(devs)}), flush=True)
    log0 = R.log_pos()
    for name in names:
        t0 = time.monotonic()
        PARTS[name](api, t, path)
        print(json.dumps({"part": name, "seconds": round(time.monotonic() - t0, 1)}), flush=True)
    # no QML errors from the colour files
    if APP_LOG:
        text = R.log_tail_since(log0)
        errs = [l for l in text.splitlines() if "qrc:/ui/colour" in l or "ColourLayout" in l and "Error" in l]
        errs = [l for l in errs if "ClipThumbnailer" not in l]
        check("no QML errors/warnings from the colour files", not errs, {"lines": errs[:5]})
    print(json.dumps({"alive": api.eval("1+1") == 2}), flush=True)
    print(json.dumps({"settle": SETTLE}), flush=True)
    print("PASS" if not R.fails else "FAIL: " + ", ".join(R.fails), flush=True)
    return 0 if not R.fails else 1


if __name__ == "__main__":
    sys.exit(main())
