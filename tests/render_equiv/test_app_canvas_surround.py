#!/usr/bin/env python3
"""Project monitor: the canvas edge is visible on a black picture.

Run through run_app.sh (GL timeline mode):

    RE_TEST_SCRIPT=$PWD/tests/render_equiv/test_app_canvas_surround.py \\
        tests/render_equiv/run_app.sh canvas

A square canvas (pillarbox) and a gap at 0.5 s (black picture). Checks on a
window screenshot:
  1. the area around the picture is dark grey (#1a1a1a, as in Resolve), the picture black,
     and with the setting off there is no outline;
  2. with "Show dashed canvas frame" on, the 1 px edge just outside the
     picture is dashed in the timeline's video blue / audio green.
"""
import json
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.append(os.path.join(HERE, "..", "ui"))
sys.path.insert(0, HERE)
from gcs_api import GcsApi  # noqa: E402
import test_app_render as R  # noqa: E402
from PIL import Image  # noqa: E402

WORK, MEDIA = R.WORK, R.MEDIA
check = R.check
wait_until = R.wait_until
WS = "editingWorkspaceLoader.item"
E = WS + ".timelineEngine"
SIDE = 360
SURROUND = (0x1a, 0x1a, 0x1a)
BLUE, GREEN = (0x43, 0x76, 0x9f), (0x44, 0x8f, 0x64)
FIND = ("function F(o,n){if(!o)return null;if(o.objectName===n)return o;var c=o.children||[];"
        "for(var i=0;i<c.length;i++){var r=F(c[i],n);if(r)return r}return null}")


def near(a, b, tol=6):
    return all(abs(int(x) - int(y)) <= tol for x, y in zip(a[:3], b))


def make_project(d):
    os.makedirs(d, exist_ok=True)
    name = "pic.mp4"
    c = {"clipId": "c1", "trackId": "V1", "itemName": name, "itemPath": "file://" + os.path.join(MEDIA, name),
         "startTime": 2.0, "durationSeconds": 3.0, "sourceOffset": 0.0, "hasVideo": True, "hasAudio": False,
         "hasTransition": False, "transitionDuration": 0, "transitionType": "", "transitionCutOffset": 0,
         "transitionOriginalBId": "", "transitionOriginalStartB": 0, "transitionAudioTrimA": 0,
         "linkGroupId": "", "linkedClipId": "", "isLinked": False, "sourceItemId": "item_pic",
         "waveformPath": "", "effects": "", "clipKind": "", "titleParams": ""}
    trk = {"trackId": "V1", "type": "video", "name": "", "disabled": False, "hidden": False, "muted": False,
           "volume": 1, "solo": False, "pan": 0, "locked": False}
    prof = {"width": SIDE, "height": SIDE, "fps": "25.00"}
    proj = {
        "version": "1.0",
        "projectSettings": {"fileName": "cs.gpucs", "location": d, "name": "cs", "description": "",
                            "profile": prof, "videoTracks": 1, "audioTracks": 0,
                            "thumbnails": {"video": False, "audio": False}, "decoder": "auto",
                            "proxy": {"enabled": False, "variants": [], "activeVariant": "",
                                      "pauseDuringPlayback": False, "computeDevice": ""},
                            "clipFitting": {"scaling": "fit", "anchorH": "center", "anchorV": "center"},
                            "renderQuality": {}, "currentWorkspace": "Editing"},
        "projectBin": {"sourceFiles": [{"audioChannels": 0, "duration": "00:00:04.00", "id": "item_pic",
                                        "metadata": {"duration": "00:00:04.00", "hasAudioStream": False,
                                                     "frameRate": "25.00 fps", "resolution": "640x360",
                                                     "videoCodec": "H.264"},
                                        "name": name, "path": "file://" + os.path.join(MEDIA, name),
                                        "type": "video"}]},
        "timelines": {"count": 1, "active": "tl1", "nextId": 2, "items": [
            {"id": "tl1", "name": "Timeline 1", "settings": dict(prof, fit="fit"),
             "view": {"playhead_s": 0.5, "pps": 60, "contentX": 0, "contentY": 0, "trackHeight": 121},
             "state": {"clips": [c], "tracks": [trk], "pixelsPerSecond": 60, "totalSeconds": 10,
                       "masterVolume": 1, "rippleAllTracks": False}}]},
    }
    path = os.path.join(d, "cs.gpucs")
    with open(path, "w") as f:
        json.dump(proj, f)
    return path


def outline_rect(api):
    """[x, y, w, h] of the outline item in window pixels (it sits 1 px outside the picture)."""
    return api.eval(f"(function(){{{FIND} var o=F({WS}.projectMonitor,'canvasFrameOutline');"
                    "var p=o.mapToItem(null,0,0); return [Math.round(p.x),Math.round(p.y),o.width,o.height]})()")


def shot(api, name):
    path = os.path.join(WORK, name)
    if os.path.exists(path):
        os.remove(path)
    api.screenshot(path)
    wait_until(lambda: os.path.exists(path), 10, "screenshot " + name)
    time.sleep(0.2)
    return Image.open(path).convert("RGB")


def set_frame(api, on):
    api.exec(f"Backend.setSetting('monitor/showCanvasFrame', {str(on).lower()}); "
             f"{WS}.projectMonitor.refreshCanvasFrameSetting(); return true;")
    time.sleep(0.6)


def main():
    api, t_end = None, time.time() + 90
    while api is None:
        try:
            api = GcsApi(timeout=90)
        except (FileNotFoundError, ConnectionRefusedError):
            if time.time() > t_end:
                raise
            time.sleep(0.5)
    path = make_project(os.path.join(WORK, "proj"))
    wait_until(lambda: api.eval(f"!!({WS} && root.timelinePanelRef)") is True, 60, "workspace")
    api.exec(f"root.loadProject({json.dumps(path)}); return true;")
    wait_until(lambda: api.eval("!!(root.isProjectOpen && !loadingDialog.visible"
                                " && root.timelinePanelRef.clipsModel.count === 1)") is True, 90, "project load")
    api.exec('root.currentWorkspace = "Editing"; root.autosaveEnabled = false; return true;')
    if not api.eval(f"{E}.glVideoSink"):
        check("GL video output (this test needs the GL timeline mode)", False, {})
        return
    wait_until(lambda: api.eval(f"{E}.canvasWidth === {SIDE} && {E}.canvasHeight === {SIDE}"), 60, "canvas")
    api.exec(f"{E}.seek(500); return true;")
    time.sleep(1.5)

    set_frame(api, False)
    x, y, w, h = outline_rect(api)       # picture = (x+1, y+1, w-2, h-2)
    img = shot(api, "canvas_off.png")
    cy = y + h // 2
    outside = img.getpixel((x - 6, cy))
    edge = img.getpixel((x, cy))
    inside = img.getpixel((x + w // 2, cy))
    check("monitor: dark grey around the picture, black picture, no outline when the setting is off",
          near(outside, SURROUND) and near(edge, SURROUND) and near(inside, (0, 0, 0)),
          {"rect": [x, y, w, h], "outside": outside, "edge": edge, "inside": inside})
    check("square canvas in a wide monitor: pillarbox bars exist", x > 20, {"x": x})

    set_frame(api, True)
    x, y, w, h = outline_rect(api)
    img = shot(api, "canvas_on.png")
    top = [img.getpixel((xx, y)) for xx in range(x + 2, x + w - 2)]
    left = [img.getpixel((x, yy)) for yy in range(y + 2, y + h - 2)]
    nb = sum(near(p, BLUE, 10) for p in top + left)
    ng = sum(near(p, GREEN, 10) for p in top + left)
    other = sum(not (near(p, BLUE, 10) or near(p, GREEN, 10)) for p in top + left)
    n = len(top) + len(left)
    check("dashed canvas frame on: the edge is blue and green dashes (about half each)",
          nb > n * 0.3 and ng > n * 0.3 and other < n * 0.05,
          {"blue": nb, "green": ng, "other": other, "n": n})
    inside = img.getpixel((x + w // 2, y + h // 2))
    outside = img.getpixel((x - 6, y + h // 2))
    check("dashed frame does not cover the picture or the grey surround",
          near(inside, (0, 0, 0)) and near(outside, SURROUND), {"inside": inside, "outside": outside})
    set_frame(api, False)

    # zoom: 100% = one timeline pixel per screen pixel, centred; 300% fills the
    # area (cropped), pan is clamped; Ctrl+wheel steps; Fit restores
    PM = f"{WS}.projectMonitor"
    GI = f"(function(){{{FIND} return F({PM},'canvasFrameOutline')}})()"
    def item_geo():
        return api.eval(f"(function(){{var o={GI}; return [o.picX, o.picY, o.picW, o.picH]}})()")
    area = api.eval(f"[{PM}.videoAreaWidth, {PM}.videoAreaHeight]")
    fit = item_geo()
    api.exec(f"{PM}.setZoom('100'); return true;")
    time.sleep(0.4)
    g100 = item_geo()
    check("zoom 100%: the picture is the canvas size (360x360), centred in the area",
          g100[2] == SIDE and g100[3] == SIDE and abs(g100[0] - (area[0] - SIDE) / 2) <= 3,
          {"geo": g100, "area": area, "fit": fit})
    api.exec(f"{PM}.setZoom('300'); {PM}.panX = 100000; {PM}.panY = -100000; return true;")
    time.sleep(0.6)
    g300 = item_geo()
    check("zoom 300%: 1080x1080, pan clamped so the picture still covers the area",
          g300[2] == 3 * SIDE and g300[0] <= 0 and g300[0] + g300[2] >= area[0] - 1
          and g300[1] <= 0 and g300[1] + g300[3] >= area[1] - 1, {"geo": g300, "area": area})
    x, y, w, h = outline_rect(api)
    img = shot(api, "canvas_zoom300.png")
    mx, my = api.eval(f"(function(){{var p={PM}.overlayLayer.mapToItem(null,0,0); return [Math.round(p.x),Math.round(p.y)]}})()")
    corner = img.getpixel((mx + 3, my + 3))
    check("zoom 300%: the area is all picture (black), no grey surround left", near(corner, (0, 0, 0)), {"corner": corner})
    api.exec(f"{PM}.setZoom('fit'); {PM}.stepZoom(true); return true;")
    k = api.eval(f"{PM}.zoomKey")
    check("Ctrl+wheel up from Fit steps to the next percentage above the fit zoom",
          k != "fit" and api.eval(f"{PM}.zoomFactor") > api.eval(f"Math.min({area[0]}/{SIDE},{area[1]}/{SIDE})") * 0.999, {"key": k})
    api.exec(f"{PM}.setZoom('fit'); return true;")
    time.sleep(0.4)
    check("Fit restores the fitted picture", item_geo() == fit, {"geo": item_geo(), "fit": fit})
    labels = api.eval(f"{PM}.sizeEntries.map(function(e){{return e.label}})")
    check("monitor size combo: fixed widths with the canvas aspect, then Fit",
          labels == ["640\u00d7640", "960\u00d7960", "1280\u00d71280", "1600\u00d71600", "1920\u00d71920", "Fit"], {"labels": labels})

    # the Clip Monitor: the same surround colour around its picture (GL output)
    cm = api.eval(f"(function(){{{FIND} var o=F({WS},'clipMonitorSurround'); return o ? String(o.color) : ''}})()")
    check("clip monitor: #1a1a1a around the picture too", cm == "#1a1a1a", {"color": cm})
    lm = api.eval(f"(function(){{{FIND} var o=F(loggingWorkspaceLoader.item,'loggingMonitorSurround'); return o ? String(o.color) : ''}})()")
    check("Logging workspace monitor: #1a1a1a around the picture too", lm == "#1a1a1a", {"color": lm})

    # transport buttons: SVG icons (not font glyphs), tinted; a shot of the row for review
    api.exec(f"{WS}.sourceMonitor.videoEngine.loadVideo({json.dumps('file://' + os.path.join(MEDIA, 'pic.mp4'))}); return true;")
    wait_until(lambda: api.eval(f"!!{WS}.sourceMonitor.videoEngine.currentFile"), 30, "clip loaded")
    time.sleep(1.0)
    icons = api.eval(f"""(function(){{var o=[];function W(n){{if(!n)return;if(n.icon&&n.icon.source&&String(n.icon.source).indexOf('media-')>=0)o.push(String(n.icon.source).split('/').pop());
        var c=n.children||[];for(var i=0;i<c.length;i++)W(c[i])}} W({WS}.sourceMonitor); return o}})()""")
    # each button is met twice (the button and its icon label); the loaded clip may be playing
    uniq = [x for i, x in enumerate(icons) if i == 0 or icons[i - 1] != x]
    check("clip monitor transport: SVG icons go to start / play (or pause) / stop",
          uniq in (["media-skip-start.svg", "media-play.svg", "media-stop.svg"],
                   ["media-skip-start.svg", "media-pause.svg", "media-stop.svg"]), {"icons": icons})
    shot(api, "transport.png")


if __name__ == "__main__":
    try:
        main()
    except Exception as e:  # noqa: BLE001
        import traceback
        traceback.print_exc()
        check("test ran to the end", False, {"error": str(e)})
    print("\nRESULT:", "PASS" if not R.fails else "FAIL " + ", ".join(R.fails))
    sys.exit(1 if R.fails else 0)
