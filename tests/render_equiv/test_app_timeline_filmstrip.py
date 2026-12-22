#!/usr/bin/env python3
"""Timeline filmstrip on video clips (src/ui/editing/ClipFilmstrip.qml): the
thumbnails appear, the bar shows the length text (ss:ff in the project fps),
fast zoom/scroll does not flood the thumbnailer, the app-wide switch hides it
all, CPU mode decodes on the CPU only. GL and CPU:

    RE_TEST_SCRIPT=$PWD/tests/render_equiv/test_app_timeline_filmstrip.py \\
        [GCS_GL_TIMELINE=0] tests/render_equiv/run_app.sh filmstrip

RE_SCREENSHOT=/path/x.png saves a screenshot of the timeline.
"""
import json
import os
import re
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.append(os.path.join(HERE, "..", "ui"))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, ".."))
from gcs_api import GcsApi, settle  # noqa: E402
import test_app_render as R  # noqa: E402
import common_project  # noqa: E402

WORK, MEDIA = R.WORK, R.MEDIA
P, W, H = R.P, R.W, R.H
CPU_MODE = os.environ.get("GCS_GL_TIMELINE") == "0"
SHOT = os.environ.get("RE_SCREENSHOT", "")
FIND = ("function FA(it,n,o){ if(it.objectName===n) o.push(it); var c=it.children;"
        " for(var i=0;i<c.length;i++) FA(c[i],n,o); return o }"
        " function IM(it,o){ if(it.status!==undefined && it.tileIdx!==undefined && it.want!=='') o.push(it); var c=it.children;"
        " for(var i=0;i<c.length;i++) IM(c[i],o); return o }"
        " function FL(it){ if(it.panning!==undefined && it.contentX!==undefined) return it;"
        " for(var i=0;i<it.children.length;i++){var r=FL(it.children[i]); if(r) return r} return null } ")
fails = []


def check(name, cond, info=""):
    print(("PASS " if cond else "FAIL ") + name + (f"  [{info}]" if info != "" else ""), flush=True)
    if not cond:
        fails.append(name)


def make_project(d):
    os.makedirs(d, exist_ok=True)
    for f in os.listdir(d):
        if ".autosave" in f or f.endswith(".bak"):
            os.remove(os.path.join(d, f))

    def clip(cid, tr, name, start, dur, off=0.0, link="", hasA=False, vid=True):
        return {"clipId": cid, "trackId": tr, "itemName": name,
                "itemPath": "file://" + os.path.join(MEDIA, name),
                "startTime": start, "durationSeconds": dur, "sourceOffset": off,
                "hasVideo": vid, "hasAudio": hasA, "hasTransition": False,
                "transitionDuration": 0, "transitionType": "", "transitionCutOffset": 0,
                "transitionOriginalBId": "", "transitionOriginalStartB": 0,
                "transitionAudioTrimA": 0, "linkGroupId": "g1" if link else "", "linkedClipId": link,
                "isLinked": bool(link), "sourceItemId": "item_" + name, "waveformPath": "",
                "effects": "", "clipKind": "", "titleParams": ""}

    clips = [clip("c1", "V1", "pic.mp4", 0.0, 4.0), clip("c2", "V1", "bars.mp4", 4.5, 2.0, off=1.0),
             clip("c3", "V1", "full.mp4", 7.0, 3.0),
             clip("c4", "V2", "pic_a.mp4", 0.0, 4.0, link="c5", hasA=True),
             clip("c5", "A1", "pic_a.mp4", 0.0, 4.0, link="c4", hasA=True, vid=False)]
    src = [{"audioChannels": 2 if n == "pic_a.mp4" else 0, "duration": "00:00:04.00", "id": "item_" + n,
            "metadata": {"duration": "00:00:04.00", "hasAudioStream": n == "pic_a.mp4", "frameRate": "25.00 fps",
                         "resolution": "640x360", "videoCodec": "H.264"},
            "name": n, "path": "file://" + os.path.join(MEDIA, n), "type": "video"}
           for n in ("pic.mp4", "bars.mp4", "full.mp4", "pic_a.mp4")]
    tr = lambda tid, typ: {"trackId": tid, "type": typ, "name": "", "disabled": False, "hidden": False,
                           "muted": False, "volume": 1, "solo": False, "pan": 0, "locked": False}
    proj = {"version": "1.0",
            "projectSettings": {"fileName": "fs.gpucs", "location": d, "name": "fs", "description": "",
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
                        "pixelsPerSecond": 80, "totalSeconds": 20, "masterVolume": 1,
                        "rippleAllTracks": False},
            "audio": {}, "effects": {}}
    path = os.path.join(d, "fs.gpucs")
    with open(path, "w") as f:
        json.dump(common_project.to_timelines(proj), f, indent=2)
    return path, len(clips)


def main():
    api = GcsApi(timeout=90)
    js = lambda body: api.exec(FIND + body)
    path, n = make_project(os.path.join(WORK, "proj"))
    R.wait_until(lambda: api.eval(f"!!(editingWorkspaceLoader.item && {P})") is True, 60, "workspace")
    api.exec(f"root.loadProject({json.dumps(path)}); return true;")
    R.wait_until(lambda: api.eval(f"!!(root.isProjectOpen && {P} && !loadingDialog.visible"
                                  f" && {P}.clipsModel.count === {n})") is True, 90, "project load")
    api.exec('root.currentWorkspace = "Editing"; root.autosaveEnabled = false; return true;')
    settle()
    api.exec("Backend.timelineThumbnails = true; return true;")
    js(f"{P}.pixelsPerSecond = 80; return 1")

    def counts():
        return json.loads(js(f"var im=IM({P},[]); var r=0; for(var i=0;i<im.length;i++) if(im[i].status===1) r++;"
                             " return JSON.stringify([im.length, r])"))

    def stats():
        return json.loads(api.exec("return JSON.stringify([ClipThumbs.producedCount, ClipThumbs.diskHitCount,"
                                   " ClipThumbs.failedCount, ClipThumbs.decodeDevice, ClipThumbs.lastDecoders])"))

    # 1. tiles appear (V1 x3 + V2 x1 video clips; the audio clip has none)
    R.wait_until(lambda: counts()[0] > 5 and counts()[1] == counts()[0], 60, "thumbnails ready")
    tot, ready = counts()
    check("filmstrip tiles are created and loaded", ready == tot and tot > 5, f"{ready}/{tot}")
    texts = json.loads(js(f"var a=FA({P},'clipLengthText',[]); var r=[]; for(var i=0;i<a.length;i++) if(a[i].visible && a[i].enabled!==undefined && a[i].parent.parent.visible) r.push(a[i].text);"
                          " return JSON.stringify(r.sort())"))
    check("video clip lengths at 25 fps", texts == ["02:00", "03:00", "04:00", "04:00"], texts)
    check("audio clip has length info", "04:00" in js(f"var a=FA({P},'audioClipInfoText',[]); return a.length? a[0].text : ''"))
    # length text maths
    f = lambda sec: js(f"return {P}.clipLengthText({sec})")
    check("15 s 16 frames @25", f(15 + 16 / 25) == "15:16", f(15 + 16 / 25))
    api.exec('Backend.setSetting("project/fps", "30000/1001"); return true;')
    check("465 frames @29.97", f(465 / 29.97) == "15:15", f(465 / 29.97))
    check("minutes @29.97 (non-drop count)", f(75.5) == "1:15:13", f(75.5))
    check("hours @29.97 (non-drop count)", f(3725.0) == "1:02:01:08", f(3725.0))
    api.exec('Backend.setSetting("project/fps", "25.00"); return true;')
    check("0 frames", f(0) == "00:00", f(0))

    # 2. thumbnailer device
    dev = stats()
    print("thumbnailer", dev, flush=True)
    if CPU_MODE:
        check("CPU mode: thumbnails decode on the CPU", dev[3] == "cpu" and not re.search(r"nv|va|cuda|vulkan", dev[4]),
              dev[3:])

    # 3. fast zoom: nothing is requested while the zoom changes
    s0 = stats()
    t0 = time.time()
    for i in range(30):
        js(f"{P}.pixelsPerSecond = {40 + (i * 37) % 160}; return 1")
        time.sleep(0.04)
    s1 = stats()
    during = sum(s1[:3]) - sum(s0[:3])
    check("no thumbnail requests during a fast zoom", during <= 6, f"{during} in {time.time() - t0:.1f}s")
    settle()
    js(f"{P}.pixelsPerSecond = 120; return 1")
    settle()
    R.wait_until(lambda: counts()[1] == counts()[0], 40, "tiles after zoom")
    s2 = stats()
    check("requests after the zoom settled are bounded", sum(s2[:3]) - sum(s1[:3]) <= 60, sum(s2[:3]) - sum(s1[:3]))

    # 3b. nothing keeps redrawing the window after a zoom
    js(f"{P}.pixelsPerSecond = 300; return 1")
    r = api.settle(timeout=10, rest=0.3, delayed=True)
    check("the window stops drawing after a zoom", r["rest"], r)

    # 4. fast scroll over a long timeline
    js(f"{P}.pixelsPerSecond = 400; return 1")
    settle()
    R.wait_until(lambda: counts()[0] > 0 and counts()[1] == counts()[0], 40, "tiles before the scroll")   # their requests are not the scroll's
    s3 = stats()
    for i in range(40):
        js(f"var f=FL({P}); f.contentX = {(i * 91) % 1500}; return 1")
        time.sleep(0.03)
    s4 = stats()
    check("few thumbnail requests during a fast scroll", sum(s4[:3]) - sum(s3[:3]) <= 12, sum(s4[:3]) - sum(s3[:3]))
    settle()
    R.wait_until(lambda: counts()[1] == counts()[0], 40, "tiles after scroll")
    check("tiles exist only near the viewport", counts()[0] < 120, counts()[0])

    # 4b. playback page-follow: a jump of one view width shows loaded pictures right away
    js(f"{P}.pixelsPerSecond = 400; var f=FL({P}); f.contentX = 0; return 1")
    settle()
    R.wait_until(lambda: counts()[1] == counts()[0], 40, "tiles before the page jump")
    settle()
    bad = json.loads(js(f"var f=FL({P}); f.contentX = f.width; var t=IM({P},[]); var n=0, v=0;"
                        f" for (var i=0;i<t.length;i++) {{ var p=t[i].mapToItem(f, 0, 0); if (t[i].visible && p.x + t[i].width > 0 && p.x < f.width && t[i].parent.parent.parent.visible) {{ v++; if (t[i].status !== Image.Ready || String(t[i].source) !== t[i].want) n++ }} }}"
                        f" return JSON.stringify([v, n])"))
    check("after a page jump the tiles in view already show their pictures", bad[0] > 0 and bad[1] == 0, bad)
    js(f"var f=FL({P}); f.contentX = 0; return 1")

    # 5. screenshot at a readable zoom
    js(f"{P}.pixelsPerSecond = 90; var f=FL({P}); f.contentX = 0; return 1")
    settle()
    R.wait_until(lambda: counts()[1] == counts()[0], 40, "tiles for screenshot")
    settle()
    if SHOT:
        env = dict(os.environ)
        subprocess.run(["import", "-window", "root", SHOT], check=False, env=env)
        js(f"var f=FL({P}); f.contentY = Math.max(0, f.contentHeight - f.height); return 1")
        settle()
        subprocess.run(["import", "-window", "root", SHOT.replace(".png", "_audio.png")], check=False, env=env)
        js(f"var f=FL({P}); f.contentY = 0; return 1")
    # Resolve-style labels: the length right after the name (not at the right edge), clip counts in the headers
    lay = json.loads(js(f"var a=FA({P},'audioClipInfoText',[]); var b=FA({P},'audioClipNameText',[]); if(!a.length||!b.length) return 'null';"
                        f" var p=a[0].mapToItem(null,0,0), q=b[0].mapToItem(null,0,0); return JSON.stringify([q.x, b[0].width, p.x])"))
    check("audio clip: length follows the file name on the left", lay is not None and lay[2] > lay[0] and lay[2] - (lay[0] + lay[1]) < 20, lay)
    cnt = js(f"var a=FA({P},'trackClipCount_V1',[]); return a.length ? a[0].text : ''")
    check("track header shows the number of clips", cnt.endswith("Clips") or cnt.endswith("Clip"), cnt)

    # 5b. track height (Resolve): Shift + wheel over the tracks, name only at the smallest,
    # 112 px pictures at the largest; the wheel over the headers scrolls the tracks
    def xdo(*args):
        subprocess.run(["xdotool", *[str(x) for x in args]], check=False, env=dict(os.environ))
    h0 = int(js(f"return {P}.trackHeight"))
    pt = json.loads(js(f"var f=FL({P}); var p=f.mapToGlobal(f.width*0.6, 20); return JSON.stringify([Math.round(p.x), Math.round(p.y)])"))
    xdo("mousemove", pt[0], pt[1]); settle()
    xdo("keydown", "shift"); xdo("click", "5"); xdo("keyup", "shift"); settle()
    h1 = int(js(f"return {P}.trackHeight"))
    check("Shift + wheel down over the tracks makes them lower", h1 < h0, [h0, h1])
    xdo("keydown", "shift"); xdo("click", "4"); xdo("click", "4"); xdo("keyup", "shift"); settle()
    h2 = int(js(f"return {P}.trackHeight"))
    check("Shift + wheel up makes them taller", h2 > h1, [h1, h2])
    js(f"{P}.setTrackHeight(0); return 1"); settle()
    st = json.loads(js(f"var a=FA({P},'clipFilmstrip',[]); var n=FA({P},'clipNameText',[]); var f=FA({P},'trackNameField_V1',[]);"
                       f" return JSON.stringify([{P}.trackHeight, {P}.clipHeight, a.length?a[0].tileCount:-1, n.length?n[0].visible:null, f.length?f[0].parent.visible:null])"))
    check("smallest: clip = 2 x name row, no pictures, the name shown, header keeps only the label row",
          st[1] == 48 and st[2] == 0 and st[3] is True and st[4] is False, st)
    js(f"{P}.setTrackHeight(1000); return 1"); settle()
    R.wait_until(lambda: counts()[1] == counts()[0], 40, "tiles at the largest height")
    st = json.loads(js(f"var a=FA({P},'clipFilmstrip',[]); var t=IM({P},[]); return JSON.stringify([{P}.clipHeight, a[0].tileCount, t.length ? t[0].height : 0, a[0].decodeW])"))
    check("largest: pictures 112 px high", st[1] > 0 and st[2] == 112, st)
    if SHOT:
        subprocess.run(["import", "-window", "root", SHOT.replace(".png", "_max.png")], check=False, env=dict(os.environ))
    hp = json.loads(js(f"var f=FL({P}); var p=f.mapToGlobal(-60, f.height/2); return JSON.stringify([Math.round(p.x), Math.round(p.y)])"))
    xdo("mousemove", hp[0], hp[1]); settle()
    xdo("click", "5"); xdo("click", "5"); settle()
    cy = float(js(f"return FL({P}).contentY"))
    check("the wheel over the track headers scrolls the tracks down", cy > 0, cy)
    js(f"var f=FL({P}); f.contentY = 0; {P}.setTrackHeight({h0}); return 1"); settle()

    # 5c. the Audio Mixer / Transition panel collapses to the right and opens again
    def xdo2(*args):
        subprocess.run(["xdotool", *[str(x) for x in args]], check=False, env=dict(os.environ))
    RP = f"FA({P}.Window.window.contentItem,'rightPanel',[])[0]"
    w0 = float(js(f"return {RP}.width"))
    tg = json.loads(js(f"var m=FA({P}.Window.window.contentItem,'rightPanelBarToggle',[])[0]; var p=m.mapToGlobal(m.width/2,m.height/2); return JSON.stringify([Math.round(p.x),Math.round(p.y)])"))
    xdo2("mousemove", tg[0], tg[1]); settle(); xdo2("click", "1"); settle()
    w1 = float(js(f"return {RP}.width"))
    tl1 = float(js(f"return {P}.width"))
    tg = json.loads(js(f"var m=FA({P}.Window.window.contentItem,'rightPanelBarToggle',[])[0]; var p=m.mapToGlobal(m.width/2,m.height/2); return JSON.stringify([Math.round(p.x),Math.round(p.y)])"))
    xdo2("mousemove", tg[0], tg[1]); settle(); xdo2("click", "1"); settle()
    w2 = float(js(f"return {RP}.width"))
    check("Audio Mixer / Transition panel collapses to a thin bar and opens to its old width",
          w1 <= 12 and abs(w2 - w0) <= 2 and w0 > 100, [w0, w1, w2, tl1])

    # 5d. Project Bin collapses to the left, Clip Monitor to the right (the Project Monitor widens)
    ROOT = f"{P}.Window.window.contentItem"
    def tog(name):
        g = json.loads(js(f"var m=FA({ROOT},'{name}',[])[0]; var p=m.mapToGlobal(m.width/2,m.height/2); return JSON.stringify([Math.round(p.x),Math.round(p.y)])"))
        xdo2("mousemove", g[0], g[1]); settle(); xdo2("click", "1"); settle()
    def widths():
        return json.loads(js(f"var b=FA({ROOT},'binCollapse',[])[0].parent; var c=FA({ROOT},'clipMonitorCollapse',[])[0].parent;"
                             f" var pm=FA({ROOT},'clipMonitorCollapse',[])[0].parent.parent; return JSON.stringify([b.width, c.width, pm.width])"))
    b0 = widths()
    tog("binCollapseToggle"); tog("clipMonitorCollapseToggle")
    b1 = widths()
    tog("binCollapseToggle"); tog("clipMonitorCollapseToggle")
    b2 = widths()
    check("Project Bin and Clip Monitor collapse to thin bars and open to their old widths",
          b1[0] <= 12 and b1[1] <= 12 and abs(b2[0] - b0[0]) <= 3 and abs(b2[1] - b0[1]) <= 3 and b0[0] > 200 and b0[1] > 150, [b0, b1, b2])

    # 5e. Clip Monitor shows the playback position / length of the loaded clip
    cm = f"FA({ROOT},'clipMonitorTimecode',[])[0]"
    t0 = js(f"return {cm}.text")
    js(f"var e={cm}; while(e && e.videoEngine===undefined) e=e.parent; e=e.videoEngine; e.loadVideo('file://{os.path.join(MEDIA, 'pic.mp4')}'); return ''")
    ENG = f"var e={cm}; while(e && e.videoEngine===undefined) e=e.parent; e=e.videoEngine;"
    R.wait_until(lambda: float(js(f"{ENG} return e.duration")) > 0, 10, "clip monitor duration")
    js(f"{ENG} e.pause(); e.seek(2000); return ''")
    R.wait_until(lambda: "02" in js(f"return {cm}.text"), 10, "clip monitor at 2 s")
    t1 = js(f"return {cm}.text")
    d1 = js(f"return FA({ROOT},'clipMonitorDuration',[])[0].text")
    check("Clip Monitor shows the position and length of the loaded clip",
          t0 != t1 and "02" in t1 and "04" in d1, [t0, t1, d1])

    # 6. switch off
    api.exec("Backend.timelineThumbnails = false; return true;")
    settle()
    check("switch off: no tiles", counts()[0] == 0, counts())
    api.exec("Backend.timelineThumbnails = true; return true;")
    settle()
    R.wait_until(lambda: counts()[0] > 0 and counts()[1] == counts()[0], 40, "tiles back on")
    check("switch on again: tiles are back", True)

    print("\nRESULT:", "PASS" if not fails else "FAIL " + ", ".join(fails))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
