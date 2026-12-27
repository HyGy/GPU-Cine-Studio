#!/usr/bin/env python3
"""Push: the toolbar button and its modes, Paste and the Project Bin drag.

  1  button, drop-down, P key; state and mode are remembered
  2  paste: refused with Push off; "whole timeline" and "next clip only"
  3  one undo step, exact state back
  4  bin drag: unchanged with Push off; both modes place and move, with the
     shift shown; inside a clip refused

Run through tests/render_equiv/run_app.sh (RE_TEST_SCRIPT).
"""
import json
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from clip_common import *  # noqa: F401,F403
import clip_common as C

CB = f"{P}.clipboard"


def find_js(pred):
    return ("(function(){function F(o){if(!o)return null; if(" + pred + ")return o; var c=o.children||[];"
            "for(var i=0;i<c.length;i++){var r=F(c[i]);if(r)return r} return null} return F(root.contentItem)})()")


AREA = find_js("o.objectName==='timelineDropArea'")


MODEBUTTON = find_js("o.objectName==='pushModeButton'")


def starts(api):
    return {k: round(v[1], 3) for k, v in layout(api).items()}


def check_controls(api):
    b = find_js("o.objectName==='pushButton'")
    check("off by default", api.eval(f"[{P}.pushEnabled, {P}.pushMode, {b}.text]") == [False, "all", "Push: OFF"], {})
    api.exec("root.requestActivate(); return true;")
    xdo("key", "p")
    wait_until(lambda: api.eval(f"{P}.pushEnabled") is True, 10, "P")
    check("P switches it on, remembered", api.eval(f"[{b}.text, String(Backend.getSetting('editing/push','off'))]") == ["Push: ON", "on"], {})
    mb = api.eval(f"(function(){{var it={MODEBUTTON}; var p=it.mapToGlobal(it.width/2,it.height/2); return [Math.round(p.x),Math.round(p.y)]}})()")
    xdo("mousemove", "--sync", mb[0], mb[1])
    xdo("click", 1)
    settle()
    snap("push_menu.png")
    xdo("key", "Down")
    xdo("key", "Down")
    xdo("key", "Return")
    settle()
    check("drop-down picks Next clip only, remembered",
          api.eval(f"[{P}.pushMode, String(Backend.getSetting('editing/pushMode','all'))]") == ["next", "next"],
          {"mode": api.eval(f"{P}.pushMode")})


def paste_c3(api):
    """c3 (3 s, with its audio) pasted at 6 s: V1 has 1 s free there."""
    api.exec(f"{P}.selectOnly('c3'); {P}.setActiveTrack('V1'); {CB}.copy(); return true;")
    seek(api, 6.0)
    clear_notice(api)
    api.exec(f"{CB}.run('paste'); return true;")
    idle(api)


def check_paste(api):
    base, n = state(api), undo_count(api)
    api.exec(f"{P}.setPushEnabled(false); return true;")
    paste_c3(api)
    check("Push off: refused, nothing changed", state(api) == base and "turn on Push" in notice(api), {"notice": notice(api)})
    for mode, want in (("all", {"a1": 0, "a2": 3, "c3": 9, "c4": 9, "k1": 10, "t1": 1, "m1": 0}),
                       ("next", {"a1": 0, "a2": 3, "c3": 9, "c4": 9, "k1": 8, "t1": 1, "m1": 0})):
        api.exec(f"{P}.setPushEnabled(true); {P}.setPushMode({J(mode)}); return true;")
        paste_c3(api)
        got = starts(api)
        new = sorted(round(v, 3) for k, v in got.items() if k not in want)
        check(mode + ": what moves", {k: got[k] for k in want} == want and new == [6.0, 6.0],
              {"got": got, "notice": notice(api)})
        check(mode + ": one undo step", undo_count(api) == n + 1 and undo_label(api) == "Paste clip", {})
        call(api, "undo()")
        idle(api)
        check(mode + ": undo gives the exact old state", state(api) == base, {})
    api.exec(f"{P}.setPushMode('next'); return true;")
    api.exec(f"{P}.selectOnly('a1'); {P}.toggleSelection('a2'); {P}.selectedClipId='a1'; {CB}.copy(); return true;")
    seek(api, 1.0)
    clear_notice(api)
    api.exec(f"{CB}.run('paste'); return true;")
    check("inside a clip: refused with Push on too", state(api) == base and "split the clip first" in notice(api), {"notice": notice(api)})


def bin_point(api, name):
    pred = f"o.text==={J(name)} && o.visible && o.width>0 && o.mapToGlobal(0,0).x<300"
    return api.eval(f"(function(){{var it={find_js(pred)}; var p=it.mapToGlobal(10,it.height/2); return [Math.round(p.x),Math.round(p.y)]}})()")


def hover(api, start, name, seconds, row_clip="c3"):
    """Drag bin item `name` until the clip's left edge is at `seconds` on the
    row of row_clip; the mouse button stays down. -> [valid, start, label]"""
    pps = api.eval(f"{P}.pixelsPerSecond")
    at = clip_point(api, row_clip, 0.0, 0.5)
    zero = at[0] - clip(api, row_clip)["startTime"] * pps
    xdo("mousemove", "--sync", start[0], start[1])
    api.exec(f"{AREA}.lastDragX = -100000; return true;")     # (not the place of the drag before)
    xdo("mousedown", 1)
    goal = [int(zero + seconds * pps), at[1]]
    for i in range(1, 9):
        xdo("mousemove", "--sync", int(start[0] + (goal[0] - start[0]) * i / 8), int(start[1] + (goal[1] - start[1]) * i / 8))
    # The drag's hot spot is not the pointer: correct by what the drop area saw,
    # until it is there (a move may still be on its way when the place is read).
    x, end = goal[0], time.time() + 10
    while True:
        settle()
        seen = api.eval(f"({AREA}.lastDragX - {AREA}.headerWidth) / {pps}")
        off = int(round((seconds - seen) * pps))
        if off == 0:
            hover.pointer = [x, goal[1]]
            break
        if time.time() > end:
            raise TimeoutError(f"the drag is at {seen:.3f} s, wanted {seconds:.3f} s")
        time.sleep(0.1)
        if api.eval(f"({AREA}.lastDragX - {AREA}.headerWidth) / {pps}") != seen:
            continue        # still moving
        if seen < -1000:
            continue        # not over the timeline yet
        x += off
        xdo("mousemove", "--sync", x, goal[1])
    settle()
    return api.eval(f"(function(){{var a={AREA}; return [a.showPreview && a.previewIsValid, a.previewX / {pps}, a.pushLabel]}})()")


def release(api):
    xdo("mouseup", 1)
    idle(api)


def check_bin(api):
    base, n = state(api), undo_count(api)
    start = bin_point(api, "bars.mp4")
    api.exec(f"{P}.setPushEnabled(false); return true;")
    off = hover(api, start, "bars.mp4", 6.05)
    release(api)
    after_off = state(api)
    check("Push off: the drag behaves as before (no push plan)", off[2] == "" and (after_off == base) == (off[0] is False),
          {"hover": off, "changed": after_off != base})
    while undo_count(api) > n:
        call(api, "undo()")
        idle(api)
    for mode, want in (("all", {"c3": 10, "c4": 10, "k1": 11, "a2": 3}), ("next", {"c3": 10, "c4": 10, "k1": 8, "a2": 3})):
        api.exec(f"{P}.setPushEnabled(true); {P}.setPushMode({J(mode)}); return true;")
        got = hover(api, start, "bars.mp4", 6.05)
        if mode == "all":
            snap("push_bin_drag.png")
        release(api)
        s = starts(api)
        new = [v for k, v in s.items() if k.startswith("clip_")]
        check(mode + ": bin drop snaps to the clip edge and pushes, shift shown",
              got[0] is True and abs(got[1] - 6.0) < 1e-6 and got[2] == "+00:00:03:00" and new == [6.0]
              and {k: s[k] for k in want} == want and undo_count(api) == n + 1 and undo_label(api) == "Add clip",
              {"hover": got, "starts": s, "steps": undo_count(api) - n})
        call(api, "undo()")
        idle(api)
        check(mode + ": undo gives the exact old state", state(api) == base, {})
    api.exec(f"{P}.setPushMode('all'); return true;")
    got = hover(api, start, "bars.mp4", 2.0)
    release(api)
    check("bin drag inside a clip: as before, refused unless the old rule finds a place",
          got[2] == "", {"hover": got})
    while undo_count(api) > n:
        call(api, "undo()")
        idle(api)


def main():
    api = C.connect()
    load(api, "push")
    api.exec(f"{P}.setTrackHeight(50); return true;")
    idle(api)
    check_controls(api)
    check_paste(api)
    check_bin(api)
    api.exec(f"{P}.setPushEnabled(true); {P}.setPushMode('next'); return true;")
    load(api, "push2")
    check("kept when another project is opened", api.eval(f"[{P}.pushEnabled, {P}.pushMode]") == [True, "next"], {})
    api.exec(f"{P}.setPushEnabled(false); {P}.setPushMode('all'); return true;")
    return finish()


if __name__ == "__main__":
    sys.exit(main())
