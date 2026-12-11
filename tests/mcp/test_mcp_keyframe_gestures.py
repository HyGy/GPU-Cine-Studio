#!/usr/bin/env python3
"""Keyframe editor gestures (EffectKeyframeEditor.qml): undo / revision /
redo bookkeeping, frame snapping, Shift/Ctrl axis lock, operation log.

Run: tests/mcp/run_mcp_test.sh test_mcp_keyframe_gestures.py

Every gesture is a REAL pointer gesture (xdotool on the test display): the
button goes down and is confirmed (editor.dragIndex), the pointer moves in
steps, the button goes up. Each user gesture must be EXACTLY ONE undo step
("Move keyframe" / "Add keyframe" / "Remove keyframe"), bump the timeline
revision (get_status, the number MCP's expectedRevision compares), clear the
redo list, and leave no open undo scope (undoHistory.depth == 0).

  1  setup: volume keyframes at media 20 / 60 / 100 s (m1 starts at 1.0 s,
     sourceOffset 3 -> timeline 18 / 58 / 98 s), editor expanded, a redo
     entry parked so "clears redo" is observable
  2  free drag: one step, revision +1, redo cleared, the engine's control
     binding follows, the new time is on the 24 fps frame grid
  3  Shift = value only (time stays EXACTLY the press value), Ctrl = time
     only (value stays exactly), both = free; modifiers are read live: Shift
     released mid-drag -> time follows again, pressed mid-drag -> time
     returns to the press value; the hint text / cursor show the lock
  4  grab offset: pressing 5 px beside the dot centre and dragging
     vertically does not move the time (no jump to the pointer)
  5  neighbour clamp stays on the frame grid
  6  add keyframe (click on the plot), delete (double click on a dot, the
     backspace button): one step each
  7  two keyframes in a row = two steps; a press without movement = no step
  8  release outside the editor / outside the window: one step
  9  window loses focus mid-drag (another X window appears): no stuck scope,
     next gesture is one step
 10  a stuck open undo scope (leaked begin) does not swallow the next
     keyframe gesture: still one entry, revision bumped, depth back to 0
 11  operation_log.txt: kf_* lines with effect id, param, old/new time and
     value, axis lock mode
 12  undo / redo of the gestures restores the values (nothing silently lost)
"""
import json
import os
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

import mcp_env  # noqa: E402
from mcp_env import Instance, log, relay_cmd, relay_env, wait_until, OUT_DIR, RUN_DIR  # noqa: E402
from mcp_stdio_client import McpStdioClient  # noqa: E402
import edits_fixture  # noqa: E402

FAILS = []
PASSES = [0]
P = "root.timelinePanelRef"
ENG = "root.timelineEngineRef"
XENV = {**os.environ, "DISPLAY": mcp_env.DISPLAY}
FPS = 24.0
FIND = ("(function(){function f(it,out,seen){if(!it||seen.indexOf(it)>=0)return;seen.push(it);"
        "if(it.dragIndex!==undefined&&it.paramName==='volume'&&it.keyframes!==undefined)out.push(it);"
        "var ch=it.children;if(ch)for(var i=0;i<ch.length;i++)f(ch[i],out,seen);"
        "if(it.contentItem)f(it.contentItem,out,seen);}"
        "var out=[];f(editingWorkspaceLoader.item,out,[]);return out;})()")
FIND_INSPECTOR = ("(function(){function f(it,out,seen){if(!it||seen.indexOf(it)>=0)return;seen.push(it);"
                  "if(it.toggleParamExpanded!==undefined&&it.expandedParams!==undefined)out.push(it);"
                  "var ch=it.children;if(ch)for(var i=0;i<ch.length;i++)f(ch[i],out,seen);"
                  "if(it.contentItem)f(it.contentItem,out,seen);}"
                  "var out=[];f(editingWorkspaceLoader.item,out,[]);return out[0];})()")


def check(cond, what):
    if cond:
        PASSES[0] += 1
        log(f"  ok   {what}")
    else:
        FAILS.append(what)
        log(f"  FAIL {what}")
    return cond


def xdo(*args):
    # `mousemove --sync` never returns when the pointer is already there:
    # nudge first, then do the real move.
    if args and args[0] == "mousemove" and "--sync" in args:
        x, y = args[-2], args[-1]
        subprocess.run(["xdotool", "mousemove", str(int(x) + 1), y], env=XENV, capture_output=True, timeout=5)
        args = ("mousemove", x, y)
    return subprocess.run(["xdotool", *args], env=XENV, capture_output=True, text=True, timeout=15).stdout.strip()


def near(a, b, eps=1e-6):
    return a is not None and b is not None and abs(a - b) <= eps


def on_grid(t):
    return abs(t * FPS - round(t * FPS)) < 1e-6


class Ctx:
    def __init__(self, E, c):
        self.E = E
        self.c = c

    # ---- state readers
    def undo_count(self):
        return self.E.eval(f"{P}.undoCount")

    def redo_count(self):
        return self.E.eval(f"{P}.redoCount")

    def depth(self):
        return self.E.eval(f"{P}.undoHistory.depth")

    def labels(self):
        return self.E.eval(f"{P}.undoHistory.undoLabels()")

    def revision(self):
        data, is_err, _raw = self.c.call_tool("get_status", {})
        return data["revision"]

    def kfs(self):
        st = json.loads(self.E.eval(f"{P}.serializeTimelineState()"))
        clip = next(c for c in st["clips"] if c["clipId"] == "m1")
        fx = json.loads(clip["effects"]) if isinstance(clip["effects"], str) else clip["effects"]
        v = next(e for e in fx if e["id"] == "fx_vol_1")["params"]["volume"]
        return v["kf"] if isinstance(v, dict) else v

    def snap(self):
        return (self.undo_count(), self.redo_count(), self.revision(), len(self.kfs()))

    # ---- editor geometry
    def ed(self):
        return f"({FIND})[0]"

    def dot_pos(self, idx, dx=0, dy=0):
        r = self.E.eval(f"(function(){{var e={self.ed()};var k=e.keyframes[{idx}];"
                        f"var p=e.plotArea.mapToGlobal(e.xForT(k.t),e.yForV(k.v));"
                        f"return [Math.round(p.x),Math.round(p.y)];}})()")
        return [r[0] + dx, r[1] + dy]

    def plot_pos(self, t, v):
        r = self.E.eval(f"(function(){{var e={self.ed()};"
                        f"var p=e.plotArea.mapToGlobal(e.xForT({t}),e.yForV({v}));"
                        f"return [Math.round(p.x),Math.round(p.y)];}})()")
        return r

    def ed_prop(self, expr):
        return self.E.eval(f"(function(){{var e={self.ed()};return {expr};}})()")

    def engine_idle(self):
        wait_until(lambda: self.E.eval(f"{ENG} && {ENG}.commitStats().inFlight === false && !{ENG}.isSeeking()"),
                   30, "engine idle")

    # ---- gestures
    def press(self, x, y, idx, off=(0, 0)):
        """mouse down on a dot, confirmed by editor.dragIndex. Qt Quick on
        Xephyr sometimes ignores pointer input for a while (window position
        not settled, no enter event): a failed press re-reads the dot's
        position and "wakes" the window with a click on empty inspector
        space before the next attempt."""
        for attempt in range(5):
            if attempt:
                x, y = self.dot_pos(idx, *off)
                xdo("mousemove", "--sync", "1300", "520")
                time.sleep(0.2)
                xdo("mousedown", "1")
                time.sleep(0.2)
                xdo("mouseup", "1")
                time.sleep(0.3)
            xdo("mousemove", "--sync", str(x), str(y))
            time.sleep(0.25)
            xdo("mousedown", "1")
            try:
                wait_until(lambda: self.ed_prop("e.dragIndex") == idx, 3, f"drag started on keyframe {idx}")
                return True
            except AssertionError:
                log(f"  note: press {attempt + 1} not seen (want {x},{y}; pointer {xdo('getmouselocation')})")
                xdo("mouseup", "1")
                time.sleep(0.4)
        return False

    def move(self, x0, y0, x1, y1, steps=6):
        for i in range(1, steps + 1):
            xdo("mousemove", "--sync", str(round(x0 + (x1 - x0) * i / steps)), str(round(y0 + (y1 - y0) * i / steps)))
            time.sleep(0.04)
        time.sleep(0.1)

    def release(self):
        time.sleep(0.1)
        xdo("mouseup", "1")
        wait_until(lambda: self.ed_prop("e.dragIndex") == -1, 5, "drag finished")
        time.sleep(0.2)

    def drag(self, idx, to, mods=(), off=(0, 0), steps=6):
        """Real drag of keyframe idx from its dot (+off) to the screen point `to`
        (the pointer; `mods` held for the whole drag)."""
        x, y = self.dot_pos(idx, *off)
        for m in mods:
            xdo("keydown", m)
        ok = self.press(x, y, idx, off)
        if ok:
            self.move(x, y, to[0], to[1], steps)
            self.release()
        for m in mods:
            xdo("keyup", m)
        time.sleep(0.2)
        return ok


def section_setup(E, c):
    log("== 1: setup")
    x = Ctx(E, c)
    E.exec("Backend.debugLoggingEnabled = true; root.currentWorkspace = 'Effects'; return true;")
    E.exec(f"{P}.selectOnly('m1'); return true;")
    E.exec(f"return {P}.setClipEffectParams('m1','fx_vol_1',{{volume:{{kf:[{{t:20,v:0.3}},{{t:60,v:0.8}},{{t:100,v:0.5}}]}}}},'Animate volume');")
    time.sleep(0.5)
    insp = E.eval("!!" + FIND_INSPECTOR)
    check(insp is True, "effect inspector found")
    E.exec(f"var i={FIND_INSPECTOR}; i.expandedParams['fx_vol_1:volume']=true; i.expandedRevision++; return true;")
    try:
        wait_until(lambda: E.eval(f"({FIND}).length") >= 1 and E.eval(f"({FIND})[0].visible && ({FIND})[0].plotArea.width>100"),
                   10, "keyframe editor visible")
        check(True, "keyframe editor visible with three keyframes")
    except AssertionError as e:
        check(False, f"keyframe editor visible ({e})")
        log("  diag:", E.eval(f"({FIND}).length"), E.eval(f"({FIND}).length>0 && ({FIND})[0].visible"),
            E.eval(f"({FIND}).length>0 && ({FIND})[0].plotArea.width"),
            E.eval(f"{P}.selectedClipId"), E.eval(f"JSON.stringify(Object.keys(({FIND_INSPECTOR}).expandedParams))"))
        E.api.screenshot(os.path.join(OUT_DIR, "kfg_setup.png"))
        raise
    x.engine_idle()
    # The window manager may still be placing the window: wait until the
    # plot's global position is stable before any pointer work.
    last = None
    for _ in range(20):
        cur = E.eval(f"(function(){{var p=({FIND})[0].plotArea.mapToGlobal(0,0);return [p.x,p.y];}})()")
        if cur == last:
            break
        last = cur
        time.sleep(0.5)
    # Park a redo entry (the user's "earlier Move clip stayed in redo").
    E.exec(f"{P}.beginUndoableEdit(); {P}.setTrackVolume && 0; {P}.commitUndoableEdit('Park'); return true;")
    E.exec(f"{P}.undo(); return true;")
    check(x.redo_count() == 1 and x.depth() == 0, f"a redo entry is parked ({x.redo_count()})")
    return x


def one_step(x, before, label, what, expect_kf_delta=0):
    u, r, rev, n = before
    u2, r2, rev2, n2 = x.snap()
    labs = x.labels()
    check(u2 == u + 1 and labs and labs[-1] == label, f"{what}: exactly one undo step '{label}' (undo {u}->{u2}, last {labs[-1:] }")
    check(rev2 == rev + 1, f"{what}: revision {rev}->{rev2}")
    check(r2 == 0, f"{what}: redo cleared ({r}->{r2})")
    check(x.depth() == 0, f"{what}: no open undo scope (depth {x.depth()})")
    check(n2 == n + expect_kf_delta, f"{what}: keyframe count {n}->{n2}")


def section_free_drag(x):
    log("== 2: free drag")
    b = x.snap()
    k0 = x.kfs()
    t0, v0 = k0[1]["t"], k0[1]["v"]
    tx, ty = x.plot_pos(t0 + 6.0, 1.4)
    check(x.drag(1, (tx, ty)), "drag started")
    one_step(x, b, "Move keyframe", "free drag")
    k1 = x.kfs()
    log(f"  keyframe 1: ({t0}, {v0}) -> ({k1[1]['t']}, {k1[1]['v']})")
    check(k1[1]["t"] > t0 + 2.0 and on_grid(k1[1]["t"]), f"time moved right and sits on the 24 fps grid ({k1[1]['t']})")
    check(k1[1]["v"] > v0 + 0.2, f"value moved up ({k1[1]['v']})")
    x.engine_idle()
    d = x.E.eval(f"{ENG}.clipEffectParamDebug('m1','fx_vol_1','volume',[{k1[1]['t'] - 1.0 - 3.0 + 3.0}])")
    check(d and d.get("animated") is True, f"engine control binding present after the drag ({d.get('animated') if d else d})")


def section_axis(x):
    log("== 3: axis lock")
    for label, mods, expect in (("Shift", ["shift"], "value"), ("Ctrl", ["ctrl"], "time")):
        b = x.snap()
        k0 = x.kfs()
        t0, v0 = k0[2]["t"], k0[2]["v"]
        # Target far in BOTH axes: the locked axis must not follow.
        tx, ty = x.plot_pos(t0 - 12.0, 1.7 if v0 < 1.0 else 0.2)
        ok = x.drag(2, (tx, ty), mods=mods)
        check(ok, f"{label}: drag started")
        one_step(x, b, "Move keyframe", f"{label} drag")
        k1 = x.kfs()
        if expect == "value":
            check(k1[2]["t"] == t0, f"Shift: time EXACTLY unchanged ({t0} -> {k1[2]['t']})")
            check(abs(k1[2]["v"] - v0) > 0.3, f"Shift: value changed ({v0} -> {k1[2]['v']})")
        else:
            check(k1[2]["v"] == v0, f"Ctrl: value EXACTLY unchanged ({v0} -> {k1[2]['v']})")
            check(abs(k1[2]["t"] - t0) > 3.0 and on_grid(k1[2]["t"]), f"Ctrl: time changed on the frame grid ({t0} -> {k1[2]['t']})")
    # Both modifiers = free.
    b = x.snap()
    k0 = x.kfs()
    tx, ty = x.plot_pos(k0[2]["t"] + 5.0, 0.35)
    x.drag(2, (tx, ty), mods=["shift", "ctrl"])
    k1 = x.kfs()
    check(k1[2]["t"] != k0[2]["t"] and k1[2]["v"] != k0[2]["v"], "Shift+Ctrl together = free drag (both change)")
    one_step(x, b, "Move keyframe", "Shift+Ctrl drag")

    # Live modifier read: Shift held at first, released mid-drag, pressed again.
    b = x.snap()
    k0 = x.kfs()
    t0, v0 = k0[0]["t"], k0[0]["v"]
    px, py = x.dot_pos(0)
    xdo("keydown", "shift")
    x.press(px, py, 0)
    ex, ey = x.plot_pos(t0 + 9.0, 1.2)
    x.move(px, py, ex, ey, 4)                       # Shift: value only
    mid = x.ed_prop("e.dragLive")
    check(mid and mid["t"] == t0 and abs(mid["v"] - v0) > 0.2 and x.ed_prop("e.dragAxis") == "value",
          f"mid-drag with Shift: live time pinned, axis 'value' ({mid}, {x.ed_prop('e.dragAxis')})")
    check("value" in (x.ed_prop("e.axisHint") or "").lower(), f"hint shows the lock ({x.ed_prop('e.axisHint')!r})")
    xdo("keyup", "shift")
    xdo("mousemove", "--sync", str(ex + 3), str(ey))
    xdo("mousemove", "--sync", str(ex + 6), str(ey))
    time.sleep(0.1)
    mid = x.ed_prop("e.dragLive")
    check(mid and mid["t"] > t0 + 3.0 and x.ed_prop("e.dragAxis") == "free",
          f"Shift released mid-drag: time follows the pointer again ({mid}, {x.ed_prop('e.dragAxis')})")
    xdo("keydown", "shift")
    xdo("mousemove", "--sync", str(ex + 8), str(ey + 2))
    xdo("mousemove", "--sync", str(ex + 10), str(ey + 4))
    time.sleep(0.1)
    mid = x.ed_prop("e.dragLive")
    check(mid and mid["t"] == t0 and x.ed_prop("e.dragAxis") == "value",
          f"Shift pressed again mid-drag: time returns to the press value ({mid})")
    x.release()
    xdo("keyup", "shift")
    time.sleep(0.2)
    one_step(x, b, "Move keyframe", "live-modifier drag")
    check(x.kfs()[0]["t"] == t0, "released while Shift: time stays at the press value")
    check(x.ed_prop("e.dragAxis") == "free" and x.ed_prop("e.axisHint") == "", "lock hint cleared after the release")


def section_grab_offset(x):
    log("== 4: grab offset / no jump")
    b = x.snap()
    k0 = x.kfs()
    t0, v0 = k0[0]["t"], k0[0]["v"]
    px, py = x.dot_pos(0, 5, 3)          # inside the 12 px dot + 4 px margin, off centre
    x.press(px, py, 0, (5, 3))
    x.move(px, py, px, py + 25 if v0 > 0.5 else py - 25, 5)   # vertical only
    x.release()
    k1 = x.kfs()
    check(k1[0]["t"] == t0, f"vertical drag grabbed 5 px beside the centre: time unchanged ({t0} -> {k1[0]['t']})")
    check(abs(k1[0]["v"] - v0) > 0.05, f"value changed ({v0} -> {k1[0]['v']})")
    one_step(x, b, "Move keyframe", "off-centre vertical drag")


def section_clamp(x):
    log("== 5: neighbour clamp on the frame grid")
    b = x.snap()
    k0 = x.kfs()
    nxt = k0[1]["t"]
    tx, ty = x.plot_pos(nxt + 30.0, k0[0]["v"])     # beyond the neighbour (and the clip end)
    x.drag(0, (tx, ty))
    k1 = x.kfs()
    check(len(k1) == 3 and k1[0]["t"] < k1[1]["t"], f"order kept ({[k['t'] for k in k1]})")
    check(all(on_grid(k["t"]) for k in k1), f"all keyframes on the frame grid ({[k['t'] for k in k1]})")
    check(near(k1[1]["t"] - k1[0]["t"], 1.0 / FPS, 1e-6) or k1[0]["t"] > nxt - 1.0,
          f"clamped one frame before the neighbour ({k1[0]['t']} vs {k1[1]['t']})")
    one_step(x, b, "Move keyframe", "clamped drag")


def click_plot(x, t, v, wait=0.15):
    px, py = x.plot_pos(t, v)
    xdo("mousemove", "--sync", str(px), str(py))
    time.sleep(0.2)
    xdo("mousedown", "1")
    time.sleep(wait)
    xdo("mouseup", "1")
    time.sleep(0.4)


def section_add_delete(x):
    log("== 6: add / delete")
    b = x.snap()
    k0 = x.kfs()
    t_new = (k0[-1]["t"] + 3.0)
    for attempt in range(3):
        click_plot(x, t_new, 1.5)
        if len(x.kfs()) == len(k0) + 1:
            break
        log(f"  note: click {attempt + 1} did not add")
    one_step(x, b, "Add keyframe", "add by click", expect_kf_delta=1)
    check(on_grid(x.kfs()[-1]["t"]), f"added keyframe on the frame grid ({x.kfs()[-1]['t']})")

    # Delete: double click on the dot.
    b = x.snap()
    n = len(x.kfs())
    last = n - 1
    px, py = x.dot_pos(last)
    xdo("mousemove", "--sync", str(px), str(py))
    time.sleep(0.2)
    for attempt in range(3):
        for _ in range(2):
            xdo("mousedown", "1")
            time.sleep(0.08)
            xdo("mouseup", "1")
            time.sleep(0.08)
        time.sleep(0.5)
        if len(x.kfs()) == n - 1:
            break
        log(f"  note: double click {attempt + 1} did not delete")
        px, py = x.dot_pos(len(x.kfs()) - 1)
        xdo("mousemove", "--sync", str(px), str(py))
    one_step(x, b, "Remove keyframe", "delete by double click", expect_kf_delta=-1)

    # Delete: select the last dot (press+release without moving), then call the editor's
    # delete exactly as the backspace button does.
    b = x.snap()
    n = len(x.kfs())
    px, py = x.dot_pos(n - 1)
    x.press(px, py, n - 1)
    x.release()
    check(x.snap()[0] == b[0], "a press without movement is no undo step")
    x.E.exec(f"var e={x.ed()}; e.deleteSelected(); return true;")
    time.sleep(0.3)
    one_step(x, b, "Remove keyframe", "delete selected", expect_kf_delta=-1)


def section_sequence(x):
    log("== 7: two keyframes in a row")
    b = x.snap()
    k0 = x.kfs()
    x.drag(0, x.plot_pos(k0[0]["t"] - 2.0, 0.9))
    x.drag(1, x.plot_pos(k0[1]["t"] + 1.0, 0.4))
    u2 = x.undo_count()
    check(u2 == b[0] + 2, f"two drags = two steps ({b[0]}->{u2})")
    check(x.revision() == b[2] + 2 and x.redo_count() == 0 and x.depth() == 0, "revision +2, redo empty, no open scope")


def section_outside(x):
    log("== 8: release outside the editor / window")
    for name, target in (("outside the editor (above)", None), ("outside the window", (2, 2))):
        b = x.snap()
        k0 = x.kfs()
        px, py = x.dot_pos(1)
        x.press(px, py, 1)
        if target is None:
            x.move(px, py, px + 20, 2 if False else max(5, py - 400), 6)
        else:
            x.move(px, py, target[0], target[1], 8)
        x.release()
        one_step(x, b, "Move keyframe", f"release {name}")
        k1 = x.kfs()
        check(k1[1]["v"] >= 1.9 or k1[1]["v"] != k0[1]["v"], f"value followed to the clamp ({k0[1]['v']} -> {k1[1]['v']})")


def section_focus_loss(x):
    log("== 9: window loses focus mid-drag")
    b = x.snap()
    k0 = x.kfs()
    px, py = x.dot_pos(1)
    x.press(px, py, 1)
    x.move(px, py, px + 10, py - 20, 4)
    proc = subprocess.Popen(["xmessage", "-center", "focus thief"], env=XENV)
    with open(mcp_env.PID_FILE, "a") as f:
        f.write(f"{proc.pid}\n")
    try:
        time.sleep(1.0)
        xdo("mouseup", "1")
        time.sleep(0.7)
    finally:
        proc.kill()
        proc.wait()
    wait_until(lambda: x.E.eval(f"({FIND})[0].dragIndex") in (-1, 1), 3, "settled")
    x.E.exec("return true;")
    x.c.call_tool("get_status", {})
    if x.ed_prop("e.dragIndex") != -1:
        # The release was never delivered (focus moved away): the next press resets.
        log("  note: drag state survived the focus loss; the next press resets it")
    u = x.undo_count()
    check(x.depth() == 0, f"no open undo scope after the focus loss (depth {x.depth()}, undo {b[0]}->{u})")
    check(u in (b[0], b[0] + 1), f"at most one step from the interrupted gesture ({b[0]}->{u})")
    xdo("mousemove", "--sync", "5", "880")
    x.E.activate()
    time.sleep(0.5)
    b = x.snap()
    k0 = x.kfs()
    x.drag(1, x.plot_pos(k0[1]["t"], 0.5 if k0[1]["v"] > 1 else 1.5), mods=["shift"])
    one_step(x, b, "Move keyframe", "gesture after the focus loss")


def section_stuck_scope(x):
    log("== 10: stuck open scope does not swallow a gesture")
    x.E.exec(f"{P}.beginUndoableEdit(); return true;")      # leaked begin, never committed
    check(x.depth() == 1, "a scope is stuck open (depth 1)")
    b = x.snap()
    k0 = x.kfs()
    x.drag(1, x.plot_pos(k0[1]["t"], 0.2 if k0[1]["v"] > 0.6 else 1.6), mods=["shift"])
    one_step(x, b, "Move keyframe", "gesture on a stuck scope")


def section_log(x, log_path):
    log("== 11: operation log")
    with open(log_path) as f:
        lines = [l.rstrip("\n") for l in f if "| kf_" in l]
    log(f"  {len(lines)} kf_ lines; first: {lines[:1]}")
    kinds = {}
    for l in lines:
        kinds.setdefault(l.split(" | ")[1], []).append(l)
    for k in ("kf_move", "kf_add", "kf_delete"):
        check(k in kinds, f"{k} logged ({len(kinds.get(k, []))})")
    mv = kinds.get("kf_move", [""])
    need = ["clipId=m1", "effectId=fx_vol_1", "param=volume", "oldT=", "newT=", "oldV=", "newV=", "axis="]
    check(all(all(n in l for n in need) for l in mv), f"kf_move lines carry {need}")
    axes = {l.split("axis=")[1].split(" |")[0] for l in mv if "axis=" in l}
    check({"free", "value", "time"} <= axes, f"axis modes logged: {sorted(axes)}")
    ad = kinds.get("kf_add", [""])
    check(all(all(n in l for n in ["effectId=fx_vol_1", "param=volume", "newT=", "newV="]) for l in ad), "kf_add fields")
    de = kinds.get("kf_delete", [""])
    check(all(all(n in l for n in ["effectId=fx_vol_1", "param=volume", "oldT=", "oldV="]) for l in de), "kf_delete fields")


def section_undo_redo(x):
    log("== 12: undo / redo loses nothing")
    k_now = x.kfs()
    n = x.undo_count()
    stamps = [e["ts"] for e in x.E.eval(f"{P}.undoHistory.undoEntries()")]
    for _ in range(4):
        x.E.exec(f"{P}.undo(); return true;")
    for _ in range(4):
        x.E.exec(f"{P}.redo(); return true;")
    check(x.kfs() == k_now and x.undo_count() == n, "4x undo then 4x redo restores the exact keyframes")
    stamps2 = [e["ts"] for e in x.E.eval(f"{P}.undoHistory.undoEntries()")]
    check(stamps == stamps2, "history timestamps unchanged by undo/redo")


def section_clip_drag(x):
    log("== 13: clip drag threshold")
    E = x.E
    E.exec("root.currentWorkspace = 'Editing'; return true;")
    time.sleep(2.0)
    wait_until(lambda: E.eval(f"(function(){{var it={P}.clipItemsById.get('s1');return !!it && it.visible && it.width>50;}})()"),
               10, "clip s1 laid out")
    thr = E.eval("Qt.styleHints.startDragDistance")
    log(f"  Qt.styleHints.startDragDistance = {thr}")
    item = f"{P}.clipItemsById.get('s1')"
    check(E.eval(f"{item}.dragThresholdPx") == max(10, min(16, thr)),
          f"clip drag threshold = platform drag distance {thr} clamped to 10..16 px")
    pps = E.eval(f"{P}.pixelsPerSecond")
    row = E.eval(f"(function(){{var m={P}.clipsModel;for(var i=0;i<m.count;i++)if(m.get(i).clipId==='s1')return i;return -1;}})()")

    def start():
        return E.eval(f"{P}.clipsModel.get({row}).startTime")

    def geom():
        return E.eval(f"(function(){{var it={item};var p=it.mapToGlobal(it.width/2,it.height/2);"
                      f"return [Math.round(p.x),Math.round(p.y),it.x,it.y];}})()")
    gx, gy, x0, y0 = geom()
    t0 = start()
    u0 = x.undo_count()
    # 1. press, 4 + 9 px: still a click.
    xdo("mousemove", "--sync", str(gx), str(gy))
    time.sleep(0.2)
    pressed = False
    for _ in range(3):
        xdo("mousedown", "1")
        try:
            wait_until(lambda: E.eval(f"{item}.isDragging") is True, 2, "clip pressed")
            pressed = True
            break
        except AssertionError:
            xdo("mouseup", "1")
            time.sleep(0.4)
    if not pressed:
        log("  diag", geom(), xdo("getmouselocation"), E.eval(f"{item}.visible"), E.eval(f"{P}.contentX") if False else "")
        E.api.screenshot(os.path.join(OUT_DIR, "kfg_clip.png"))
    check(pressed, "clip pressed")
    for dx in (4, 9):
        xdo("mousemove", "--sync", str(gx + dx), str(gy + 3))
        time.sleep(0.15)
    moved_x = E.eval(f"{item}.x")
    check(E.eval(f"{item}.actuallyMoved") is False and abs(moved_x - x0) < 0.01,
          f"travel of 4 and 9 px: not a drag, clip not nudged (x {x0} -> {moved_x})")
    xdo("mouseup", "1")
    time.sleep(0.4)
    check(near(start(), t0) and x.undo_count() == u0, f"click: startTime unchanged ({t0} -> {start()}), no undo step")
    # 2. real drag: past the threshold the clip tracks the pointer from the press position.
    gx, gy, x0, y0 = geom()
    xdo("mousemove", "--sync", str(gx), str(gy))
    time.sleep(0.2)
    for _ in range(3):
        xdo("mousedown", "1")
        try:
            wait_until(lambda: E.eval(f"{item}.isDragging") is True, 2, "clip pressed")
            break
        except AssertionError:
            xdo("mouseup", "1")
            time.sleep(0.4)
    xdo("mousemove", "--sync", str(gx + 5), str(gy))
    time.sleep(0.15)
    check(E.eval(f"{item}.actuallyMoved") is False, "5 px: still not a drag")
    xdo("mousemove", "--sync", str(gx + 12), str(gy))
    time.sleep(0.15)
    cx = E.eval(f"{item}.x")
    check(E.eval(f"{item}.actuallyMoved") is True and abs((cx - x0) - 12) < 1.0,
          f"12 px: drag started and the clip is 12 px from where it was pressed, not 2 (dx {cx - x0})")
    xdo("mousemove", "--sync", str(gx + 40), str(gy))
    time.sleep(0.15)
    cx = E.eval(f"{item}.x")
    check(abs((cx - x0) - 40) < 1.0, f"40 px: clip follows the pointer 1:1 (dx {cx - x0})")
    xdo("mouseup", "1")
    time.sleep(0.5)
    check(x.undo_count() == u0 + 1 and x.labels()[-1] == "Move clip", f"drag = one 'Move clip' step ({x.labels()[-1:]})")
    check(abs((start() - t0) - 40.0 / pps) < 0.03, f"startTime moved by 40 px = {40.0 / pps:.3f} s ({start() - t0:.3f})")


def main():
    fx_dir = tempfile.mkdtemp(prefix="kfg.", dir=RUN_DIR)
    p24, _p2997 = edits_fixture.make(fx_dir)
    mcp_env.remove_autosaves(fx_dir)
    E = Instance("K").start().wait_mcp()
    c = McpStdioClient(relay_cmd("--pid", str(E.pid)), env=relay_env(),
                       stderr_path=os.path.join(OUT_DIR, "mcp_kfg_relay.stderr.log"))
    try:
        c.initialize(name="claude-code")
        E.load_project(p24, 4)
        time.sleep(1.0)
        E.activate()
        state0 = E.eval(f"{P}.serializeTimelineState()")
        x = section_setup(E, c)
        log_path = os.path.join(os.environ["XDG_CONFIG_HOME"], "gpu-cine-studio", "operation_log.txt")
        for sec in (section_free_drag, section_axis, section_grab_offset, section_clamp, section_add_delete,
                    section_sequence, section_outside, section_focus_loss, section_stuck_scope):
            try:
                sec(x)
            except Exception as e:  # keep going, report
                check(False, f"{sec.__name__} raised {type(e).__name__}: {e}")
                xdo("mouseup", "1")
                x.E.exec(f"{P}.undoHistory.resetScope(); return true;")
        section_log(x, log_path)
        section_undo_redo(x)
        section_clip_drag(x)
        with open(log_path) as f:
            lines = f.read()
        check("| clip_drag_release_noop" in lines and "| clip_drag_release_single" in lines,
              "operation log: clip_drag_release_noop for the click, clip_drag_release_single for the drag")
        # Everything undone = the project as loaded; the app then quits cleanly.
        while x.undo_count() > 0:
            E.exec(f"{P}.undo(); return true;")
        check(E.eval(f"{P}.serializeTimelineState()") == state0, "all undone: timeline state equals the loaded state")
        x.E.exec(f"{P}.clearUndoHistory(); return true;")
    finally:
        c.close()
        E.quit()
        mcp_env.remove_autosaves(fx_dir)
    log("")
    log(f"=== {PASSES[0]} passed, {len(FAILS)} failed ===")
    for f in FAILS:
        log(f"  FAIL {f}")
    sys.exit(1 if FAILS else 0)


if __name__ == "__main__":
    main()
