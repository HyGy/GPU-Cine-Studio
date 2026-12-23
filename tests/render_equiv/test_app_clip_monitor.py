#!/usr/bin/env python3
"""Editing Clip Monitor: playback bar (also on Logging), In / Out, to the timeline.

  1  bar: click, drag (also while playing), wheel, no seek left hanging, hidden for images, Logging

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
    T.load_fixture(api, "cm")
    check_seek_bar(api)
    print("\nRESULT:", "PASS" if not R.fails else "FAIL " + ", ".join(R.fails))
    return 1 if R.fails else 0


if __name__ == "__main__":
    sys.exit(main())
