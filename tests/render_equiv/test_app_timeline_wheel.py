#!/usr/bin/env python3
"""The mouse wheel (real X events) and two fingers on a touchpad over every part of the timeline scrolls it:
the tool row, the ruler and its left corner, the track headers, the tracks, in
Editing and Effects; on the Colour tab the pictures and the small timeline.
Run through tests/render_equiv/run_app.sh (RE_TEST_SCRIPT).
"""
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from clip_common import GcsApi, R, T  # noqa: E402
from gcs_api import settle  # noqa: E402
from test_app_grade_keyframes import CL, E, inside, point, ready, xdo  # noqa: E402

check, wait_until, P = R.check, R.wait_until, R.P
F = inside(P, "tracksFlickable")


def main():
    import faulthandler; faulthandler.dump_traceback_later(75, exit=True)
    api = GcsApi(timeout=60)
    wait_until(lambda: api.eval(f"!!(editingWorkspaceLoader.item && {P})") is True, 60, "workspace")
    T.load_fixture(api, "wheel")
    ready(api)

    # no plain WheelHandler: that one does not hear a touchpad
    ui = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "src", "ui")
    plain = [f for d, _, fs in os.walk(ui) for f in fs if f.endswith(".qml") and f != "ScrollWheel.qml"
             and re.search(r"\bWheelHandler\s*\{", open(os.path.join(d, f), encoding="utf-8").read())]
    check("every part that scrolls hears the touchpad too (ScrollWheel, not WheelHandler)", plain == [], {"files": plain})
    pad = False

    def wheel(js, button, fx, fy, n=2, key=None):
        x, y = point(api, js, fx, fy)
        if pad:                         # the same way in eighths of a notch
            api.touchpad(x, y, dy=-15 if button == 5 else 15, n=8 * n, ctrl=key == "ctrl")
            settle()
            return
        xdo("mousemove", x, y)          # (--sync would wait for ever when it is there already)
        if key:
            xdo("keydown", key)
        xdo("click", "--repeat", n, "--delay", 30, button)
        if key:
            xdo("keyup", key)
        settle()

    for ws, pad in (("Editing", False), ("Editing", True), ("Effects", False), ("Effects", True)):
        by = "touchpad" if pad else "wheel"
        api.exec(f"root.currentWorkspace = '{ws}'; return true;"); ready(api)
        api.exec(f"{P}.pixelsPerSecond = 250; {P}.setTrackHeight(30); return true;"); settle()
        at = lambda: api.eval(F + ".contentX")  # noqa: E731
        for what, name, fx, fy in (("tool row", "timelineToolbar", 0.5, 0.5), ("ruler", "timelineRuler", 0.5, 0.5), ("left corner of the ruler", "timelineRuler", 0.02, 0.5),
                                   ("track headers", "trackHeaders", 0.5, 0.95), ("tracks", "tracksFlickable", 0.5, 0.95)):
            api.exec(f"{F}.contentX = 0; return true;"); settle()
            wheel(inside(P, name), 5, fx, fy)
            down = at()
            wheel(inside(P, name), 4, fx, fy, 1)
            check(f"{ws}, {by} over the {what}: scrolls there and back", down == 480 and at() == 240, {"down": down, "up": at(), "tracks": api.eval(f"[{F}.contentHeight, {F}.height, {F}.contentWidth, {F}.width]")})
        pps = api.eval(f"{P}.pixelsPerSecond")
        wheel(inside(P, "timelineToolbar"), 5, 0.5, 0.5, 1, "ctrl")
        check(f"{ws}, {by} with Ctrl: one step of zoom for a notch", abs(api.eval(f"{P}.pixelsPerSecond") - pps / 1.25) < 0.01, {})
        # more tracks than there is room for: the headers go up and down
        api.exec(f"{P}.setTrackHeight(200); {F}.contentX = 0; return true;"); settle()
        if api.eval(f"{F}.contentHeight > {F}.height"):
            wheel(inside(P, "trackHeaders"), 5, 0.5, 0.5, 1)
            check(f"{ws}, {by}, tracks out of sight: the headers scroll up and down", api.eval(F + ".contentY") > 0 and at() == 0, {"y": api.eval(F + ".contentY")})
        api.exec(f"{P}.setTrackHeight(60); {F}.contentY = 0; return true;"); settle()

    # two fingers sideways, never quite straight
    pad = False
    api.exec(f"{P}.pixelsPerSecond = 250; {F}.contentX = 0; return true;"); settle()
    x, y = point(api, inside(P, "timelineRuler"), 0.5, 0.5)
    api.touchpad(x, y, dx=-20, dy=3, n=6); settle()
    check("two fingers sideways scroll sideways", api.eval(F + ".contentX") == 240, {"x": api.eval(F + ".contentX")})

    # while it plays the view follows the playhead: scrolled away by hand it stays there
    api.exec(f"root.currentWorkspace = 'Editing'; {P}.pixelsPerSecond = 100; {F}.contentX = 0; {E}.seek(0); return true;"); ready(api)
    api.exec(f"{E}.play(); return true;")
    wait_until(lambda: api.eval(f"{E}.position") > 200, 20, "playback")
    x, y = point(api, inside(P, "timelineRuler"), 0.5, 0.5)
    xdo("mousemove", x, y); xdo("click", "--repeat", 8, "--delay", 30, 5)
    p0 = api.eval(f"{E}.position")
    wait_until(lambda: api.eval(f"{E}.position") > p0 + 400, 20, "playback")
    check("during playback the ruler scrolls and the view does not jump back", api.eval(F + ".contentX") == 1920, {"x": api.eval(F + ".contentX")})
    api.exec(f"{E}.pause(); return true;"); ready(api)

    api.exec("root.currentWorkspace = 'Colour'; return true;"); ready(api)
    strip = inside(CL, "thumbStrip")
    # few clips: a narrow strip has something to scroll
    api.exec(f"var s = {strip}; s.anchors.rightMargin = s.width - 200; return true;"); settle()
    for what, js, pad in ((w, j, p) for p in (False, True) for w, j in (("pictures", strip), ("small timeline", inside(CL, "miniTimeline")))):
        api.exec(f"{strip}.contentX = 0; return true;"); settle()
        pos = api.eval("editingWorkspaceLoader.item.timelineEngine ? editingWorkspaceLoader.item.timelineEngine.position : 0")
        wheel(js, 5, 0.3, 0.5, 1)
        x = api.eval(strip + ".contentX")
        check(f"Colour, {'touchpad' if pad else 'wheel'} over the {what}: the pictures scroll, the playhead stays", x > 0
              and pos == api.eval("editingWorkspaceLoader.item.timelineEngine ? editingWorkspaceLoader.item.timelineEngine.position : 0"), {"x": x})
    print("PASS" if not R.fails else "FAIL: " + ", ".join(R.fails), flush=True)
    return 0 if not R.fails else 1


if __name__ == "__main__":
    sys.exit(main())
