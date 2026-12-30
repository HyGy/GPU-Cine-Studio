#!/usr/bin/env python3
"""Makes the pictures of the manual (images/) from the running program.

    docs/manual/make-screenshots.py                 all pictures
    docs/manual/make-screenshots.py editing colour  some of them (--list shows the names)
    docs/manual/make-screenshots.py --serve         keeps the program running ...
    docs/manual/make-screenshots.py --attach NAME   ... to work on single pictures

Needs a build (build-tests/app, or GCS_BUILD_DIR) and gstreamer/install, and
xvfb openbox xdotool imagemagick ffmpeg python3-numpy python3-pil dbus. The
program runs on an invisible display, silent, with a home folder of its own;
the footage is drawn by demo_media.py. See demo_app.py.
"""
import json
import os
import sys
import time

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import demo_app as D  # noqa: E402
import demo_media  # noqa: E402
from PIL import Image, ImageDraw, ImageFont  # noqa: E402
from demo_app import CL, DEMO, E, FOOTAGE, J, P, PROJECTS, S, SM, App, settle  # noqa: E402

OUT = os.path.join(D.HERE, "images")
WIDE, LARGE = (1600, 900), (1920, 1080)
SHOTS = []
README = ("editing", "logging", "effects", "colour", "render")


def shot(f):
    SHOTS.append(f)
    return f


# --- pictures -------------------------------------------------------------------

def pic(a, name, box=None, marks=(), wide=None, im=None):
    """Saves the display's part `box` (default: the program's window) as images/name.jpg.
    marks: rectangles or points (x, y) of things to number: 1, 2, 3 ... at their upper left corner."""
    box = box or a.window()
    im = im or a.grab(box)
    x0, y0 = max(0, box[0]), max(0, box[1])
    at = []
    for m in marks:
        x, y = (m[0] + min(14, m[2] / 2), m[1] + min(14, m[3] / 2)) if len(m) == 4 else m
        at.append((x - x0, y - y0))
    if wide and im.width > wide:
        k = wide / im.width
        im = im.resize((wide, round(im.height * k)), Image.LANCZOS)
        at = [(x * k, y * k) for x, y in at]
    if name in README:  # the same without the numbers
        im.convert("RGB").save(os.path.join(D.HERE, "..", "images", name + ".jpg"), quality=88)
    r, s = 13, 4
    for n, (x, y) in enumerate(at, 1):
        b = Image.new("RGBA", ((2 * r + 4) * s, (2 * r + 4) * s))
        d = ImageDraw.Draw(b)
        c = (r + 2) * s
        d.ellipse((s, s, 2 * c - s, 2 * c - s), fill=(255, 255, 255, 255))
        d.ellipse((2.5 * s, 2.5 * s, 2 * c - 2.5 * s, 2 * c - 2.5 * s), fill=(214, 84, 16, 255))
        d.text((c, c), str(n), font=ImageFont.truetype("DejaVuSans-Bold.ttf", (15 if n < 10 else 13) * s), fill="white", anchor="mm")
        b = b.resize((2 * r + 4, 2 * r + 4), Image.LANCZOS)
        px, py = min(max(0, round(x - r - 2)), im.width - 2 * r - 4), min(max(0, round(y - r - 2)), im.height - 2 * r - 4)
        im.paste(b, (px, py), b)
    im.save(os.path.join(OUT, name + ".jpg"), quality=90, subsampling=0, optimize=True)
    return im


def left(r, d=17):
    """Marks for pic(): beside or above a thing, so that the number hides nothing."""
    return (r[0] - d, r[1] + r[3] / 2)


def above(r, d=8):
    return (r[0] + r[2] / 2, r[1] - d)


def below(r, d=10):
    return (r[0] + r[2] / 2, r[1] + r[3] + d)


def around(*rects, pad=8):
    """The box that holds all of them."""
    x, y = min(r[0] for r in rects) - pad, min(r[1] for r in rects) - pad
    return [x, y, max(r[0] + r[2] for r in rects) + pad - x, max(r[1] + r[3] for r in rects) + pad - y]


# --- the demo project ---------------------------------------------------------

def project_file(name, w=1920, h=1080, fps="25.00"):
    d = os.path.join(PROJECTS, name)
    os.makedirs(d, exist_ok=True)
    path = os.path.join(d, name.lower().replace(" ", "_") + ".gpucs")
    track = lambda i, t, n: {"trackId": i, "type": t, "name": n, "disabled": False, "hidden": False, "muted": False, "volume": 1, "solo": False, "pan": 0, "locked": False}  # noqa: E731
    settings = {"width": w, "height": h, "fps": fps}
    proj = {"version": "1.0",
            "projectSettings": {"fileName": os.path.basename(path), "location": d, "name": name, "description": "", "profile": settings, "videoTracks": 2, "audioTracks": 2,
                                "thumbnails": {"video": True, "audio": True}, "decoder": "nvdec_h264",
                                "proxy": {"enabled": False, "targetResolution": "960x540", "activeResolution": "Original (no proxy)", "format": "h264_intra",
                                          "pauseDuringPlayback": False, "computeDevice": ""},
                                "clipFitting": {"scaling": "fill", "anchorH": "center", "anchorV": "center"}, "renderQuality": {}, "currentWorkspace": "Editing"},
            "projectBin": {"sourceFiles": []},
            "timelines": {"count": 1, "active": "tl1", "nextId": 2, "items": [
                {"id": "tl1", "name": "Main film", "settings": settings, "view": {"playhead_s": 0, "pps": 40, "contentX": 0, "contentY": 0, "trackHeight": 82},
                 "state": {"clips": [], "tracks": [track("V2", "video", "Titles"), track("V1", "video", "Pictures"), track("A1", "audio", "Nature"),
                                                    track("A2", "audio", "Narration"), track("A3", "audio", "Music")],
                           "pixelsPerSecond": 40, "totalSeconds": 60, "masterVolume": 1, "rippleAllTracks": False}}]},
            "audio": {}, "effects": {}}
    with open(path, "w") as f:
        json.dump(proj, f, indent=1)
    return path


def open_project(a, path):
    a.do(f"root.loadProject({J(path)})")
    a.wait(f"!!(root.isProjectOpen && {P} && !loadingDialog.visible && Backend.getSetting('project/location','') === {J(os.path.dirname(path))})", 90)
    a.do("root.autosaveEnabled = false")
    a.ready()


def ids(a):
    """{name: id} of the bin."""
    out = {}
    for i in a.tool("list_bin_items", limit=200)["items"]:
        out[i["name"]] = i.get("itemId") or i.get("id") or i.get("binItemId")
    return out


BALLOON_GRADE = {"nodes": [
    {"id": "n1", "type": "corrector", "label": "Balance", "x": 0, "y": 0, "params": {"contrast": 1.08, "temperature": 0.12, "gamma-master": 0.05}},
    {"id": "n2", "type": "corrector", "label": "Look", "x": 190, "y": 0, "params": {"saturation": 1.15, "lift-b": 0.02, "gain-r": 1.04, "curve-points": "m:0,0;0.25,0.21;0.72,0.77;1,1"}}]}


def build(a):
    """The project most pictures show: "Valley Film"."""
    path = project_file("Valley Film")
    open_project(a, path)
    for folder, files in (("Footage", [n for n in sorted(os.listdir(FOOTAGE)) if n.endswith(".mp4")]), ("Sound", ["Music.wav", "Narration.wav"]), ("Graphics", ["Logo.png"])):
        f = a.tool("create_bin_folder", name=folder)
        a.tool("import_media", paths=[os.path.join(FOOTAGE, n) for n in files], folderId=f.get("folderId") or f.get("itemId"), waitForMetadata_s=60)
    b = ids(a)
    # a second timeline, which becomes a clip of the first one
    a.tool("create_timeline", name="Autumn trip", width=1920, height=1080, fps="25")
    a.tool("add_clips", trackId="V1", clips=[{"binItemId": b["Autumn.mp4"], "start_s": 0, "duration_s": 3}, {"binItemId": b["Snow.mp4"], "start_s": 3, "duration_s": 3}])
    trip = a.eval(S + ".activeId")
    a.tool("switch_timeline", timelineId="tl1")
    a.ready()
    cut = [("Sunrise.mp4", 1, 7), ("Balloon.mp4", 2, 8), ("Lake.mp4", 1, 6), ("Forest.mp4", 2, 6), ("Harbour.mp4", 0, 6)]
    t, clips = 0, []
    for name, off, dur in cut:
        clips.append({"binItemId": b[name], "start_s": t, "inPoint_s": off, "duration_s": dur})
        t += dur
    a.tool("add_clips", trackId="V1", clips=clips)
    a.do(f"{P}.rippleEditEnabled = true")
    for name in ("Sunrise.mp4", "Lake.mp4"):
        a.tool("add_transition", clipId=clip(a, name), duration_s=1.2, type="dissolve" if name[0] == "S" else "bar-wipe-lr")
    a.do(f"{P}.rippleEditEnabled = false")
    end = max(c["startTime"] + c["durationSeconds"] for c in all_clips(a))
    a.tool("add_clips", clips=[{"timelineId": trip, "trackId": "V1", "start_s": round(end, 2)},
                               {"binItemId": b["Narration.wav"], "trackId": "A2", "start_s": 5},
                               {"binItemId": b["Music.wav"], "trackId": "A3", "start_s": 0, "duration_s": round(end + 6, 2)}])
    a.do(f"var t = JSON.parse(Backend.defaultTitleParams('Valley Film')); t['font-desc'] = 'Sans Bold 48'; {P}.placeBinClip({{clipKind: 'title', itemName: 'Valley Film', titleParams: JSON.stringify(t), videoTrackId: 'V2', audioTrackId: '', startTime: 1, durationSeconds: 4, hasVideo: true, hasAudio: false}})")
    a.tool("add_effect", clipIds=[clip(a, "Balloon.mp4")], effect={"type": "transform", "params": {"fposx": -96, "fposy": -54, "fwidth": 2112, "fheight": 1188}})
    a.tool("set_clip_grade", clipId=clip(a, "Balloon.mp4"), grade=BALLOON_GRADE)
    a.do("root.saveProject()")
    print(json.dumps([[c["itemName"], c["trackId"], round(c["startTime"], 2), round(c["durationSeconds"], 2)] for c in all_clips(a)]))


def all_clips(a):
    return a.eval(f"{P}.clipsArray()")


def clip(a, name, track="V1"):
    """The id of the first clip with this name on the track."""
    return min((c for c in all_clips(a) if c["itemName"] == name and c["trackId"] == track), key=lambda c: c["startTime"])["clipId"]


# --- the shots: the window and the Editing workspace ----------------------------

def menu(a, i):
    a.click(a.item(f"root.menuBar.itemAt({i})"))
    time.sleep(0.4)
    a.away()


def popup(js):
    """The rectangle of an open menu or dialog of the main window."""
    return f"(function(){{var c={js}.contentItem, p=c.mapToGlobal(0,0), l={js}.leftPadding||0, t={js}.topPadding||0; return [p.x-l, p.y-t, {js}.width, {js}.height]}})()"


def panel(a, js, name, marks=(), pad=0, wide=None):
    return pic(a, name, around(a.item(js), pad=pad), marks, wide)


def expand(a, *names):
    """Opens these folders of the Project Bin."""
    for n in names:
        r = a.text(n, "editingWorkspaceLoader.item")
        a.click([r[0] - 43, r[1], 2, r[3]])
        time.sleep(0.3)


def toolbar(a):
    m = a.item("root.menuBar")
    return [m[0], m[1] + m[3] + 6, m[2], 42]


WS = "editingWorkspaceLoader.item"


def picture(a):
    """The picture in the Project Monitor, without the bars beside it."""
    x, y, w, h = a.rect("monitorSurround")
    k = min(w / 16, h / 9)
    return [round(x + w / 2 - 8 * k), round(y + h / 2 - 4.5 * k), round(16 * k), round(9 * k)]


def in_clip_monitor(a, name):
    a.do(f"Backend.selectedProjectBinItemId = {J(ids(a)[name])}; {SM}.openPath({J(ids(a)[name])}, {J(os.path.join(FOOTAGE, name))}, false)")
    time.sleep(1.5)


@shot
def start_page(a):
    """The page without a project"""
    a.size(1280, 760)
    a.do("root.isProjectOpen = false")
    time.sleep(0.5)
    a.away()
    pic(a, "start-page")
    a.do("root.isProjectOpen = true")
    a.size(*WIDE)


@shot
def menus(a):
    """The five menus, side by side"""
    a.workspace("Editing")
    a.size(*WIDE)
    ims = []
    for i, w in enumerate((302, 330 - 128, 332, 202, 202)):
        menu(a, i)
        x = a.item(f"root.menuBar.itemAt({i})")
        m = a.eval(popup(f"root.menuBar.menuAt({i})"))
        ims.append(a.grab([round(m[0]), x[1], round(m[2]), round(m[1] - x[1] + m[3])]))
        a.key("Escape")
        a.key("Escape")
    gap, h = 14, max(i.height for i in ims)
    im = Image.new("RGB", (sum(i.width + gap for i in ims) - gap, h), (255, 255, 255))
    x = 0
    for i in ims:
        im.paste(i, (x, 0))
        x += i.width + gap
    pic(a, "menus", [0, 0, 1, 1], im=im)


@shot
def editing(a):
    """The Editing workspace, numbered"""
    a.size(*LARGE)
    a.workspace("Editing")
    a.do(f"{P}.clearSelection && {P}.clearSelection()")
    a.seek(8)
    in_clip_monitor(a, "Lake.mp4")
    a.away()
    pic(a, "editing", marks=[(a.window()[0] + 300, a.window()[1] + 16), (toolbar(a)[0] + 640, toolbar(a)[1] + 21), left(a.rect("aiStatusIndicator")), below(a.rect("timelineCombo")),
                             below(a.text("Logging"), 16), left(a.text("Project Bin", WS)), left(a.text("Clip Monitor", WS)),
                             left(a.text("Project Monitor", WS)), left(a.text("Timeline", WS)), (a.text("Audio Mixer", WS)[0] + a.text("Audio Mixer", WS)[2] - 2, a.text("Audio Mixer", WS)[1] + 8)])
    a.size(*WIDE)


@shot
def bin(a):
    """Project Bin: the three tabs"""
    a.workspace("Editing")
    a.size(*WIDE)
    ims = []
    for tab in ("Files", "Virtual", "Timelines"):
        a.click(a.text(tab, WS))
        time.sleep(0.5)
        if tab == "Files" and a.eval("(function(){" + D.TEXT + f" return !T({WS}, 'Autumn.mp4', 0)}})()"):
            expand(a, "Graphics", "Sound", "Footage")
        a.away()
        t = a.text("Project Bin", WS)
        c = a.text("Clip Monitor", WS)
        ims.append(a.grab([44, t[1] - 8, 306, 490]))
    a.click(a.text("Files", WS))
    im = Image.new("RGB", (306 * 3 + 28, 490), (255, 255, 255))
    for i, x in enumerate(ims):
        im.paste(x, (i * 320, 0))
    pic(a, "bin", [0, 0, 1, 1], im=im)


@shot
def clip_monitor(a):
    """Clip Monitor with a marked part, numbered"""
    a.size(*LARGE)
    a.workspace("Editing")
    a.do(f"{SM}.showInfoTab(0)")
    in_clip_monitor(a, "Balloon.mp4")
    bar = a.rect("seekBarTrack")
    for part, button in ((0.25, "markInButton"), (0.7, "markOutButton")):
        a.click(bar, fx=part)
        time.sleep(0.5)
        a.click(a.rect(button))
    a.away()
    box = around(a.item(SM))
    play = a.rect("markInButton")
    pic(a, "clip-monitor", box, marks=[(bar[0] + 40, bar[1] + 18), (box[0] + box[2] / 2 - 80, play[1] + 15), above(a.rect("markInButton")), above(a.rect("markOutButton")), above(a.rect("clearMarksButton")),
                                       above(a.rect("insertAtPlayheadButton")), (box[0] + 290, a.text("Transcript", SM)[1] + 8)])
    a.size(*WIDE)


@shot
def project_monitor(a):
    """Project Monitor, numbered"""
    a.size(*LARGE)
    a.workspace("Editing")
    a.seek(15.5)
    a.away()
    t, r = a.rect("monitorZoomCombo"), a.rect("transportRow")
    box = [t[0] - 8, t[1] - 8, a.window()[0] + a.window()[2] - t[0] + 8, r[1] + r[3] - t[1] + 16]
    pic(a, "project-monitor", box, marks=[(t[0] + t[2] + 16, t[1] + 11), (a.text("Size")[0] - 22, t[1] + 11), above(r[:2] + [34, 34]), (r[0] + 95, r[1] - 6), (r[0] + 205, r[1] - 6), above(a.text("Full 1:1")), above(a.text("Original (no proxy)"))])
    a.size(*WIDE)


def timeline_box(a, h=None):
    t = a.text("Timeline", WS)
    w = a.window()
    m = a.rect("rightPanel") if a.eval("root.currentWorkspace") == "Editing" else [w[0] + w[2]]
    return [w[0], t[1] - 8, m[0] - w[0] - 14, h or w[1] + w[3] - t[1] + 8]


@shot
def timeline(a):
    """Timeline panel, numbered"""
    a.size(*LARGE)
    a.workspace("Editing")
    a.seek(8)
    a.do(f"{P}.selectOnly({J(clip(a, 'Lake.mp4'))})")
    a.away()
    box = timeline_box(a)
    v1 = a.rect("trackLabel_V1")
    pic(a, "timeline", box, marks=[above(a.text("+ Track")), above(a.text("- Del")), above(a.text("Split One")), above(a.text("Ripple: OFF")), above(a.text("All tracks")), above(a.rect("pushButton")),
                                   (a.rect("pushModeButton")[0] + 125, a.text("+ Track")[1] - 8), (box[0] + 902, a.text("+ Track")[1] - 8),
                                   (v1[0] + 52, v1[1] + 10), above(a.rect("trackLock_V1"), 2), (box[0] + 134, v1[1] + 28), (a.rect("timelineClip_" + clip(a, "Lake.mp4"))[0] + 90, v1[1] + 30),
                                   above(a.rect("transitionBox"), 6), (box[0] + 1500, v1[1] + 30)])
    a.do(f"{P}.selectOnly('')")
    a.size(*WIDE)


@shot
def transition_add(a):
    """The + between two clips"""
    a.workspace("Editing")
    a.do(f"{P}.selectOnly('')")
    r = a.rect("timelineClip_" + clip(a, "Balloon.mp4"))
    x = r[0] + r[2]
    a.hover(a.rect("transitionSlot_" + clip(a, "Balloon.mp4"), visible=False))
    time.sleep(0.6)
    pic(a, "transition-add", [x - 190, r[1] - 12, 380, r[3] + 24])
    a.away()


@shot
def transition_panel(a):
    """The Transition tab"""
    a.size(*LARGE)
    a.workspace("Editing")
    a.seek(6.3)
    # twice: the first time after a project was opened the frames are counted with 30 fps
    for name in ("Lake.mp4", "Sunrise.mp4"):
        a.click(a.rect("transitionBox", "(function(){" + D.FIND + f" return F({WS}, 'transitionSlot_{clip(a, name)}', false, 0)}})()"))
        time.sleep(0.5)
    a.away()
    b = a.rect("rightPanel")
    pic(a, "transition-panel", [b[0], b[1], b[2], 420])
    pic(a, "transition-preview", picture(a), wide=640)
    a.key("Escape")
    a.click(a.text("Audio Mixer", WS))
    a.size(*WIDE)


@shot
def clip_menu(a):
    """The context menu of a clip"""
    a.size(*LARGE)
    a.workspace("Editing")
    c = a.rect("timelineClip_" + clip(a, "Lake.mp4"))
    a.click(c, button=3, fx=0.3)
    time.sleep(0.5)
    a.away()
    m = [round(v) for v in a.eval(popup(f"{P}.clipContextMenu"))]
    pic(a, "clip-menu", m)
    a.key("Escape")
    a.size(*WIDE)


@shot
def clip_speed(a):
    """The Clip Speed window"""
    a.workspace("Editing")
    a.do(f"{P}.speedDialog.present({P}.speedClips({J(clip(a, 'Lake.mp4'))}))")
    time.sleep(0.6)
    f = a.rect("speedPercent", f"{P}.speedDialog.contentItem")
    a.click(f, n=2)
    a.key("ctrl+a")
    a.xdo("type", "50")
    if not a.eval(f"{P}.speedDialog.ripple"):
        a.click(a.rect("speedRipple", f"{P}.speedDialog.contentItem"), fx=0.1)
    time.sleep(0.4)
    a.away()
    pic(a, "clip-speed", a.window(f"{P}.speedDialog"))
    a.do(f"{P}.speedDialog.close()")


@shot
def mixer(a):
    """The Audio Mixer"""
    a.size(*LARGE)
    a.workspace("Editing")
    a.click(a.text("Audio Mixer", WS))
    b = a.rect("rightPanel")
    a.drag((b[0] - 2, b[1] + 100), (b[0] - 90, b[1] + 100))
    b = a.rect("rightPanel")
    a.away()
    pic(a, "mixer", b)
    a.drag((b[0] - 2, b[1] + 100), (b[0] + 86, b[1] + 100))
    a.size(*WIDE)


@shot
def add_track(a):
    """The Add Track window"""
    a.workspace("Editing")
    a.click(a.text("+ Track"))
    time.sleep(0.6)
    a.away()
    t, o = a.text("Name (optional):"), a.text("OK")
    pic(a, "add-track", [t[0] - 5, t[1] - 90, 262, 188])
    a.key("Escape")


def save_window(a, name, close=True, marks=(), height=None):
    """The program's topmost other window (as the window manager has it)."""
    import subprocess
    env = dict(os.environ, DISPLAY=a.display, LC_ALL="C")
    win = subprocess.run(["xdotool", "getactivewindow"], env=env, capture_output=True, text=True).stdout.strip()
    g = {k.strip(): v.strip() for k, _, v in (x.partition(":") for x in subprocess.run(["xwininfo", "-id", win], env=env, capture_output=True, text=True).stdout.splitlines())}
    box = [int(g[k]) for k in ("Absolute upper-left X", "Absolute upper-left Y", "Width", "Height")]
    if box == a.window():
        raise RuntimeError(name + ": no other window")
    box[3] = height or box[3]
    pic(a, name, box, marks)
    if close:
        a.key("Escape")
        time.sleep(0.3)


@shot
def history(a):
    """The History window"""
    a.do("historyWindow.show()")
    time.sleep(1)
    a.away()
    save_window(a, "history")


@shot
def manage_timelines(a):
    """Project Settings > Timelines"""
    a.click(a.rect("manageTimelinesButton"))
    time.sleep(1)
    a.away()
    save_window(a, "timelines")


@shot
def paste_attributes(a):
    """The Paste Attributes window"""
    a.workspace("Editing")
    a.do(f"{P}.selectOnly({J(clip(a, 'Balloon.mp4'))}); {P}.forceActiveFocus()")
    a.key("ctrl+c")
    a.do(f"{P}.selectOnly({J(clip(a, 'Forest.mp4'))})")
    a.key("ctrl+shift+v")
    time.sleep(0.6)
    a.key("Tab", "space")
    a.away()
    save_window(a, "paste-attributes")


# --- the shots: texts, titles, Effects, Logging ---------------------------------

def speech_stub():
    """Stands in for the speech model: says the lines of demo_media.SPOKEN."""
    path = os.path.join(D.RUN, "speech.py")
    with open(path, "w") as f:
        f.write("#!/usr/bin/env python3\nimport json, sys, time\nsys.stdin.readline()\n"
                f"L = {demo_media.SPOKEN!r}\n"
                "say = lambda **o: print(json.dumps(o), flush=True)\nsay(stage='speech')\nsay(language='en')\n"
                "for i, (s, e, t) in enumerate(L):\n    time.sleep(0.05)\n    say(lines=[{'s': s, 'e': e, 'text': t}])\n    say(progress=(i + 1) / len(L))\n"
                "say(done=True, device='GPU', ms=900)\n")
    os.chmod(path, 0o755)
    return path


def transcribe(a):
    f = J(os.path.join(FOOTAGE, "Narration.wav"))
    if a.eval(f"!!root.transcripts.of({f})") is not True:
        a.do(f"Speech.setForTests({J(speech_stub())}); root.transcripts.testing = true; root.transcripts.setModel('whisper-large-v3-turbo'); root.transcripts.setLanguage('en')")
        a.do(f"root.transcripts.transcribe({f})")
        a.wait(f"!!root.transcripts.of({f}) && Speech.running === ''", 30)
    settle()


@shot
def transcript(a):
    """The Transcript tab of the Clip Monitor"""
    a.size(*LARGE)
    a.workspace("Editing")
    a.do(f"Backend.selectedProjectBinItemId = {J(ids(a)['Narration.wav'])}; {SM}.openPath({J(ids(a)['Narration.wav'])}, {J(os.path.join(FOOTAGE, 'Narration.wav'))}, false); {SM}.showInfoTab(1)")
    time.sleep(1.5)
    if a.eval(f"!root.transcripts.of({J(os.path.join(FOOTAGE, 'Narration.wav'))})"):
        a.do("root.transcripts.testing = true")
        a.away()
        pic(a, "transcribe", around(a.rect("clipInfoTabs"), a.rect("transcriptPanel"), pad=6))
        transcribe(a)
    a.click(a.text("From here you can see the whole valley.", SM))
    time.sleep(0.6)
    a.away()
    pic(a, "transcript", around(a.rect("clipInfoTabs"), a.rect("transcriptPanel"), pad=6))
    a.do(f"{SM}.showInfoTab(0)")
    a.size(*WIDE)


@shot
def find_said(a):
    """The Find in Transcripts window"""
    transcribe(a)
    a.do("transcriptSearchWindow.open()")
    time.sleep(0.6)
    a.xdo("type", "we")
    time.sleep(0.8)
    a.away()
    save_window(a, "find-in-transcripts", height=210)


@shot
def subtitles(a):
    """A subtitle track, its editor and the look window"""
    transcribe(a)
    a.size(*LARGE)
    a.workspace("Editing")
    menu(a, 3)
    a.click(a.eval(f"(function(){{{D.FIND} var o=F({D.TOP},'menuSubtitlesCreate',true,0), p=o.mapToGlobal(0,0); return [p.x,p.y,o.width,o.height]}})()"))
    time.sleep(1)
    a.seek(13.5)
    a.away()
    pic(a, "subtitles-picture", picture(a), wide=640)
    b = timeline_box(a)
    pic(a, "subtitles", [b[0], b[1], 1240, 300])
    a.click(a.rect("subtitleMenu"))
    time.sleep(0.4)
    a.click(a.rect("subtitleLookItem"))
    time.sleep(0.8)
    a.away()
    save_window(a, "subtitle-look")
    a.tool("delete_subtitle_track", trackId=a.tool("get_subtitles")["tracks"][0]["trackId"])
    a.size(*WIDE)


@shot
def title(a):
    """The Title inspector in Effects"""
    a.size(*LARGE)
    a.workspace("Effects")
    a.seek(3)
    a.do(f"{P}.selectOnly({J(clip(a, 'Valley Film', 'V2'))})")
    time.sleep(0.8)
    a.away()
    w = a.window()
    pic(a, "title", [a.rect("monitorSurround")[0], a.rect("monitorSurround")[1] - 32, w[0] + w[2] - a.rect("monitorSurround")[0], 500])
    a.do(f"{P}.selectOnly('')")
    a.size(*WIDE)


@shot
def effects(a):
    """The Effects workspace, numbered"""
    a.size(*LARGE)
    a.workspace("Effects")
    a.seek(9)
    a.do(f"{P}.selectOnly({J(clip(a, 'Balloon.mp4'))})")
    time.sleep(0.8)
    a.away()
    pic(a, "effects", marks=[left(a.text("Effects", f"{WS}")), (a.text("Color Balance", WS)[0] + 190, a.text("Color Balance", WS)[1] + 8), left(a.text("Project Monitor", WS)), left(a.text("Effect Stack", WS)), left(a.text("Timeline", WS))])
    a.do(f"{P}.selectOnly('')")
    a.size(*WIDE)


@shot
def logging(a):
    """The Logging workspace, numbered"""
    a.size(*LARGE)
    a.workspace("Logging")
    time.sleep(0.5)
    top = a.text("Media Browser")
    bin_ = a.text("Project Bin")
    monitor = a.text("Clip Monitor")
    w = a.window()
    a.click([w[0] + 250, top[1] + 38, 4, 8])
    a.key("ctrl+a")
    a.xdo("type", FOOTAGE)
    a.key("Return")
    time.sleep(0.8)
    a.click(a.text("Harbour.mp4"))
    time.sleep(2.5)
    a.away()
    pic(a, "logging", marks=[left(top), (w[0] + 330, top[1] + 38), (w[0] + 330, bin_[1] + 8), left(monitor), (a.rect("loggingInfoTabs")[0] + 190, a.rect("loggingInfoTabs")[1] + 8)])
    a.size(*WIDE)


@shot
def effect_stack(a):
    """Effect Stack cards: Color Balance with keyframes, Curves"""
    a.size(*LARGE)
    a.workspace("Effects")
    c = clip(a, "Harbour.mp4")
    a.tool("add_effect", clipIds=[c], effect={"type": "colorbalance", "params": {"saturation": 1.2}})
    e = a.tool("get_clip", clipId=c)["clip"]["effects"][-1]["id"]
    a.tool("set_keyframes", clipId=c, effectId=e, param="brightness", keyframes=[{"time_s": 25, "value": -0.3}, {"time_s": 27, "value": 0.15}, {"time_s": 30, "value": 0.0}])
    a.seek(27)
    a.do(f"{P}.selectOnly({J(c)})")
    time.sleep(0.8)
    r = a.text("brightness", WS)
    a.click([r[0] - 16, r[1], 8, r[3]])
    time.sleep(0.6)
    a.away()
    t, w = a.text("Effect Stack", WS), a.window()
    x = a.rect("monitorSurround")
    box = [x[0] + x[2] + 12, t[1] - 8, w[0] + w[2] - x[0] - x[2] - 12, 470]
    pic(a, "effect-stack", box[:3] + [285])
    a.tool("remove_effect", clipId=c, effectId=e)
    a.tool("add_effect", clipIds=[c], effect={"type": "curves", "params": {"curve-points": "m:0,0;0.25,0.2;0.7,0.82;1,1|r:0,0;1,1|g:0,0;1,1|b:0,0.05;1,1"}})
    time.sleep(0.8)
    a.away()
    pic(a, "effect-curves", box[:3] + [310])
    e = a.tool("get_clip", clipId=c)["clip"]["effects"][-1]["id"]
    a.tool("remove_effect", clipId=c, effectId=e)
    a.do(f"{P}.selectOnly('')")
    a.size(*WIDE)


# --- the shots: Colour ----------------------------------------------------------

BALLOON = {"mode": "hsl", "hue": {"on": True, "center": 24, "width": 9, "soft": 6, "sym": 0}, "sat": {"on": True, "low": 45, "high": 100, "lsoft": 12, "hsoft": 0},
           "lum": {"on": False, "low": 0, "high": 100, "lsoft": 0, "hsoft": 0}, "finesse": {"denoise": 10, "blurRadius": 4}}
WINDOW = {"type": "circle", "on": True, "size": 32, "aspect": 48, "pan": 43, "tilt": 66, "rotate": 0, "opacity": 100, "soft1": 12}


def grade(nodes, links=None):
    g = {"nodes": nodes}
    if links:
        g["links"] = [dict(zip(("from", "to", "port"), l)) for l in links]
    return g


def node(i, x, y, label="", kind="corrector", **params):
    n = {"id": i, "type": kind, "x": x, "y": y, "params": params}
    if label:
        n["label"] = label
    return n


def colour_clip(a, nodes, links=None, select="n1", at=9, name="Balloon.mp4"):
    """The Colour tab with this grade on the clip."""
    a.size(*LARGE)
    a.workspace("Colour")
    a.tool("set_clip_grade", clipId=clip(a, name), grade=grade(nodes, links))
    a.seek(at)
    if select:
        a.do(f"{CL}.nodeEditor.select({J(select)})")
    time.sleep(0.8)
    a.ready()
    a.click(a.rect("fitButton"))
    time.sleep(0.3)
    a.away()


def colour_end(a):
    a.tool("set_clip_grade", clipId=clip(a, "Balloon.mp4"), grade=BALLOON_GRADE)
    a.do(f"{CL}.showMiddle('curves'); {CL}.showRight('scopes')")
    a.size(*WIDE)


def wider_middle(a, by=300, up=170):
    """The palettes in the middle get more room; returns what puts it back."""
    r = a.rect("curvesInspector")
    if r[2] < 600:
        a.drag((r[0] + r[2] + 1, r[1] + 60), (r[0] + r[2] + by, r[1] + 60))
        b = a.rect("paletteBar")
        a.drag((b[0] + 400, b[1] - 1), (b[0] + 400, b[1] - 1 - up))
        a.ready()

    def back():
        r, b = a.rect("curvesInspector"), a.rect("paletteBar")
        a.drag((r[0] + r[2] + 1, r[1] + 60), (r[0] + r[2] - by, r[1] + 60))
        a.drag((b[0] + 400, b[1] - 1), (b[0] + 400, b[1] - 1 + up))
        a.ready()
    return back


def chain():
    return [node("n1", 0, 0, "Balance", contrast=1.08, temperature=0.12, **{"gamma-master": 0.05}),
            node("n2", 190, 0, "Look", saturation=1.15, **{"lift-b": 0.02, "gain-r": 1.04, "curve-points": "m:0,0;0.25,0.21;0.72,0.77;1,1"})]


def frame(a, name):
    r = a.rect(name)
    return around(r, pad=2)


@shot
def colour(a):
    """The Colour workspace, numbered"""
    colour_clip(a, chain())
    pic(a, "cover")
    pic(a, "colour", marks=[(a.window()[0] + 28, a.window()[1] + 300), left(a.text("Project Monitor", WS)), (a.rect("highlightButtons")[0] - 18, a.rect("highlightButtons")[1] + 11),
                            (a.rect("nodeEditor")[0] + 240, a.rect("nodeToolbar")[1] + 18), (a.rect("thumbnailStripFrame")[0] + 1230, a.rect("thumbnailStripFrame")[1] + 40), (a.rect("miniTimeline")[0] + 1230, a.rect("miniTimeline")[1] - 6),
                            (a.rect("paletteBarLeft")[0] + 60, a.rect("paletteBar")[1] + 17), (a.rect("paletteBarMiddle")[0] + 100, a.rect("paletteBar")[1] + 17), (a.rect("paletteBarRight")[0] + 620, a.rect("paletteBar")[1] + 17)])
    colour_end(a)


@shot
def nodes(a):
    """The node editor with a graph"""
    colour_clip(a, [node("n1", 0, 90, "Balance", contrast=1.08), node("n2", 200, 0, "Sky", temperature=-0.2), node("n3", 200, 180, "Ground", saturation=1.3),
                    node("p1", 390, 120, kind="parallel"), node("n4", 480, 90, "Look", **{"gain-r": 1.04, "curve-points": "m:0,0;0.25,0.2;0.75,0.8;1,1"})],
                [("src", "n1"), ("n1", "n2"), ("n1", "n3"), ("n2", "p1", 0), ("n3", "p1", 1), ("p1", "n4"), ("n4", "out")], select="n4")
    m, low = a.rect("nodeEditor"), a.rect("nodeBox_n3")
    pic(a, "nodes", [m[0], m[1], m[2], low[1] + low[3] + 24 - m[1]])
    a.click(a.rect("nodeBox_n4"), button=3)
    time.sleep(0.5)
    a.away()
    m = [round(v) for v in a.on("nodeContextMenu", "o = o.contentItem || o; var p = o.mapToGlobal(0, 0); return [p.x, p.y, o.width, o.height]")]
    pic(a, "node-menu", m)
    a.key("Escape")
    colour_end(a)


@shot
def primaries(a):
    """Color Wheels, Color Bars and Log Wheels"""
    colour_clip(a, chain(), select="n2")
    r = a.rect("nodeInspector")
    modes = a.rect("primariesModes")
    for i, name in enumerate(("wheels", "bars", "log-wheels")):
        a.click(modes, fx=(i + 0.5) / 3)
        time.sleep(0.5)
        a.away()
        pic(a, name, r)
    a.click(modes, fx=0.17)
    colour_end(a)


@shot
def middle(a):
    """The palettes in the middle"""
    q = node("n1", 0, 0, "Balloon", saturation=1.4, qualifier=BALLOON, windows=[WINDOW], **{"curve-points": "m:0,0;0.25,0.18;0.72,0.8;1,1|b:0,0.05;1,0.95"})
    colour_clip(a, [q])
    back = wider_middle(a)
    for kind in ("mixer", "curves", "qualifier", "window", "tracker", "key", "lut"):
        a.do(f"{CL}.showMiddle({J(kind)})")
        time.sleep(0.6)
        if kind == "window":
            a.click(a.rect("windowRow_0"), fx=0.3)
            time.sleep(0.5)
        a.away()
        time.sleep(3 if kind == "key" else 0.6)
        r = a.rect("curvesInspector")
        r[3] = {"mixer": 270, "qualifier": 340, "window": 300, "lut": 130}.get(kind, r[3])
        pic(a, "palette-" + kind, r)
    back()
    a.do(f"{CL}.showMiddle('window')")
    a.click(a.rect("windowRow_0"), fx=0.3)
    a.away()
    time.sleep(0.6)
    pic(a, "window-picture", picture(a), wide=700)
    a.do(f"{CL}.showMiddle('qualifier')")
    a.click(a.rect("highlightButtons"), fx=0.85)
    a.away()
    time.sleep(1.2)
    pic(a, "matte", picture(a), wide=700)
    a.click(a.rect("highlightButtons"), fx=0.05)
    colour_end(a)


@shot
def object_mask(a):
    """The Object Mask palette (needs SAM 2.1 Tiny, downloaded by the user's own program; only read)"""
    mine, demo = os.path.expanduser("~/.local/share/gpu-cine-studio"), os.path.join(D.HOME, ".local", "share", "gpu-cine-studio")
    if not os.path.isdir(os.path.join(mine, "models", "sam21-tiny")):
        print("   left out: SAM 2.1 Tiny is not downloaded")
        return
    links = [os.path.join("models", "sam21-tiny")] + [os.path.join("runtimes", r) for r in os.listdir(os.path.join(mine, "runtimes"))]
    links = [x for x in links if not os.path.lexists(os.path.join(demo, x))]
    for x in links:
        os.makedirs(os.path.dirname(os.path.join(demo, x)), exist_ok=True)
        os.symlink(os.path.join(mine, x), os.path.join(demo, x))
    a.do("AiModels.refresh()")
    colour_clip(a, [node("n1", 0, 0, "Balloon", saturation=1.4)])
    a.do(f"{CL}.showMiddle('mask')")
    item = a.val("Backend.projectBinModel.fileItemsForCheck().find(function(f) { return f.path.indexOf('Balloon.mp4') >= 0 }).itemId")
    o = a.tool("add_object_point", itemId=item, name="Balloon", x=0.43, y=0.3)
    a.tool("set_object_mask", clipId=clip(a, "Balloon.mp4"), nodeId="n1", objectId=o["objectId"])
    back = wider_middle(a)
    a.away()
    time.sleep(1.5)
    r = a.rect("curvesInspector")
    r[3] = 260
    pic(a, "palette-mask", r)
    back()
    pic(a, "mask-picture", picture(a), wide=700)
    colour_end(a)
    for x in links:
        os.unlink(os.path.join(demo, x))
    a.do("AiModels.refresh()")


@shot
def qualifier_3d(a):
    """The 3D qualifier"""
    q = {"mode": "3d", "d3": {"strokes": [{"colors": [[0.72, 0.13, 0.13], [0.66, 0.12, 0.12]]}, {"colors": [[0.9, 0.72, 0.25]]}], "kind": "soft", "tol": 22, "soft": 20}}
    colour_clip(a, [node("n1", 0, 0, "Balloon", saturation=1.4, qualifier=q)])
    a.do(f"{CL}.showMiddle('qualifier')")
    time.sleep(0.8)
    a.away()
    back = wider_middle(a)
    a.away()
    r = a.rect("curvesInspector")
    pic(a, "qualifier-3d", r[:3] + [345])
    back()
    colour_end(a)


@shot
def keyframes(a):
    """The Keyframes palette"""
    colour_clip(a, chain())
    c = clip(a, "Balloon.mp4")
    a.tool("set_keyframes", clipId=c, effectId="grade", param="n1/saturation", keyframes=[{"time_s": 7, "value": 0.2}, {"time_s": 9, "value": 1.0}, {"time_s": 12, "value": 1.3}])
    a.tool("set_keyframes", clipId=c, effectId="grade", param="n2/gain-master", keyframes=[{"time_s": 8, "value": 1.0}, {"time_s": 11, "value": 1.1}])
    a.do(f"{CL}.showRight('keyframes')")
    time.sleep(0.8)
    a.away()
    pic(a, "keyframes", a.rect("keyframePanel"))
    colour_end(a)


@shot
def scopes(a):
    """The scopes: Parade, Waveform, Vectorscope, Histogram"""
    colour_clip(a, chain())
    a.do(f"{CL}.showRight('scopes')")
    n = a.on("scopeKindBox", "return o.model")
    ims = []
    for i in range(len(n)):
        a.on("scopeKindBox", f"o.currentIndex={i}; o.activated({i})")
        time.sleep(1)
        a.away()
        ims.append(a.grab(a.rect("scopePanel")))
    w, h = ims[0].size
    im = Image.new("RGB", (2 * w + 12, 2 * h + 12), (255, 255, 255))
    for k, x in enumerate(ims[:4]):
        im.paste(x, ((k % 2) * (w + 12), (k // 2) * (h + 12)))
    pic(a, "scopes", [0, 0, 1, 1], im=im)
    a.on("scopeKindBox", "o.currentIndex=0; o.activated(0)")
    colour_end(a)


@shot
def gallery(a):
    """The Gallery and a still beside the picture"""
    colour_clip(a, chain())
    if not a.tool("list_stills")["stills"]:
        a.tool("save_still", time_s=9, name="Morning look")
        a.tool("save_still", time_s=16, name="Lake")
        a.tool("save_still", time_s=26, name="Night")
        a.seek(9)
    a.do(f"{CL}.toggleGallery()")
    time.sleep(1)
    a.click([v + (30 if i < 2 else -60) for i, v in enumerate(a.rect("galleryGrid"))], fx=0, fy=0)
    time.sleep(1.2)
    a.away()
    pic(a, "gallery", around(a.rect("galleryPanel"), a.rect("colourMonitorSlot"), pad=0))
    a.do(f"{CL}.toggleGallery()")
    a.key("Escape")
    colour_end(a)


# --- the shots: Render & Jobs, the windows --------------------------------------

@shot
def render(a):
    """Render & Jobs with a finished and a running job, numbered"""
    a.size(*LARGE)
    os.makedirs(os.path.join(D.HOME, "Videos"), exist_ok=True)
    a.workspace("Render")
    if not a.tool("get_render_jobs")["jobs"]:
        a.tool("start_render", from_s=0, to_s=4, fileName="valley_teaser")
        for _ in range(120):
            if a.tool("get_render_jobs")["jobs"][0]["state"] == "finished":
                break
            time.sleep(0.5)
        a.tool("start_render", fileName="valley_film")
        time.sleep(1.5)
    a.away()
    s = a.text("Render Settings")
    q = a.rect("queueTab_transcript") if a.eval("(function(){" + D.FIND + f" return !!F({D.TOP}, 'queueTab_transcript', true, 0)}})()") else a.text("Transcript Queue")
    pic(a, "render", marks=[left(s), (s[0] - 80, a.text("Timeline:")[1] + 8), (s[0] + 10, a.text("Encoder Device:")[1] + 8), left(a.text("Start Render"), 45), (q[0] + q[2] + 40, q[1] + q[3] / 2), above(a.text("Open Target Folder"), 14)])
    a.size(*WIDE)


SETTINGS = ("Playback", "Ai")


@shot
def settings(a):
    """Pages of Settings"""
    a.do("settingsWindow.show(); settingsWindow.requestActivate()")
    time.sleep(0.8)
    for n in SETTINGS:
        a.click(a.rect(f"settings{n}Tab", "settingsWindow.contentItem"))
        time.sleep(0.8)
        a.away()
        save_window(a, "settings-" + n.lower(), close=False)
    a.do("settingsWindow.showAiModelsPage('')")
    time.sleep(0.8)
    a.away()
    save_window(a, "settings-models", close=False)
    a.do("settingsWindow.close()")


@shot
def project_settings(a):
    """The other tabs of Project Settings"""
    a.click(a.rect("manageTimelinesButton"))
    time.sleep(0.8)
    for n in ("Settings", "Proxy"):
        a.click(a.text(n, "newProjectWindow.contentItem"))
        if n == "Proxy":
            t = a.text("Enable proxy editing for this project", "newProjectWindow.contentItem")
            a.click([t[0] + 4, t[1], 20, t[3]])         # Escape forgets it again
        time.sleep(0.8)
        a.away()
        save_window(a, "project-" + n.lower(), close=False, height=435 if n == "Settings" else None)
    a.key("Escape")
    time.sleep(0.6)
    a.click(a.rect("unsavedDiscard", "newProjectWindow.contentItem"))
    time.sleep(0.6)


@shot
def new_project(a):
    """The New Project window"""
    a.do("newProjectWindow.isNewProject = true; newProjectWindow.show()")
    time.sleep(1)
    a.away()
    save_window(a, "new-project", height=435)


@shot
def export_timeline(a):
    """The Export Timeline window"""
    a.do("timelineExportDialog.present()")
    time.sleep(0.8)
    a.away()
    save_window(a, "export-timeline")


# --- the command --------------------------------------------------------------

def main(argv):
    names = [x.replace("-", "_") for x in argv if not x.startswith("--")]
    if "--list" in argv:
        for f in SHOTS:
            print(f"{f.__name__:22} {(f.__doc__ or '').strip().splitlines()[0]}")
        return 0
    D.demo_folder()
    os.makedirs(OUT, exist_ok=True)
    demo_media.make(FOOTAGE)
    attach = "--attach" in argv
    a = App(attach=attach)
    try:
        if not attach:
            a.wait(f"!!(editingWorkspaceLoader.item && {P})", 90)
            a.size(*WIDE)
            build(a)
        if "--serve" in argv:
            print("running on", a.display, "- Ctrl+C ends it", flush=True)
            while True:
                time.sleep(3600)
        for f in SHOTS:
            if not names or f.__name__ in names:
                t = time.time()
                f(a)
                print(f"{f.__name__}  {time.time() - t:.1f} s", flush=True)
    finally:
        if not attach:
            a.stop()
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
