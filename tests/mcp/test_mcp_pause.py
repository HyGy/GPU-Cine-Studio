#!/usr/bin/env python3
"""AI pause (AiControl.paused) - user decision 2026-12-11.

Run: tests/mcp/run_mcp_test.sh test_mcp_pause.py

  a  indicator next to the GPU load readout: client count; screenshot
  b  pause by clicking the indicator's button (xdotool on the test display,
     no focus change): every tool except get_status -> isError "paused"
     (reads too), get_status paused:true, connections stay open, nothing
     changes; indicator shows the paused state; screenshot
  c  resume -> notifications/tools/list_changed to EVERY session; tools work
  d  a step already in flight completes (test hook: pause arrives while
     the step runs), the next call gets "paused"; no list_changed on pause
  e  race: pause sent while an edit request is in transit -> either fully
     applied or refused, never partial
  f  shortcut (Ctrl+Shift+P, action ai_pause) only acts on the ACTIVE
     window: two instances, key to B pauses B only, then A only; listed in
     the shortcut registry; per window, a new window starts unpaused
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
from mcp_env import Instance, log, relay_cmd, relay_env, wait_until, OUT_DIR, RUN_DIR, DISPLAY  # noqa: E402
from mcp_stdio_client import McpStdioClient  # noqa: E402

sys.path.append(mcp_env.UI_DIR)
import golden_fixture  # noqa: E402

FAILS = []
PASSES = [0]
LIST_CHANGED = "notifications/tools/list_changed"
P = "root.timelinePanelRef"


def check(cond, what):
    if cond:
        PASSES[0] += 1
        log(f"  ok   {what}")
    else:
        FAILS.append(what)
        log(f"  FAIL {what}")
    return cond


def err_code(data):
    return (data or {}).get("error", {}).get("code")


XENV = {**os.environ, "DISPLAY": DISPLAY}


def xdo(*args):
    return subprocess.run(["xdotool", *args], env=XENV, capture_output=True, text=True, timeout=15).stdout.strip()


def volume(inst, tid):
    return inst.eval(f"(function(){{var m={P}.tracksModel;for(var i=0;i<m.count;i++)"
                     f"if(m.get(i).trackId==='{tid}')return m.get(i).volume;return -1;}})()")


# Arguments that would pass validation, per tool (pause must come first anyway).
ARGS = {
    "get_project": {}, "list_tracks": {}, "list_clips": {}, "get_clip": {"clipId": "v1a"},
    "list_transitions": {}, "list_bin_items": {}, "get_bin_item": {"itemId": "item_1_1"},
    "list_effect_types": {}, "set_track": {"trackId": "A1", "volume": 0.3},
    "add_track": {"type": "video"}, "delete_clips": {"clipIds": ["v1c"]},
    "split_clips": {"at_s": 1.0, "clipIds": ["v1a"]}, "undo": {}, "redo": {},
    "set_clip_effects": {"clipId": "v1a", "effects": []}, "set_clip_grade": {"clipId": "v1a", "grade": None}, "add_effect": {"clipIds": ["v1a"], "effect": {"type": "gamma"}},
    "set_effect_params": {"clipId": "v2a", "effectId": "fx_br_1", "params": {"brightness": 0.2}},
    "set_effect_enabled": {"clipId": "v2a", "effectId": "fx_br_1", "enabled": False},
    "remove_effect": {"clipId": "v2a", "effectId": "fx_br_1"}, "trim_to_playhead": {"side": "end"},
    "delete_tracks": {"trackIds": ["A2"]},
    "set_playhead": {"position_s": 2.0}, "set_playback": {"playing": True}, "get_undo_history": {},
    "list_keyframes": {"clipId": "v2a", "effectId": "fx_br_1"},
    "set_keyframes": {"clipId": "v2a", "effectId": "fx_br_1", "param": "brightness",
                      "keyframes": [{"offset_s": 0.0, "value": 0.1}, {"offset_s": 1.0, "value": 0.3}]},
    "remove_keyframes": {"clipId": "v2a", "effectId": "fx_br_1", "param": "brightness", "all": True},
}


def indicator(inst):
    return inst.eval("({label: aiStatusIndicator.label, paused: aiStatusIndicator.paused, "
                     "clients: aiStatusIndicator.clients, color: '' + aiStatusIndicator.children[0].color, "
                     "visible: aiStatusIndicator.visible})")


def click_pause_button(inst):
    pos = inst.eval("(function(){var b=aiStatusIndicator.children[1];var p=b.mapToGlobal(b.width/2,b.height/2);"
                    "return [Math.round(p.x),Math.round(p.y)];})()")
    B = "aiStatusIndicator.children[1]"
    xdo("mousemove", "--sync", str(pos[0]), str(pos[1]))
    wait_until(lambda: inst.eval(f"{B}.hovered") is True, 5, "pointer over the pause button")
    # Press and release as separate, confirmed steps: an instant
    # `xdotool click` is not seen as a click by Qt Quick controls on the
    # Xephyr test display (the decoder ComboBox ignores it the same way).
    xdo("mousedown", "1")
    wait_until(lambda: inst.eval(f"{B}.pressed") is True, 5, "pause button pressed")
    xdo("mouseup", "1")
    wait_until(lambda: inst.eval(f"{B}.pressed") is False, 5, "pause button released")
    xdo("mousemove", "--sync", "5", "880")   # off the button (no tooltip in the screenshots)
    return pos


def main():
    fx_dir = tempfile.mkdtemp(prefix="pfx.", dir=RUN_DIR)
    fixture = golden_fixture.make(fx_dir)
    mcp_env.remove_autosaves(fx_dir)
    A = Instance("A").start().wait_mcp()
    insts = [A]
    c1 = McpStdioClient(relay_cmd(), env=relay_env(), stderr_path=os.path.join(OUT_DIR, "mcp_pause_c1.stderr.log"))
    c2 = McpStdioClient(relay_cmd("--pid", str(A.pid)), env=relay_env(),
                        stderr_path=os.path.join(OUT_DIR, "mcp_pause_c2.stderr.log"))
    try:
        A.load_project(fixture, 9)
        A.activate()
        c1.initialize(name="gcs-test")
        c2.initialize(name="gcs-test-2")
        tools = [t["name"] for t in c1.list_tools()]
        wait_until(lambda: A.eval("AiControl.clientCount") == 2, 10, "two clients")

        # ---- a
        log("== a: indicator (normal)")
        ind = indicator(A)
        check(ind["visible"] and ind["label"] == "AI · 2" and ind["paused"] is False,
              f"indicator shows 2 clients, not paused ({ind['label']!r})")
        gx = A.eval("(function(){var g=gpuLoadLabel.mapToGlobal(0,0), i=aiStatusIndicator.mapToGlobal(0,0);"
                    "return {g:g.x, i:i.x, iw:aiStatusIndicator.width, gy:g.y, iy:i.y};})()")
        check(gx["i"] + gx["iw"] <= gx["g"] + 1, f"indicator sits left of the GPU load readout ({gx})")
        shot_normal = os.path.join(OUT_DIR, "ai_indicator_normal.png")
        A.api.screenshot(shot_normal)
        check(A.eval("AiControl.paused") is False, "fresh window starts unpaused")

        # ---- b
        log("== b: pause via the indicator button")
        st0 = A.eval(f"{P}.serializeTimelineState()")
        undo0 = A.eval(f"{P}.undoCount")
        focus0 = A.eval("'' + root.activeFocusItem")
        lc1, lc2 = c1.notification_count(LIST_CHANGED), c2.notification_count(LIST_CHANGED)
        click_pause_button(A)
        wait_until(lambda: A.eval("AiControl.paused") is True, 5, "paused after the click")
        check(A.eval("'' + root.activeFocusItem") == focus0, "button click does not move keyboard focus")
        ind = indicator(A)
        check(ind["paused"] and ind["label"] == "AI paused · 2" and ind["color"] == "#d08a20",
              f"indicator shows paused ({ind['label']!r}, {ind['color']})")
        time.sleep(0.3)
        shot_paused = os.path.join(OUT_DIR, "ai_indicator_paused.png")
        A.api.screenshot(shot_paused)
        blocked = []
        for name in tools:
            if name in ("get_status", "introduce"):
                continue
            data, is_err, _ = c1.call_tool(name, ARGS.get(name, {}))
            if not (is_err and err_code(data) == "paused"
                    and "tools/list_changed" in data["error"]["message"]):
                blocked.append((name, err_code(data)))
        check(not blocked and len(tools) == mcp_env.TOOL_COUNT, f"all {len(tools) - 2} tools except get_status and introduce -> paused ({blocked})")
        data, is_err, _ = c2.call_tool("list_clips", {})
        check(is_err and err_code(data) == "paused", "second session also paused (reads too)")
        data, is_err, _ = c1.call_tool("get_status")
        check(not is_err and data["paused"] is True and data["aiControl"]["paused"] is True and "message" in data
              and data["project"]["open"] is True, "get_status works: paused:true + message")
        check(A.eval(f"{P}.serializeTimelineState()") == st0 and A.eval(f"{P}.undoCount") == undo0,
              "nothing changed while paused")
        check(A.eval("AiControl.clientCount") == 2 and A.eval("AiControl.state") == "connected",
              "connections stay open while paused")
        check(c1.notification_count(LIST_CHANGED) == lc1 and c2.notification_count(LIST_CHANGED) == lc2,
              "no list_changed on pause")

        # ---- c
        log("== c: resume via the button -> list_changed to every session")
        click_pause_button(A)
        wait_until(lambda: A.eval("AiControl.paused") is False, 5, "resumed after the click")
        c1.wait_notification(LIST_CHANGED, timeout=5, after_count=lc1)
        c2.wait_notification(LIST_CHANGED, timeout=5, after_count=lc2)
        check(True, "both sessions got notifications/tools/list_changed on resume")
        data, is_err, _ = c2.call_tool("list_clips", {"limit": 2})
        check(not is_err and len(data["clips"]) == 2, "reads work after resume")
        data, is_err, _ = c1.call_tool("set_track", {"trackId": "A1", "volume": 0.5})
        check(not is_err and data.get("applied") is True, "edits work after resume")
        data, is_err, _ = c1.call_tool("undo", {})
        check(not is_err and abs(volume(A, "A1") - 1.0) < 1e-9, "undo after resume")
        check(indicator(A)["label"] == "AI · 2", "indicator back to normal")

        # ---- d
        log("== d: in-flight step completes, the next one is paused")
        lc1 = c1.notification_count(LIST_CHANGED)
        A.exec("AiControl.testPauseDuringNextToolCall(); return true;")
        undo0 = A.eval(f"{P}.undoCount")
        data, is_err, _ = c1.call_tool("set_track", {"trackId": "A1", "volume": 0.25})
        check(not is_err and data.get("applied") is True and data.get("undoLabel", "").startswith("AI: "),
              f"the step that was running when pause came completed ({data.get('undoLabel')!r})")
        check(A.eval("AiControl.paused") is True and abs(volume(A, "A1") - 0.25) < 1e-9
              and A.eval(f"{P}.undoCount") == undo0 + 1, "paused now; the step's change + undo entry are complete")
        data, is_err, _ = c1.call_tool("undo", {})
        check(is_err and err_code(data) == "paused", "next call -> paused")
        check(c1.notification_count(LIST_CHANGED) == lc1, "no list_changed while pausing")
        A.exec("AiControl.paused = false; return true;")
        c1.wait_notification(LIST_CHANGED, timeout=5, after_count=lc1)
        data, is_err, _ = c1.call_tool("undo", {})
        check(not is_err and abs(volume(A, "A1") - 1.0) < 1e-9, "resume via AiControl.paused=false, undo ok")

        # ---- e
        log("== e: race: pause while an edit is in transit")
        outcomes = []
        delays = [0, 0.005, 0.02, 0.05, 0.1, 0.3]   # pause sent at different points of the round trip
        for i, delay in enumerate(delays):
            st0 = A.eval(f"{P}.serializeTimelineState()")
            u0 = A.eval(f"{P}.undoCount")
            rid = f"race{i}"
            c1._send({"jsonrpc": "2.0", "id": rid, "method": "tools/call",
                      "params": {"name": "set_track", "arguments": {"trackId": "A1", "volume": 0.4}}})
            time.sleep(delay)
            A.exec("AiControl.paused = true; return true;")
            r = c1.wait_response(rid, 15)
            res = r["result"]
            payload = json.loads(res["content"][0]["text"])
            if res.get("isError"):
                ok = (payload["error"]["code"] == "paused" and A.eval(f"{P}.serializeTimelineState()") == st0
                      and A.eval(f"{P}.undoCount") == u0)
                outcomes.append("refused" if ok else "BAD-refused")
            else:
                ok = abs(volume(A, "A1") - 0.4) < 1e-9 and A.eval(f"{P}.undoCount") == u0 + 1
                outcomes.append("applied" if ok else "BAD-applied")
            A.exec("AiControl.paused = false; return true;")
            if outcomes[-1] == "applied":
                c1.call_tool("undo", {})
        check(all(not o.startswith("BAD") for o in outcomes), f"never partial: {outcomes}")
        check(abs(volume(A, "A1") - 1.0) < 1e-9, "model back to the start")

        # ---- f
        log("== f: shortcut only in the active window; per window; not persisted")
        check(A.eval("Backend.shortcuts.displayText('ai_pause')") == "Ctrl+Shift+P"
              and A.eval("Backend.shortcuts.title('ai_pause')") == "Pause / resume AI control",
              "shortcut action ai_pause = Ctrl+Shift+P in the registry (Settings > Keyboard, category AI)")
        B = Instance("B").start().wait_mcp()
        insts.append(B)
        B.activate()
        xdo("key", "--clearmodifiers", "ctrl+shift+p")
        wait_until(lambda: B.eval("AiControl.paused") is True, 5, "B paused by the key")
        time.sleep(0.5)
        check(A.eval("AiControl.paused") is False, "inactive window A not paused by the key sent to B")
        A.activate()
        xdo("key", "--clearmodifiers", "ctrl+shift+p")
        wait_until(lambda: A.eval("AiControl.paused") is True, 5, "A paused by the key")
        check(B.eval("AiControl.paused") is True, "B stays paused (per window)")
        data, is_err, _ = c1.call_tool("list_tracks", {})
        check(is_err and err_code(data) == "paused", "A's clients see paused")
        lc1 = c1.notification_count(LIST_CHANGED)
        xdo("key", "--clearmodifiers", "ctrl+shift+p")
        wait_until(lambda: A.eval("AiControl.paused") is False, 5, "A resumed by the key")
        c1.wait_notification(LIST_CHANGED, timeout=5, after_count=lc1)
        check(B.eval("AiControl.paused") is True, "B unaffected by A's resume")
        B.quit()
        insts.remove(B)
        C = Instance("C").start().wait_mcp()
        insts.append(C)
        check(C.eval("AiControl.paused") is False, "a new window starts unpaused (not persisted)")
    finally:
        c1.close()
        c2.close()
        for i in insts:
            i.quit()
        mcp_env.remove_autosaves(fx_dir)

    log("")
    log(f"screenshots: {os.path.join(OUT_DIR, 'ai_indicator_normal.png')} {os.path.join(OUT_DIR, 'ai_indicator_paused.png')}")
    log(f"=== {PASSES[0]} passed, {len(FAILS)} failed ===")
    for f in FAILS:
        log(f"  FAIL {f}")
    sys.exit(1 if FAILS else 0)


if __name__ == "__main__":
    main()
