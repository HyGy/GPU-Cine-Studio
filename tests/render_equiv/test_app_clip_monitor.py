#!/usr/bin/env python3
"""Editing Clip Monitor: playback bar (also on Logging), In / Out, to the timeline.

  1  bar: click, drag (also while playing), wheel, no seek left hanging, hidden for images, Logging
  2  In / Out: keys, buttons, handles, order rule, not saved; exact source range on the timeline at
     25 and 29.97 fps (Insert, picture drag); refusal; a bin drag still places the whole clip

Run through run_app.sh:  RE_TEST_SCRIPT=$PWD/tests/render_equiv/test_app_clip_monitor.py \\
    tests/render_equiv/run_app.sh clip-monitor
"""
import json
import os
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.append(os.path.join(HERE, "..", "ui"))
sys.path.insert(0, HERE)
from gcs_api import GcsApi, settle  # noqa: E402
import test_app_render as R  # noqa: E402
import test_app_timelines as T  # noqa: E402

P, E = T.P, T.E
check, wait_until = R.check, R.wait_until
SM = "editingWorkspaceLoader.item.sourceMonitor"
CE = SM + ".videoEngine"
FIND = ("function F(o,n){if(!o)return null;if(o.objectName===n)return o;var c=o.data||[];"
        "for(var i=0;i<c.length;i++){var r=F(c[i],n);if(r)return r}"
        "if(o.contentItem){var r2=F(o.contentItem,n);if(r2)return r2}return null}")


def find(api, root, name, body):
    """eval `body` with `o` = the object called `name` under `root`."""
    return api.eval(f"(function(){{{FIND} var o=F({root},{json.dumps(name)}); return o ? ({body}) : null}})()")


def rect(api, root, name):
    return find(api, root, name, "(function(){var p=o.mapToGlobal(0,0); return [p.x,p.y,o.width,o.height,o.visible]})()")


def xd(*a):
    subprocess.run(["xdotool", *map(str, a)], check=True)


def click(api, x, y, button=1):
    xd("mousemove", int(x), int(y))
    settle()
    xd("click", button)
    settle()


def drag(api, x0, y0, x1, y1, steps=25, hold=None):
    xd("mousemove", int(x0), int(y0))
    settle()
    xd("mousedown", 1)
    for i in range(1, steps + 1):
        xd("mousemove", int(x0 + (x1 - x0) * i / steps), int(y0 + (y1 - y0) * i / steps))
    settle()
    # (a last small move: the drop area gets a position after "entered" even
    # when the moves above arrived as one)
    xd("mousemove", int(x1) + 1, int(y1))
    settle()
    if hold:
        hold()
    xd("mouseup", 1)
    settle()


def snap(name):
    time.sleep(0.5)
    subprocess.run(["import", "-window", "root", os.path.join(os.environ.get("GCS_TEST_RESULT_DIR", R.WORK), name)],
                   check=False)
    print("SCREENSHOT", name)


def pos(api, ce=CE):
    return api.eval(ce + ".position")


def idle(api, ce=CE, bar=(SM, "clipMonitorSeekBar")):
    """No seek pending in the bar, none in flight in the pipeline."""
    wait_until(lambda: find(api, *bar, "o.busy") is False and api.eval(ce + ".isBusy()") is False, 15, "monitor seek done")
    settle()


def load(api, name, ce=CE):
    api.exec(f"{ce}.loadVideo({json.dumps(os.path.join(R.MEDIA, name))}, false); return true;")
    wait_until(lambda: api.eval(f"{ce}.duration") > 0 or name.endswith(".png"), 30, "load " + name)
    wait_until(lambda: api.eval(f"{ce}.isBusy()") is False, 30, "preroll " + name)
    settle()


def check_bar(api, root, barname, ce, where):
    bar = (root, barname)
    x, y, w, h, _ = rect(api, root + "", barname) and find(
        api, root, barname, "(function(){var t=F(o,'seekBarTrack'); var p=t.mapToGlobal(0,0); return [p.x,p.y,t.width,t.height,1]})()")
    mid = y + h / 2
    dur = api.eval(ce + ".duration")
    check(where + ": the bar is shown with the length", w > 60 and dur == 4000, {"w": w, "duration": dur})
    click(api, x + w / 2, mid)
    idle(api, ce, bar)
    check(where + ": click jumps there", abs(pos(api, ce) - 2000) <= 40 and api.eval(ce + ".playing") is False,
          {"position": pos(api, ce)})
    drag(api, x + w * 0.1, mid, x + w * 0.75, mid + 40)
    idle(api, ce, bar)
    check(where + ": drag ends at the last pointer position", abs(pos(api, ce) - 3000) <= 40
          and find(api, root, barname, "o.wantMs") == -1, {"position": pos(api, ce)})
    drag(api, x + w * 0.5, mid, x - 80, mid)
    idle(api, ce, bar)
    check(where + ": dragged past the start stays at the start", pos(api, ce) == 0, {"position": pos(api, ce)})
    xd("mousemove", int(x + w / 2), int(mid))
    settle()
    xd("click", 4)
    idle(api, ce, bar)
    check(where + ": one wheel notch = one second", abs(pos(api, ce) - 1000) <= 40, {"position": pos(api, ce)})
    api.exec(ce + ".play(); return true;")
    wait_until(lambda: pos(api, ce) > 1100, 15, "playing")
    drag(api, x + w * 0.5, mid, x + w * 0.25, mid,
         hold=lambda: check(where + ": paused while the dot is held", api.eval(ce + ".playing") is False, {}))
    wait_until(lambda: api.eval(ce + ".playing") is True and pos(api, ce) > 1200, 15, "plays on")
    check(where + ": dragging while playing plays on from there", 1000 < pos(api, ce) < 3000, {"position": pos(api, ce)})
    api.exec(ce + ".pause(); return true;")
    idle(api, ce, bar)


def check_seek_bar(api):
    load(api, "pic.mp4")
    check_bar(api, SM, "clipMonitorSeekBar", CE, "Editing")
    if os.environ.get("RE_SCREENSHOT"):
        snap("monitor_bar.png")
    still = os.path.join(R.WORK, "still.png")
    R.write_overlay_png(still)
    api.exec(f"{CE}.loadVideo({json.dumps(still)}, false); return true;")
    settle()
    check("no bar for a still image", rect(api, SM, "clipMonitorSeekBar")[4] is False, {})
    api.exec('root.currentWorkspace = "Logging"; return true;')
    LW = "loggingWorkspaceLoader.item"
    wait_until(lambda: api.eval(f"!!({LW})") is True, 60, "logging workspace")
    settle()
    le = find(api, LW, "loggingSeekBar", "1")
    check("Logging uses the same bar", le == 1, {})
    api.exec(f"(function(){{{FIND} F({LW},'loggingSeekBar').engine.loadVideo("
             f"{json.dumps(os.path.join(R.MEDIA, 'pic.mp4'))}, false)}})(); return true;")
    wait_until(lambda: find(api, LW, "loggingSeekBar", "o.engine.duration > 0 && !o.engine.isBusy()") is True, 30, "load")
    settle()
    lce = "(function(){" + FIND + f" return F({LW},'loggingSeekBar').engine}})()"
    check_bar(api, LW, "loggingSeekBar", lce, "Logging")
    api.exec('root.currentWorkspace = "Editing"; return true;')
    settle()


SM_JS = SM + "."
TLFIND = ("function fl(it){ if(it.panning!==undefined && it.contentX!==undefined) return it;"
          " for(var i=0;i<it.children.length;i++){var r=fl(it.children[i]); if(r) return r} return null }"
          f" var f=fl({P}); ")


def marks(api, item):
    return api.eval(f"Backend.binMarks({json.dumps(item)})")


def clips(api):
    return api.eval(f"(function(){{var m={P}.clipsModel,a=[];for(var i=0;i<m.count;i++){{var c=m.get(i);"
                    "a.push({id:c.clipId,track:c.trackId,name:c.itemName,start:c.startTime,dur:c.durationSeconds,"
                    "off:c.sourceOffset,src:c.sourceItemId})}return a})()")


def new_clips(api, before):
    old = {c["id"] for c in before}
    return sorted((c for c in clips(api) if c["id"] not in old), key=lambda c: c["track"])


def button(api, name):
    x, y, w, h, _ = rect(api, SM, name)
    click(api, x + w / 2, y + h / 2)


def track_rect(api):
    return find(api, SM, "seekBarTrack", "(function(){var p=o.mapToGlobal(0,0); return [p.x,p.y,o.width,o.height]})()")


def goto_frame(api, frame, fps):
    """Click-free: ask the bar for the middle of that frame (it snaps to its start)."""
    find(api, SM, "clipMonitorSeekBar", f"o.seekTo({(frame + 0.5) * 1000 / fps})")
    idle(api)


def open_item(api, item):
    api.exec(f"var m=Backend.projectBinModel; var i=m.indexFromItemId({json.dumps(item)});"
             f"Backend.selectedProjectBinItemId={json.dumps(item)};"
             f"{SM}.openPath({json.dumps(item)}, m.data(i, ProjectBinModel.PathRole), false); return true;")
    wait_until(lambda: api.eval(f"{CE}.duration > 0 && !{CE}.isBusy()") is True, 30, "open " + item)
    settle()


def playhead(api, sec):
    api.exec(f"{E}.seek({int(round(sec * 1000))}); return true;")
    wait_until(lambda: api.eval(f"Math.abs({E}.position - {sec * 1000}) < 45 && !{E}.commitStats().inFlight") is True,
               30, "playhead")
    settle()


def undo(api):
    api.exec(f"{P}.undo(); return true;")
    settle()
    wait_until(lambda: api.eval(f"!{E}.commitStats().inFlight") is True, 30, "undo")


def timeline_point(api, sec, track):
    """Screen point of time `sec` on `track` (the track area not scrolled vertically)."""
    return api.exec(TLFIND + f"var p=f.mapToGlobal(0,0); return [p.x + {sec}*{P}.pixelsPerSecond - f.contentX,"
                    f" p.y + {P}.getTrackIndexFromId('{track}')*{P}.trackHeight - f.contentY + 45]")


def import_2997(api):
    path = os.path.join(R.WORK, "ntsc.mp4")
    subprocess.run(["ffmpeg", "-v", "error", "-y", "-f", "lavfi", "-i",
                    "testsrc2=size=640x360:rate=30000/1001:duration=4", "-c:v", "libx264", "-preset", "veryfast",
                    "-g", "30", "-bf", "2", "-pix_fmt", "yuv420p", path], check=True)
    api.exec(f"Backend.projectBinModel.addFile({json.dumps(path)}); return true;")
    wait_until(lambda: api.eval(f"Backend.projectBinModel.itemIdForPath({json.dumps(path)})") != "", 30, "import")
    item = api.eval(f"Backend.projectBinModel.itemIdForPath({json.dumps(path)})")
    wait_until(lambda: "29.97" in str(api.eval(f"Backend.projectBinModel.getItemMetadata({json.dumps(item)}).frameRate")),
               60, "metadata")
    return item


def check_minimum_height(api):
    # a tiny Project Monitor picture: the top row goes to its lowest
    api.exec("editingWorkspaceLoader.item.fitProjectMonitorTo(160, 90); return true;")
    settle()
    check("the top row is at its lowest", api.eval(f"{SM}.height") == 300, {"height": api.eval(f"{SM}.height")})
    mon = api.eval(f"(function(){{var p={SM}.mapToGlobal(0,0); return [p.x,p.y,{SM}.width,{SM}.height]}})()")
    parts = {n: rect(api, SM, n) for n in ("clipMonitorSurround", "clipMonitorSeekBar", "markInButton", "insertAtPlayheadButton")}
    check("lowest monitor: picture, bar and mark buttons all inside",
          parts["clipMonitorSurround"][3] >= 50
          and all(r[1] >= mon[1] and r[1] + r[3] <= mon[1] + mon[3] + 1 for r in parts.values()),
          {"monitor": mon, "parts": parts})
    if os.environ.get("RE_SCREENSHOT"):
        snap("monitor_min.png")
    api.exec("editingWorkspaceLoader.item.fitProjectMonitorTo(619, 348); return true;")
    settle()


def check_in_out(api, path):
    item = "item_pic.mp4"
    ntsc = import_2997(api)
    api.exec("root.saveProject(); return true;")
    settle()
    wait_until(lambda: api.eval("root.hasUnsavedChanges()") is False, 30, "saved")
    saved = open(path).read()
    tl = api.eval(f"{P}.serializeTimelineState()")
    open_item(api, item)

    goto_frame(api, 25, 25)
    xd("key", "i")
    settle()
    goto_frame(api, 49, 25)
    xd("key", "o")
    settle()
    check("I and O mark the shown frames", marks(api, item) == [25, 49], {"marks": marks(api, item)})
    check("the range and its length are shown (Out included: 25 frames)",
          find(api, SM, "seekBarRange", "o.visible") is True
          and find(api, SM, "clipMonitorSelection", "o.text") == "In-Out 00:00:01:00",
          {"text": find(api, SM, "clipMonitorSelection", "o.text")})
    xd("key", "alt+x")
    settle()
    check("Alt+X clears both", marks(api, item) == [-1, -1], {"marks": marks(api, item)})
    goto_frame(api, 40, 25)
    button(api, "markInButton")
    goto_frame(api, 20, 25)
    button(api, "markOutButton")
    check("Out before In clears In", marks(api, item) == [-1, 20], {"marks": marks(api, item)})
    goto_frame(api, 60, 25)
    button(api, "markInButton")
    check("In after Out clears Out", marks(api, item) == [60, -1], {"marks": marks(api, item)})
    button(api, "clearMarksButton")
    goto_frame(api, 25, 25)
    button(api, "markInButton")
    goto_frame(api, 74, 25)
    button(api, "markOutButton")
    if os.environ.get("RE_SCREENSHOT"):
        snap("monitor_marks.png")
    x, y, w, h = track_rect(api)
    ix, iy, iw, ih, _ = rect(api, SM, "seekBarIn")
    drag(api, ix + iw / 2, iy + 2, x + w * 0.1, iy + 2)
    idle(api)
    ox, oy, ow, oh, _ = rect(api, SM, "seekBarOut")
    drag(api, ox + ow / 2, oy + 2, x + w * 0.9, oy + 2)
    idle(api)
    m = marks(api, item)
    check("the handles move In and Out", abs(m[0] - 10) <= 1 and abs(m[1] - 89) <= 1, {"marks": m})
    open_item(api, "item_bars.mp4")
    check("every bin item has its own pair", marks(api, "item_bars.mp4") == [-1, -1], {})
    open_item(api, item)
    check("and it is remembered", marks(api, item) == m, {"marks": marks(api, item)})
    check("marking is no edit: not unsaved, no undo step, timeline and file unchanged",
          api.eval("root.hasUnsavedChanges()") is False and open(path).read() == saved
          and api.eval(f"{P}.serializeTimelineState()") == tl and T.labels(api) == [[], []],
          {"labels": T.labels(api)})

    # ---- Insert at playhead, exact source range
    api.exec(f"Backend.setBinMarks({json.dumps(item)}, 25, 49); return true;")
    playhead(api, 2.0)
    before = clips(api)
    button(api, "insertAtPlayheadButton")
    check("occupied place: refused with a notice, nothing changes",
          clips(api) == before and "No room" in api.eval(f"{P}.lastNotice"), {"notice": api.eval(f"{P}.lastNotice")})
    # with Push on the clips behind the playhead make room (one undo step)
    api.exec(f"{P}.setPushMode('all'); {P}.setPushEnabled(true); return true;")
    playhead(api, 0.0)
    before, base = clips(api), T.labels(api)[0]
    starts = lambda: json.loads(api.eval(f"JSON.stringify({P}.clipsArray().map(function(c) {{ return [c.clipId, c.startTime] }}))"))
    was = dict(starts())
    button(api, "insertAtPlayheadButton")
    now = dict(starts())
    check("Push on: inserted at 0, every other clip exactly one second later, one undo step",
          len(now) > len(was) and all(abs(now[k] - was[k] - 1.0) < 1e-6 for k in was)
          and all(v == 0 for k, v in now.items() if k not in was) and T.labels(api)[0] == base + ["Add clip"],
          {"was": was, "now": now, "labels": T.labels(api)[0]})
    undo(api)
    check("undo puts all of them back", dict(starts()) == was, {"now": dict(starts())})
    api.exec(f"{P}.setPushEnabled(false); return true;")
    # an empty video track, active: there is room
    r = api.tool("add_track", {"type": "video"})
    settle()
    api.exec(f"{P}.setActiveTrack('V2'); return true;")
    playhead(api, 2.0)
    before, base = clips(api), T.labels(api)[0]
    button(api, "insertAtPlayheadButton")
    n = new_clips(api, before)
    check("25 fps: inserted at the playhead, offset and length exact, last frame included",
          [(c["track"], c["start"], c["off"], c["dur"]) for c in n] == [("V2", 2.0, 1.0, 1.0)], {"new": n})
    check("one undo step", T.labels(api)[0] == base + ["Add clip"], {"labels": T.labels(api), "added": r.get("ok")})
    undo(api)

    open_item(api, "item_pic_a.mp4")
    goto_frame(api, 10, 25)
    xd("key", "i")
    settle()
    before = clips(api)
    button(api, "insertAtPlayheadButton")
    n = new_clips(api, before)
    check("only In set: to the end, with the linked audio",
          [(c["track"], c["off"], round(c["dur"], 6)) for c in n] == [("A1", 0.4, 3.6), ("V2", 0.4, 3.6)], {"new": n})
    undo(api)

    fps = 30000 / 1001
    open_item(api, ntsc)
    goto_frame(api, 30, fps)
    xd("key", "i")
    settle()
    goto_frame(api, 89, fps)
    xd("key", "o")
    settle()
    before = clips(api)
    button(api, "insertAtPlayheadButton")
    n = new_clips(api, before)
    check("29.97 fps: marks are source frames", marks(api, ntsc) == [30, 89], {"marks": marks(api, ntsc)})
    check("29.97 fps: offset and length exact", len(n) >= 1 and abs(n[-1]["off"] - 30 / fps) < 1e-9
          and abs(n[-1]["dur"] - 60 / fps) < 1e-9, {"new": n})
    undo(api)

    api.exec(f"{P}.setActiveTrack('V1'); return true;")
    before = clips(api)
    api.exec(f"{P}.lastNotice = ''; return true;")
    vx, vy, vw, vh, _ = rect(api, SM, "clipMonitorSurround")
    api.exec(TLFIND + f"f.contentX = 0; f.contentY = {P}.trackHeight; return true;")   # A1 in view
    settle()
    tx, ty = timeline_point(api, 3.0, "A1")
    drag(api, vx + vw / 2, vy + vh / 2, tx, ty)
    check("picture dropped where it cannot go: refused with a notice",
          clips(api) == before and "Cannot insert" in api.eval(f"{P}.lastNotice"), {"notice": api.eval(f"{P}.lastNotice")})
    api.exec(TLFIND + "f.contentY = 0; return true;")

    # ---- drag the picture onto V1
    open_item(api, item)
    api.exec(f"Backend.setBinMarks({json.dumps(item)}, 25, 74); return true;")
    api.exec(TLFIND + "f.contentX = 0; return true;")
    settle()
    vx, vy, vw, vh, _ = rect(api, SM, "clipMonitorSurround")
    before = clips(api)
    tx, ty = timeline_point(api, 12.0, "V1")
    drag(api, vx + vw / 2, vy + vh / 2, tx, ty)
    n = new_clips(api, before)
    check("picture dragged to V1: the marked part",
          len(n) == 1 and n[0]["track"] == "V1" and abs(n[0]["start"] - 12.0) < 0.1
          and n[0]["off"] == 1.0 and n[0]["dur"] == 2.0, {"new": n})
    undo(api)

    # ---- a bin drag still places the whole clip
    row = api.eval("(function(){function G(o){if(!o)return null; if(o.itemId===%s && o.itemName!==undefined) return o;"
                   "var c=o.children||[]; for(var i=0;i<c.length;i++){var r=G(c[i]); if(r) return r} return null}"
                   " var d=G(editingWorkspaceLoader.item); if(!d) return null; var p=d.mapToGlobal(0,0);"
                   " return [p.x+80,p.y+d.height/2]})()" % json.dumps(item))
    before = clips(api)
    tx, ty = timeline_point(api, 12.0, "V1")
    drag(api, row[0], row[1], tx, ty)
    n = new_clips(api, before)
    check("bin drag with marks set: the whole clip, as before",
          len(n) == 1 and n[0]["off"] == 0 and n[0]["dur"] == 4.0, {"new": n, "row": row})
    undo(api)


def main():
    api, t_end = None, time.time() + 90
    while api is None:
        try:
            api = GcsApi(timeout=90)
        except (FileNotFoundError, ConnectionRefusedError):
            if time.time() > t_end:
                raise
            time.sleep(0.5)
    wait_until(lambda: api.eval(f"!!(editingWorkspaceLoader.item && {P})") is True, 60, "workspace")
    path = T.load_fixture(api, "cm")[0]
    check_seek_bar(api)
    check_in_out(api, path)
    check_minimum_height(api)
    print("\nRESULT:", "PASS" if not R.fails else "FAIL " + ", ".join(R.fails))
    return 1 if R.fails else 0


if __name__ == "__main__":
    sys.exit(main())
