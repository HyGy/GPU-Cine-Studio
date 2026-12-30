#!/usr/bin/env python3
"""MCP phase 2 slice S2: typed edit tools, time arguments, playhead,
keyframes, edit queue, busy guard, approval with modal dialogs, AI
indicator rules, relay without LD_LIBRARY_PATH.

Run: tests/mcp/run_mcp_test.sh test_mcp_edits.py

Everything goes through the stdio relay (`gpu-cine-studio --mcp`) with
typed JSON arguments, numbers as numbers (the way Claude sends them):

  1  schemas: 34 tools, every edit tool typed (no `properties: {}`), strict
     subset, described, expectedRevision everywhere
  2  strictness: "0.5" for a number, a JSON-encoded object, unknown /
     missing arguments, ranges -> invalid_argument with a helpful message,
     nothing changed
  3  time arguments at 24 fps: at_s / at_tc / at_frame give the same split;
     frame snapping echoed; FF out of range at 24 fps refused
  4  set_playhead: seconds / timecode / frame, snapped, clamped, never
     starts playback, keeps it running, no undo step / revision change
  5  keyframes - the user's scenario: two volume keyframes on the music
     clip (fade back up 108.0 s -> 109.75 s), list / update / offset_s /
     remove / undo / redo; the ENGINE's control binding checked at every
     step (TimelineEngine.clipEffectParamDebug) and no timeline rebuild
     (commitStats fullRebuilds unchanged, liveEffectUpdates counts)
  6  every other edit tool once with typed arguments; expectedRevision
     conflict; get_undo_history attribution; undo back to the start
  7  edit queue: pipelined calls run FIFO; a pause refuses the queued,
     not-yet-started call; notifications/cancelled drops a queued call
  8  busy guard: in-scene modal Dialog open -> busy modal_popup_open, an
     application-modal window -> modal_dialog_open; reads still work
  9  29.97 fps fixture: timecode / frames / seconds equivalence
 10  approval prompt usable while a modal Dialog / modal window is open
     (real clicks on the Allow button), focus not taken
 11  AI indicator: hidden when AI is disabled in Settings and the server
     is off, dimmed "AI off" when enabled in Settings but off here
 12  relay started with an EMPTY environment (HOME + XDG_RUNTIME_DIR only)
"""
import json
import math
import os
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

import mcp_env  # noqa: E402
from mcp_env import Instance, log, relay_cmd, relay_env, wait_until, OUT_DIR, RUN_DIR  # noqa: E402
from mcp_stdio_client import McpStdioClient, McpError  # noqa: E402
import edits_fixture  # noqa: E402
import schema_check  # noqa: E402

FAILS = []
PASSES = [0]
P = "root.timelinePanelRef"
ENG = "root.timelineEngineRef"
CLIENT = "claude-code"
XENV = {**os.environ, "DISPLAY": mcp_env.DISPLAY}
READ_TOOLS = {"get_status", "introduce", "get_project", "list_tracks", "list_clips", "get_clip", "list_transitions",
              "list_bin_items", "get_bin_item", "list_effect_types", "list_keyframes", "get_undo_history",
              "get_timeline", "list_timelines", "list_stills", "compare_still", "analyze_audio", "get_bin_frames",
              "get_transcript", "search_transcripts", "get_subtitles",
              "get_render_settings", "get_render_jobs", "list_luts", "list_ai_models", "list_objects", "get_proxies", "get_clip_monitor"}
EDIT_TOOLS = {"set_clip_effects", "set_clip_grade", "add_effect", "set_effect_params", "set_effect_enabled", "remove_effect",
              "delete_clips", "split_clips", "trim_to_playhead", "add_track", "delete_tracks", "set_track",
              "undo", "redo", "set_playhead", "set_playback", "set_keyframes", "remove_keyframes", "add_clip", "add_clips", "import_media", "remove_bin_items", "create_bin_folder", "move_bin_items",
              "switch_timeline", "create_timeline", "rename_timeline", "delete_timeline", "set_timeline_settings",
              "save_still", "apply_still", "delete_still",
              "add_transition", "set_transition", "remove_transition",
              "transcribe", "create_subtitles", "edit_subtitles", "delete_subtitle_track",
              "start_render", "cancel_render", "manage_lut", "manage_ai_model", "auto_colour", "track_window", "add_object_point", "track_object", "change_object", "set_object_mask", "follow_object", "set_clip_speed",
              "move_clips", "trim_clip", "open_project", "new_project", "save_project", "manage_proxies", "set_preview_scale", "set_clip_monitor",
              "export_timelines", "import_timelines"}


def check(cond, what):
    if cond:
        PASSES[0] += 1
        log(f"  ok   {what}")
    else:
        FAILS.append(what)
        log(f"  FAIL {what}")
    return cond


SCHEMAS = {}


def call(c, name, args=None, timeout=30.0):
    """-> (data, is_err); a successful result must match the tool's
    outputSchema."""
    data, is_err, raw = c.call_tool(name, args if args is not None else {}, timeout=timeout)
    if is_err is None:
        return raw, None
    if not is_err and name in SCHEMAS:
        probs = schema_check.validate(SCHEMAS[name], data)
        if probs:
            check(False, f"{name} result matches its outputSchema: {probs[:3]}")
    return data, is_err


def err_code(data):
    return (data or {}).get("error", {}).get("code")


def err_msg(data):
    return (data or {}).get("error", {}).get("message", "")


def xdo(*args):
    return subprocess.run(["xdotool", *args], env=XENV, capture_output=True, text=True, timeout=15).stdout.strip()


def near(a, b, eps=1e-6):
    return a is not None and b is not None and abs(a - b) <= eps


def state(inst):
    return inst.eval(f"{P}.serializeTimelineState()")


def undo_count(inst):
    return inst.eval(f"{P}.undoCount")


def stats(inst):
    return inst.eval(f"{ENG}.commitStats()")


def engine_idle(inst, what="engine idle"):
    wait_until(lambda: inst.eval(f"{ENG} && {ENG}.commitStats().inFlight === false && !{ENG}.isSeeking()"),
               30, what)


def dbg(inst, clip, eff, param, times):
    return inst.eval(f"{ENG}.clipEffectParamDebug({json.dumps(clip)}, {json.dumps(eff)}, {json.dumps(param)}, "
                     f"{json.dumps(times)})")


def track_prop(inst, tid, prop):
    return inst.eval(f"(function(){{var m={P}.tracksModel;for(var i=0;i<m.count;i++)"
                     f"if(m.get(i).trackId==='{tid}')return m.get(i).{prop};return null;}})()")


def shape(inst):
    """Timeline structure without generated ids: sorted (track, start, dur, offset)."""
    st = json.loads(state(inst))
    return sorted((c["trackId"], round(c["startTime"], 6), round(c["durationSeconds"], 6),
                   round(c.get("sourceOffset", 0), 6)) for c in st["clips"])


def undo_to(c, inst, count):
    while undo_count(inst) > count:
        data, is_err = call(c, "undo", {})
        if is_err:
            check(False, f"undo back to the start: {data}")
            return


def click_item(inst, expr, what):
    """Real pointer click (xdotool) on the centre of the QML item `expr`."""
    pos = inst.eval(f"(function(){{var b={expr};var p=b.mapToGlobal(b.width/2,b.height/2);"
                    f"return [Math.round(p.x),Math.round(p.y)];}})()")
    xdo("mousemove", "--sync", str(pos[0]), str(pos[1]))
    try:
        wait_until(lambda: inst.eval(f"{expr}.hovered") is True, 5, f"pointer over {what}")
    except AssertionError:
        check(False, f"pointer reaches {what} at {pos}")
        return False
    pressed = False
    for attempt in range(3):
        xdo("mousedown", "1")
        try:
            wait_until(lambda: inst.eval(f"{expr}.pressed") is True, 2, f"{what} pressed")
            pressed = True
        except AssertionError:
            log(f"  note: press {attempt + 1} on {what} not seen")
        xdo("mouseup", "1")
        if pressed:
            break
        time.sleep(0.5)
    xdo("mousemove", "--sync", "5", "880")
    check(pressed, f"{what} pressed by a real click")
    return pressed


# ---------------------------------------------------------------- 1
def section_schemas(tools):
    log("== 1: schemas")
    names = {t["name"] for t in tools}
    check(names == READ_TOOLS | EDIT_TOOLS | {"preview_frame"} and len(tools) == mcp_env.TOOL_COUNT, f"{len(tools)} tools ({sorted(names ^ (READ_TOOLS | EDIT_TOOLS | {'preview_frame'}))})")
    probs = []
    for t in tools:
        SCHEMAS[t["name"]] = t.get("outputSchema", {})
        probs += schema_check.check_tool(t, strict=True)
        props = t["inputSchema"].get("properties", {})
        ro = t["annotations"]["readOnlyHint"]
        if ro != (t["name"] in READ_TOOLS | {"preview_frame"}):
            probs.append(f"{t['name']}: readOnlyHint {ro}")
        if not ro:
            if not props:
                probs.append(f"{t['name']}: properties {{}}")
            # (these do not touch the timeline)
            if props.get("expectedRevision", {}).get("type") != "integer" and t["name"] not in ("transcribe", "add_object_point", "track_object", "change_object"):
                probs.append(f"{t['name']}: no expectedRevision")
            for k, v in props.items():
                if "type" not in v or not v.get("description"):
                    probs.append(f"{t['name']}.{k}: untyped or undescribed")
    check(not probs, f"every tool strict, typed, described ({probs[:5]})")
    sk = next(t for t in tools if t["name"] == "set_keyframes")
    check("108.0" in sk["description"] and "linear" in sk["description"],
          "set_keyframes describes the fade example and the interpolation")
    sp = next(t for t in tools if t["name"] == "split_clips")["inputSchema"]["properties"]
    check({"at_s", "at_tc", "at_frame"} <= set(sp) and sp["at_s"]["type"] == "number"
          and sp["at_frame"]["type"] == "integer" and "fps" in sp["at_tc"]["description"],
          "time arguments: at_s number, at_tc string (project fps), at_frame integer")


# ---------------------------------------------------------------- 2
def section_strict(c, E):
    log("== 2: strict, helpful argument errors")
    st0, u0 = state(E), undo_count(E)
    cases = [
        ("set_track", {"trackId": "A1", "volume": "0.5"}, ["volume", "number", "unquoted"]),
        ("set_effect_params", {"clipId": "v1", "effectId": "fx_br_1", "params": "{\"brightness\": 0.5}"},
         ["params", "object", "JSON-encoded string"]),
        ("set_track", {"trackId": "A1", "volume": 0.5, "gain": 1}, ["gain"]),
        ("set_effect_enabled", {"clipId": "v1", "effectId": "fx_br_1"}, ["enabled"]),
        ("set_track", {"trackId": "A1", "volume": 5}, ["volume", "4"]),
        ("delete_clips", {"clipIds": []}, ["clipIds"]),
        ("split_clips", {"at_s": 5, "at_tc": "00:00:05:00", "clipIds": ["v1"]}, ["only one"]),
        ("set_playhead", {"position_frame": 1.5}, ["position_frame", "whole number"]),
        ("set_playhead", {}, ["position_s", "position_tc"]),
        ("set_track", {"trackId": "A1", "volume": 0.5, "muted": True}, ["exactly one"]),
        ("trim_to_playhead", {"side": "left"}, ["side"]),
        ("set_keyframes", {"clipId": "m1", "effectId": "fx_vol_1", "param": "volume",
                           "keyframes": [{"time_s": "108", "value": 0.3}]}, ["time_s", "unquoted"]),
    ]
    for name, args, words in cases:
        data, is_err = call(c, name, args)
        msg = err_msg(data)
        check(is_err and err_code(data) == "invalid_argument" and all(w.lower() in msg.lower() for w in words),
              f"{name} {json.dumps(args)[:70]} -> invalid_argument naming {words}: {msg[:140]!r}")
    check(state(E) == st0 and undo_count(E) == u0, "refused calls changed nothing")

    data, is_err = call(c, "set_track", {"trackId": "A1", "volume": 0.5})
    check(not is_err and data["applied"] is True and data["undoLabel"].startswith("AI: ")
          and near(track_prop(E, "A1", "volume"), 0.5), f"numbers as numbers: set_track applied ({data.get('undoLabel')})")
    data, is_err = call(c, "undo", {"expectLabel": data["undoLabel"]})
    check(not is_err and near(track_prop(E, "A1", "volume"), 1.0), "undo with expectLabel")


# ---------------------------------------------------------------- 3
def section_time24(c, E):
    log("== 3: time arguments at 24 fps")
    shape0, u0 = shape(E), undo_count(E)
    shapes = []
    for args, snapped in [({"at_s": 5.0}, None), ({"at_tc": "00:00:05:00"}, None), ({"at_frame": 120}, None),
                          ({"at_s": 5.01}, 5.01)]:
        data, is_err = call(c, "split_clips", dict(args, clipIds=["v1"]))
        ok = (not is_err and data["applied"] and near(data["at_s"], 5.0) and data["at_tc"] == "00:00:05:00"
              and data["at_frame"] == 120 and data["fps"] == 24 and data["fpsText"] == "24"
              and data.get("snappedFrom_s") == snapped)
        check(ok, f"split {args} -> at 5.0 s / 00:00:05:00 / frame 120 @24 ({ {k: data.get(k) for k in ('at_s', 'at_tc', 'at_frame', 'snappedFrom_s')} if data else data})")
        shapes.append(shape(E))
        undo_to(c, E, u0)
    check(all(s == shapes[0] for s in shapes) and shapes[0] != shape0
          and ("V1", 0.0, 5.0, 0.0) in shapes[0], "seconds, timecode and frame forms give the same split")
    check(shape(E) == shape0, "undone")
    data, is_err = call(c, "split_clips", {"at_tc": "00:00:05:23", "clipIds": ["v1"]})
    check(not is_err and near(data["at_s"], 5 + 23 / 24.0) and data["at_frame"] == 143, "FF 23 valid at 24 fps")
    undo_to(c, E, u0)
    data, is_err = call(c, "split_clips", {"at_tc": "00:00:05:24", "clipIds": ["v1"]})
    check(is_err and err_code(data) == "invalid_argument" and "24 fps" in err_msg(data),
          f"FF 24 refused at 24 fps, message names the project fps: {err_msg(data)[:150]!r}")
    data, is_err = call(c, "get_status")
    check(data["playback"]["fps"] == 24 and data["playback"]["fpsText"] == "24"
          and data["playback"]["activeTrackId"] != "" and data["playback"]["splitAllTracksMode"] in (True, False),
          f"get_status playback: fps 24, activeTrackId {data['playback'].get('activeTrackId')!r}")


# ---------------------------------------------------------------- 4
def section_playhead(c, E):
    log("== 4: set_playhead")
    engine_idle(E)
    rev0 = call(c, "get_status")[0]["revision"]
    u0, st0 = undo_count(E), state(E)
    data, is_err = call(c, "set_playhead", {"position_tc": "00:01:48:00"})
    check(not is_err and near(data["position_s"], 108.0) and data["position_tc"] == "00:01:48:00"
          and data["position_frame"] == 2592 and data["fps"] == 24 and data["settled"] is True
          and data["playing"] is False and data["snapped"] is False and data["clamped"] is False,
          f"timecode 00:01:48:00 -> 108.0 s, frame 2592, settled ({data})")
    check(E.eval(f"{ENG}.position") == 108000 and E.eval(f"{ENG}.playing") is False
          and E.eval(f"{ENG}.isSeeking()") is False, "engine at 108000 ms, not playing, seek landed")
    data, is_err = call(c, "set_playhead", {"position_s": 108.51})
    check(not is_err and near(data["position_s"], 108.5) and data["position_tc"] == "00:01:48:12"
          and data["snapped"] is True and data["requested"]["position_s"] == 108.51,
          f"108.51 s snapped to frame 2604 = 108.5 s ({data.get('position_s')}, {data.get('position_tc')})")
    data, is_err = call(c, "set_playhead", {"position_frame": 2634})
    check(not is_err and near(data["position_s"], 109.75) and data["position_tc"] == "00:01:49:18",
          "frame 2634 -> 109.75 s / 00:01:49:18")
    data, is_err = call(c, "set_playhead", {"position_s": 5000})
    total = E.eval(f"{ENG}.totalDuration") / 1000.0
    check(not is_err and data["clamped"] is True and data["position_s"] <= total + 1e-6,
          f"past the end clamped ({data.get('position_s')} <= {total})")
    data, is_err = call(c, "get_status")
    check(data["revision"] == rev0 and undo_count(E) == u0 and state(E) == st0,
          "no undo step, no revision change, model unchanged")

    # Playing: the playhead moves, playback keeps running (silent media, null sink).
    call(c, "set_playhead", {"position_s": 2.0})
    E.exec(f"{ENG}.play(); return true;")
    wait_until(lambda: E.eval(f"{ENG}.playing") is True, 10, "playing")
    data, is_err = call(c, "set_playhead", {"position_s": 50.0})
    time.sleep(0.3)
    pos = E.eval(f"{ENG}.position")
    check(not is_err and data["playing"] is True and E.eval(f"{ENG}.playing") is True and 49900 <= pos <= 52000,
          f"while playing: moved to 50 s ({pos} ms), still playing")
    E.exec(f"{ENG}.pause(); return true;")
    wait_until(lambda: E.eval(f"{ENG}.playing") is False, 10, "paused")
    engine_idle(E)

    log("== 4b: set_playback")
    data, is_err = call(c, "set_playback", {"playing": True, "position_s": 20.0})
    check(not is_err and data["playing"] is True and data["wasPlaying"] is False and 20.0 <= data["position_s"] < 21,
          f"plays from 20 s ({data})")
    wait_until(lambda: E.eval(f"{ENG}.position") > 20300, 10, "the playhead moves")
    data, is_err = call(c, "set_playback", {"playing": True})
    check(not is_err and data["playing"] is True and data["wasPlaying"] is True, "play while playing: goes on")
    data, is_err = call(c, "set_playback", {"playing": False})
    check(not is_err and data["playing"] is False and data["wasPlaying"] is True and E.eval(f"{ENG}.playing") is False,
          f"paused ({data})")
    data, is_err = call(c, "set_playback", {"playing": False, "position_frame": 240})
    check(not is_err and data["playing"] is False and data["position_frame"] == 240, f"paused at frame 240 ({data})")
    engine_idle(E)
    data, is_err = call(c, "get_status")
    check(data["revision"] == rev0 and undo_count(E) == u0 and state(E) == st0, "playing changes nothing in the project")


# ---------------------------------------------------------------- 5
def section_keyframes(c, E):
    log("== 5: keyframes - two volume keyframes on the music clip, then undo")
    engine_idle(E)
    u0, st0 = undo_count(E), state(E)
    s0 = stats(E)
    T = [100.0, 108.0, 108.875, 109.75, 115.0]
    d = dbg(E, "m1", "fx_vol_1", "volume", T)
    check(d["found"] and d["animated"] is False and near(d["value"], 0.8), f"engine: static volume 0.8 ({d})")

    data, is_err = call(c, "set_keyframes", {"clipId": "m1", "effectId": "fx_vol_1", "param": "volume",
                                             "keyframes": [{"time_s": 108.0, "value": 0.3},
                                                           {"time_s": 109.75, "value": 1.0}]})
    kfs = (data or {}).get("keyframes", [])
    check(not is_err and data["applied"] and data["undoLabel"] == "AI: Set volume keyframes"
          and undo_count(E) == u0 + 1, f"set_keyframes: one undo step {data.get('undoLabel')!r}")
    check(len(kfs) == 2 and near(kfs[0]["time_s"], 108.0) and near(kfs[1]["time_s"], 109.75)
          and kfs[0]["time_tc"] == "00:01:48:00" and kfs[1]["time_tc"] == "00:01:49:18"
          and near(kfs[0]["offset_s"], 107.0) and near(kfs[0]["mediaTime_s"], 110.0)
          and near(kfs[0]["value_db"], 20 * math.log10(0.3), 1e-6) and near(kfs[1]["value_db"], 0.0)
          and [p["action"] for p in data["set"]] == ["added", "added"] and data["fps"] == 24,
          f"echo: timeline s / timecode / clip offset / media time / dB ({kfs})")
    engine_idle(E)
    d = dbg(E, "m1", "fx_vol_1", "volume", T)
    vals = d.get("values", [])
    check(d["animated"] is True and len(vals) == 5 and all(near(a, b, 1e-4) for a, b in
                                                            zip(vals, [0.3, 0.3, 0.65, 1.0, 1.0])),
          f"engine control binding: {vals}")
    pts = d.get("points", [])
    # + the t=0 point holding the first value (GStreamer gives no value
    # before the first control point).
    check(len(pts) == 3 and near(pts[0]["t"], 0.0) and near(pts[0]["v"], 0.3) and near(pts[1]["t"], 107.0)
          and near(pts[2]["t"], 108.75), f"engine control points at clip-relative 0 / 107.0 / 108.75 s ({pts})")
    s1 = stats(E)
    check(s1["fullRebuilds"] == s0["fullRebuilds"] and s1["liveEffectUpdates"] == s0["liveEffectUpdates"] + 1,
          f"no rebuild, applied in place (fullRebuilds {s0['fullRebuilds']}->{s1['fullRebuilds']}, "
          f"live {s0['liveEffectUpdates']}->{s1['liveEffectUpdates']})")

    data, is_err = call(c, "list_keyframes", {"clipId": "m1", "effectId": "fx_vol_1", "param": "volume"})
    p = data["params"][0] if not is_err else {}
    check(not is_err and p["animated"] and len(p["keyframes"]) == 2 and p["range"]["max"] == 2
          and data["interpolation"] == "linear" and data["clip"]["start_s"] == 1.0
          and near(data["clip"]["end_s"], 116.0), "list_keyframes: curve + range + clip span")
    data, is_err = call(c, "get_undo_history", {"limit": 5})
    last = data["undo"][-1] if not is_err and data["undo"] else {}
    check(not is_err and last.get("label") == "AI: Set volume keyframes" and last.get("source") == "ai"
          and last.get("clientName") == CLIENT and data["nextUndo"] == "AI: Set volume keyframes",
          f"get_undo_history: newest step attributed to {CLIENT} ({last})")

    data, is_err = call(c, "undo", {"expectLabel": "AI: Set volume keyframes"})
    engine_idle(E)
    d = dbg(E, "m1", "fx_vol_1", "volume", T)
    check(not is_err and state(E) == st0 and d["animated"] is False and near(d["value"], 0.8),
          f"undo: model back, engine binding removed, volume 0.8 ({d.get('animated')}, {d.get('value')})")
    data, is_err = call(c, "redo", {"expectLabel": "AI: Set volume keyframes"})
    engine_idle(E)
    d = dbg(E, "m1", "fx_vol_1", "volume", T)
    check(not is_err and d["animated"] is True and all(near(a, b, 1e-4) for a, b in
                                                       zip(d["values"], [0.3, 0.3, 0.65, 1.0, 1.0])),
          "redo: engine animated again")

    # Update by timecode (same frame), add by clip offset.
    data, is_err = call(c, "set_keyframes", {"clipId": "m1", "effectId": "fx_vol_1", "param": "volume",
                                             "keyframes": [{"time_tc": "00:01:49:18", "value": 0.9}]})
    check(not is_err and data["set"][0]["action"] == "updated" and len(data["keyframes"]) == 2
          and near(data["keyframes"][1]["value"], 0.9), "same frame by timecode -> updated, not added")
    data, is_err = call(c, "set_keyframes", {"clipId": "m1", "effectId": "fx_vol_1", "param": "volume",
                                             "keyframes": [{"offset_s": 50.0, "value": 0.8}]})
    check(not is_err and len(data["keyframes"]) == 3 and near(data["keyframes"][0]["time_s"], 51.0)
          and near(data["keyframes"][0]["offset_s"], 50.0), "offset_s 50 -> timeline 51.0 s (clip starts at 1.0)")
    engine_idle(E)
    d = dbg(E, "m1", "fx_vol_1", "volume", [51.0, 79.5, 109.75])
    check(all(near(a, b, 1e-4) for a, b in zip(d["values"], [0.8, 0.55, 0.9])), f"engine follows ({d['values']})")
    u1 = undo_count(E)
    data, is_err = call(c, "set_keyframes", {"clipId": "m1", "effectId": "fx_vol_1", "param": "volume",
                                             "keyframes": [{"time_s": 51.0, "value": 0.8}]})
    check(not is_err and data["applied"] is False and undo_count(E) == u1, "identical keyframe -> applied:false, no step")

    # Errors.
    bad = [
        ({"keyframes": [{"time_s": 108.0, "value": 3.0}]}, "invalid_argument", ["range", "LINEAR"]),
        ({"keyframes": [{"time_s": 0.5, "value": 0.5}]}, "invalid_argument", ["outside clip m1", "00:00:01:00"]),
        ({"keyframes": [{"time_s": 50, "time_tc": "00:00:50:00", "value": 0.5}]}, "invalid_argument", ["only one"]),
        ({"keyframes": [{"value": 0.5}]}, "invalid_argument", ["offset_s"]),
        ({"keyframes": [{"time_s": 60, "value": 0.5}, {"time_frame": 1440, "value": 0.6}]}, "invalid_argument",
         ["same frame"]),
        ({"param": "mute", "keyframes": [{"time_s": 60, "value": 0.5}]}, "invalid_argument", ["cannot be keyframed"]),
        ({"effectId": "fx_nope", "keyframes": [{"time_s": 60, "value": 0.5}]}, "not_found", ["fx_vol_1"]),
    ]
    for extra, code, words in bad:
        args = {"clipId": "m1", "effectId": "fx_vol_1", "param": "volume"}
        args.update(extra)
        data, is_err = call(c, "set_keyframes", args)
        check(is_err and err_code(data) == code and all(w.lower() in err_msg(data).lower() for w in words),
              f"set_keyframes {json.dumps(extra)[:60]} -> {code}: {err_msg(data)[:150]!r}")
    check(undo_count(E) == u1, "refused keyframe calls added no undo step")

    # Remove.
    data, is_err = call(c, "remove_keyframes", {"clipId": "m1", "effectId": "fx_vol_1", "param": "volume",
                                                "times": [{"time_s": 70.0}]})
    check(is_err and err_code(data) == "not_found" and "00:00:51:00" in err_msg(data),
          f"no keyframe there -> not_found listing the keyframes: {err_msg(data)[:120]!r}")
    data, is_err = call(c, "remove_keyframes", {"clipId": "m1", "effectId": "fx_vol_1", "param": "volume",
                                                "times": [{"offset_s": 50.0}]})
    check(not is_err and data["undoLabel"] == "AI: Remove volume keyframes" and len(data["removedKeyframes"]) == 1
          and len(data["keyframes"]) == 2, "remove one keyframe by clip offset")
    data, is_err = call(c, "remove_keyframes", {"clipId": "m1", "effectId": "fx_vol_1", "param": "volume", "all": True})
    engine_idle(E)
    d = dbg(E, "m1", "fx_vol_1", "volume", [108.0])
    check(not is_err and data["undoLabel"] == "AI: Remove volume animation" and data["animated"] is False
          and near(data["staticValue"], 0.3) and d["animated"] is False and near(d["value"], 0.3),
          f"remove all -> static first value 0.3 in model and engine ({d})")
    data, is_err = call(c, "remove_keyframes", {"clipId": "m1", "effectId": "fx_vol_1", "param": "volume", "all": True})
    check(is_err and err_code(data) == "invalid_argument", "remove on a static parameter refused")
    s2 = stats(E)
    check(s2["fullRebuilds"] == s0["fullRebuilds"], f"no full rebuild in the whole keyframe section "
                                                     f"({s0['fullRebuilds']} -> {s2['fullRebuilds']})")
    undo_to(c, E, u0)
    engine_idle(E)
    d = dbg(E, "m1", "fx_vol_1", "volume", T)
    check(state(E) == st0 and d["animated"] is False and near(d["value"], 0.8), "all undone: model + engine at start")


# ---------------------------------------------------------------- 6
def section_tools(c, E):
    log("== 6: every edit tool with typed arguments")
    engine_idle(E)
    u0, st0 = undo_count(E), state(E)

    def ok(name, args, what, extra=lambda d: True):
        data, is_err = call(c, name, args)
        check(not is_err and data.get("applied") is not False and extra(data),
              f"{name}: {what} ({data.get('undoLabel') if not is_err else data})")
        return data

    # --- colour grade: set_clip_grade / get_clip.grade / get_timeline.grades ---
    gr = {"enabled": True, "nodes": [
        {"id": "n1", "type": "corrector", "params": {"saturation": 1.4, "gain-r": 1.1}},
        {"id": "n2", "type": "lut3d", "enabled": False, "label": "film", "params": {"lut-file": "/tmp/none.cube", "intensity": 0.5}}]}
    ok("add_effect", {"clipIds": ["v1"], "effect": {"type": "contrast", "params": {"contrast": 0.6}}}, "a list effect on v1")
    lst0 = [e["type"] for e in call(c, "get_clip", {"clipId": "v1"})[0]["clip"]["effects"]]
    sg = ok("set_clip_grade", {"clipId": "v1", "grade": gr, "label": "Grade v1"}, "grade with 2 nodes",
            lambda d: d.get("undoLabel") == "AI: Grade v1")
    clip = call(c, "get_clip", {"clipId": "v1"})[0]["clip"]
    g = clip.get("grade") or {}
    check([e["type"] for e in clip["effects"]] == lst0 and "grade" not in [e["type"] for e in clip["effects"]],
          "get_clip: the effect list does not contain the grade entry")
    check(g.get("enabled") is True and [n["id"] for n in g.get("nodes", [])] == ["n1", "n2"]
          and g["nodes"][0]["params"]["saturation"] == 1.4 and g["nodes"][1]["enabled"] is False
          and g["nodes"][1].get("label") == "film" and g["nodes"][0]["type"] == "corrector",
          f"get_clip: grade {{enabled, nodes}} readable ({g})")
    lc = call(c, "list_clips", {})[0]
    row = next(x for x in lc["clips"] if x["clipId"] == "v1")
    check(row.get("graded") is True and all("graded" not in x for x in lc["clips"] if x["clipId"] != "v1") and all("grade" not in [e["type"] for e in x.get("effects", [])] for x in lc["clips"]),
          "list_clips: graded flag, grade not in the effect list")
    tl = call(c, "get_timeline", {})[0]
    tg = tl.get("grades", {}).get("v1", {})
    check(tg.get("on") is True and [r[0] for r in tg.get("nodes", [])] == ["n1", "n2"] and tg["nodes"][1][2] is False
          and all(e[1] != "grade" for e in tl["effects"].get("v1", [])),
          f"get_timeline: grades.v1 {{on, nodes rows}}, not in effects ({tg})")
    # the list tools keep it
    ok("set_clip_effects", {"clipId": "v1", "effects": []}, "empty stack keeps the grade")
    check((call(c, "get_clip", {"clipId": "v1"})[0]["clip"].get("grade") or {}).get("nodes", [{}])[0].get("id") == "n1",
          "set_clip_effects leaves the grade untouched")
    # validation: nothing changes
    u1 = undo_count(E)
    for bad, words in (({"nodes": [{"id": "n1", "type": "blur"}]}, ["corrector"]),
                       ({"nodes": [{"id": "a", "type": "corrector"}, {"id": "a", "type": "corrector"}]}, ["duplicate"]),
                       ({"nodes": [{"id": "a", "type": "corrector", "params": {"saturation": "x"}}]}, ["number"])):
        data, is_err = call(c, "set_clip_grade", {"clipId": "v1", "grade": bad})
        check(is_err and err_code(data) == "invalid_argument" and all(w in err_msg(data).lower() for w in words),
              f"set_clip_grade rejects {json.dumps(bad)[:60]}: {err_msg(data)[:90]!r}")
    data, is_err = call(c, "set_clip_grade", {"clipId": "nope", "grade": None})
    check(is_err and err_code(data) == "not_found", "set_clip_grade: unknown clip -> not_found")
    check(undo_count(E) == u1, "rejected grades changed nothing (no undo step)")
    # remove (null), undo brings it back
    ok("set_clip_grade", {"clipId": "v1", "grade": None}, "grade removed (null)")
    check(call(c, "get_clip", {"clipId": "v1"})[0]["clip"].get("grade") is None, "get_clip: grade null after removal")
    data = call(c, "get_timeline", {})[0]
    check("v1" not in data.get("grades", {}), "get_timeline: no grades entry after removal")
    call(c, "undo", {})
    check((call(c, "get_clip", {"clipId": "v1"})[0]["clip"].get("grade") or {}).get("enabled") is True,
          "undo of the removal restores the grade")
    ok("set_clip_grade", {"clipId": "v1", "grade": {"nodes": []}}, "empty node list removes the grade")
    check(call(c, "get_clip", {"clipId": "v1"})[0]["clip"].get("grade") is None, "empty grade = no grade")
    ae = ok("add_effect", {"clipIds": ["v2"], "effect": {"type": "brightness", "params": {"brightness": 0.4}}},
            "brightness on v2")
    fx = [e for e in call(c, "get_clip", {"clipId": "v2"})[0]["clip"]["effects"] if e["type"] == "brightness"]
    fid = fx[0]["id"] if fx else "?"
    # the result carries the new effect id (created.effects), the same one get_clip shows
    ce = ae.get("created", {}).get("effects", [])
    check(len(ce) == 1 and ce[0]["clipId"] == "v2" and ce[0]["effectId"] == fid and ce[0]["type"] == "brightness",
          f"add_effect result: created.effects [{{v2, {fid}, brightness}}] ({ce})")
    # two clips, one call: one entry per clip, distinct ids
    ae2 = call(c, "add_effect", {"clipIds": ["v1", "v2"], "effect": {"type": "contrast", "params": {"contrast": 0.5}}})[0]
    ce2 = ae2.get("created", {}).get("effects", [])
    check(sorted(x["clipId"] for x in ce2) == ["v1", "v2"] and len({x["effectId"] for x in ce2}) == 2,
          f"add_effect on 2 clips: one new id per clip ({ce2})")
    for x in ce2:
        call(c, "remove_effect", {"clipId": x["clipId"], "effectId": x["effectId"]})
    engine_idle(E)
    s0 = stats(E)
    ok("set_effect_params", {"clipId": "v2", "effectId": fid, "params": {"brightness": 0.7}}, "brightness 0.7")
    engine_idle(E)
    d = dbg(E, "v2", fid, "brightness", [])
    s1 = stats(E)
    check(near(d.get("value"), 0.7, 1e-6) and s1["fullRebuilds"] == s0["fullRebuilds"],
          f"engine brightness 0.7 in place ({d.get('value')}, rebuilds {s0['fullRebuilds']}->{s1['fullRebuilds']})")
    ok("set_effect_enabled", {"clipId": "v2", "effectId": fid, "enabled": False}, "disabled")
    ok("remove_effect", {"clipId": "v2", "effectId": fid}, "removed")
    ok("set_clip_effects", {"clipId": "v2", "effects": [{"type": "gamma", "params": {"gamma": 1.5}}]}, "gamma stack")
    ok("set_clip_effects", {"clipId": "v2", "effects": []}, "empty stack")
    ok("split_clips", {"trackId": "A2", "at_s": 4.0}, "split A2 at 4 s",
       lambda d: len(d["created"]["clips"]) >= 1 and d["at_tc"] == "00:00:04:00")
    ok("delete_clips", {"clipIds": ["v2"], "ripple": False}, "v2 deleted", lambda d: "v2" in d["removed"]["clips"])
    call(c, "set_playhead", {"position_tc": "00:00:06:00"})
    E.exec(f"{P}.activeTrackId = 'V1'; return true;")
    ok("trim_to_playhead", {"side": "end"}, "trim V1 at 6 s",
       lambda d: d["at_tc"] == "00:00:06:00" and d["at_frame"] == 144)
    data = ok("add_track", {"type": "audio", "name": "AI track"}, "audio track", lambda d: len(d["trackIds"]) == 1)
    tid = data.get("trackIds", ["?"])[0]
    ok("set_track", {"trackId": tid, "muted": True}, "muted")
    ok("delete_tracks", {"trackIds": [tid]}, "deleted", lambda d: tid in d["trackIds"])
    rev = call(c, "get_status")[0]["revision"]
    data, is_err = call(c, "set_track", {"trackId": "A2", "pan": -0.5, "expectedRevision": rev - 1})
    check(is_err and err_code(data) == "conflict" and near(track_prop(E, "A2", "pan"), 0.0),
          "stale expectedRevision -> conflict, nothing changed")
    ok("set_track", {"trackId": "A2", "pan": -0.5, "expectedRevision": rev}, "current expectedRevision accepted")
    hist, _ = call(c, "get_undo_history", {"limit": 50})
    ai = [e for e in hist["undo"] if e["source"] == "ai"]
    check(len(hist["undo"]) == undo_count(E) - 0 or len(hist["undo"]) >= 13, f"history lists the steps ({len(hist['undo'])})")
    check(all(e["label"].startswith("AI: ") and e["clientName"] == CLIENT and e["time"] for e in ai) and len(ai) >= 13,
          f"every AI step labelled 'AI: ' and attributed ({len(ai)})")
    undo_to(c, E, u0)
    engine_idle(E)
    check(state(E) == st0, "undo back to the start: model identical")
    data, is_err = call(c, "undo", {})
    check(not is_err and data.get("applied") is False or is_err, "nothing left to undo is reported, not a crash")


# ---------------------------------------------------------------- 7
def section_queue(c, E):
    log("== 7: edit queue")
    engine_idle(E)
    u0 = undo_count(E)
    order0 = len(c.response_order)
    ids = ["q1", "q2", "q3", "q4"]
    msgs = [("set_playhead", {"position_s": 30.0}), ("set_track", {"trackId": "A2", "volume": 0.5}),
            ("set_playhead", {"position_s": 31.0}), ("set_track", {"trackId": "A2", "volume": 0.6})]
    for rid, (n, a) in zip(ids, msgs):
        c._send({"jsonrpc": "2.0", "id": rid, "method": "tools/call", "params": {"name": n, "arguments": a}})
    res = [c.wait_response(r, 20)["result"] for r in ids]
    got = [x for x in c.response_order[order0:] if x in ids]
    check(all(not r.get("isError") for r in res) and got == ids, f"pipelined edits answered in FIFO order {got}")
    check(near(track_prop(E, "A2", "volume"), 0.6) and E.eval(f"{ENG}.position") == 31000,
          "final state = last call (A2 0.6, playhead 31 s)")
    undo_to(c, E, u0)

    # A pause arriving while a step runs: that step completes, the queued one is refused.
    E.exec("AiControl.testPauseDuringNextToolCall(); return true;")
    c._send({"jsonrpc": "2.0", "id": "p1", "method": "tools/call",
             "params": {"name": "set_playhead", "arguments": {"position_s": 40.0}}})
    c._send({"jsonrpc": "2.0", "id": "p2", "method": "tools/call",
             "params": {"name": "set_track", "arguments": {"trackId": "A2", "volume": 0.3}}})
    r1, r2 = c.wait_response("p1", 20)["result"], c.wait_response("p2", 20)["result"]
    p2 = json.loads(r2["content"][0]["text"])
    check(not r1.get("isError") and r2.get("isError") and p2["error"]["code"] == "paused"
          and near(track_prop(E, "A2", "volume"), 1.0) and undo_count(E) == u0,
          f"running step finished, queued step refused with paused ({p2.get('error', {}).get('code')})")
    E.exec("AiControl.paused = false; return true;")
    wait_until(lambda: E.eval("AiControl.paused") is False, 5, "resumed")

    # notifications/cancelled for a queued call: never runs, no response.
    c._send({"jsonrpc": "2.0", "id": "c1", "method": "tools/call",
             "params": {"name": "set_playhead", "arguments": {"position_s": 45.0}}})
    c._send({"jsonrpc": "2.0", "id": "c2", "method": "tools/call",
             "params": {"name": "set_track", "arguments": {"trackId": "A2", "volume": 0.2}}})
    c.notify("notifications/cancelled", {"requestId": "c2", "reason": "test"})
    c.wait_response("c1", 20)
    try:
        c.wait_response("c2", 2)
        got_resp = True
    except McpError:
        got_resp = False
    check(not got_resp and near(track_prop(E, "A2", "volume"), 1.0) and undo_count(E) == u0,
          "cancelled queued call: not run, no response")
    engine_idle(E)


# ---------------------------------------------------------------- 8
def section_busy(c, E):
    log("== 8: busy guard with modal dialogs open")
    u0 = undo_count(E)
    E.exec("noGPUDialog.open(); return true;")
    wait_until(lambda: E.eval("noGPUDialog.opened") is True, 5, "in-scene modal Dialog open")
    data, is_err = call(c, "set_track", {"trackId": "A2", "volume": 0.5})
    check(is_err and err_code(data) == "busy" and data["error"].get("details", {}).get("reason") == "modal_popup_open",
          f"modal Dialog open -> busy modal_popup_open ({err_msg(data)})")
    data, is_err = call(c, "set_keyframes", {"clipId": "m1", "effectId": "fx_vol_1", "param": "volume",
                                             "keyframes": [{"time_s": 60, "value": 0.5}]})
    check(is_err and err_code(data) == "busy", "keyframes too")
    data, is_err = call(c, "list_clips", {"limit": 1})
    check(not is_err, "reads still work")
    data, is_err = call(c, "set_playhead", {"position_s": 3.0})
    check(not is_err, "set_playhead is not blocked by a dialog (no model change)")
    E.exec("noGPUDialog.close(); return true;")
    wait_until(lambda: E.eval("noGPUDialog.visible") is False, 5, "Dialog closed")
    data, is_err = call(c, "set_track", {"trackId": "A2", "volume": 0.5})
    check(not is_err and data["applied"], "closed -> edit works")
    call(c, "undo", {})

    E.exec("aboutWindow.show(); return true;")
    wait_until(lambda: E.eval("aboutWindow.visible") is True, 5, "application-modal About window")
    E.settle()
    data, is_err = call(c, "set_track", {"trackId": "A2", "volume": 0.5})
    check(is_err and err_code(data) == "busy" and data["error"].get("details", {}).get("reason") == "modal_dialog_open",
          f"modal window -> busy modal_dialog_open ({err_code(data)}, {(data or {}).get('error', {}).get('details')})")
    E.exec("aboutWindow.close(); return true;")
    wait_until(lambda: E.eval("aboutWindow.visible") is False, 5, "About closed")
    check(undo_count(E) == u0, "no step left behind")


# ---------------------------------------------------------------- 9
def section_fps2997(c, E, path):
    log("== 9: 29.97 fps fixture")
    E.load_project(path, 2)
    engine_idle(E)
    fps = 30000 / 1001
    data, is_err = call(c, "get_status")
    check(near(data["playback"]["fps"], fps, 1e-6) and data["playback"]["fpsText"] == "29.97002997",
          f"get_status fps {data['playback'].get('fps')} / {data['playback'].get('fpsText')}")
    data, is_err = call(c, "set_playhead", {"position_tc": "00:00:05:15"})
    check(not is_err and data["position_frame"] == 165 and near(data["position_s"], 165 / fps)
          and data["position_tc"] == "00:00:05:15", f"tc 00:00:05:15 -> frame 165 = {165 / fps:.6f} s ({data})")
    check(abs(E.eval(f"{ENG}.position") - 165 / fps * 1000) <= 1, "engine at that frame (ms precision)")
    u0 = undo_count(E)
    shapes = []
    for args in ({"at_tc": "00:00:05:15"}, {"at_frame": 165}, {"at_s": 5.505}):
        data, is_err = call(c, "split_clips", dict(args, clipIds=["x1"]))
        check(not is_err and data["at_frame"] == 165 and data["at_tc"] == "00:00:05:15",
              f"split {args} -> frame 165")
        shapes.append(shape(E))
        undo_to(c, E, u0)
    check(shapes[0] == shapes[1] == shapes[2], "29.97: three forms, same split")
    data, is_err = call(c, "split_clips", {"at_tc": "00:00:05:30", "clipIds": ["x1"]})
    check(is_err and "29.97" in err_msg(data), f"FF 30 refused at 29.97 ({err_msg(data)[:120]!r})")
    data, is_err = call(c, "set_keyframes", {"clipId": "y1", "effectId": "fx_vol_2", "param": "volume",
                                             "keyframes": [{"time_tc": "00:00:02:00", "value": 0.5},
                                                           {"time_frame": 90, "value": 1.0}]})
    k = (data or {}).get("keyframes", [])
    check(not is_err and len(k) == 2 and near(k[0]["time_s"], 2.002) and k[0]["time_tc"] == "00:00:02:00"
          and k[1]["frame"] == 90 and near(k[1]["time_s"], 3.003), f"keyframes at 29.97 ({k})")
    engine_idle(E)
    d = dbg(E, "y1", "fx_vol_2", "volume", [2.002, 2.5025, 3.003])
    check(d["animated"] and all(near(a, b, 1e-4) for a, b in zip(d["values"], [0.5, 0.75, 1.0])),
          f"engine at 29.97 ({d.get('values')})")
    undo_to(c, E, u0)


# ---------------------------------------------------------------- 10
def section_approval_modal():
    log("== 10: approval prompt with modal dialogs open")
    AP = Instance("AP", (), {"GCS_MCP_ASK": "1"}).start().wait_mcp()
    relays = []
    try:
        AP.activate()
        wait_until(lambda: AP.eval("root.active") is True, 10, "AP active")
        AP.exec("noGPUDialog.open(); return true;")
        wait_until(lambda: AP.eval("noGPUDialog.opened") is True, 5, "modal Dialog open")
        prev = [None]

        def stable():
            cur = AP.eval("'' + root.activeFocusItem")
            same = cur == prev[0]
            prev[0] = cur
            return same
        wait_until(stable, 10, "focus settled", poll=0.5)
        focus0 = AP.eval("'' + root.activeFocusItem")
        r = McpStdioClient(relay_cmd("--pid", str(AP.pid)), env=relay_env(),
                           stderr_path=os.path.join(OUT_DIR, "mcp_edits_ap1.stderr.log"))
        relays.append(r)
        r.initialize(name="claude-modal")
        wait_until(lambda: AP.eval("AiControl.approvalPending") is True, 10, "prompt pending")
        AP.settle()
        check(AP.eval("aiApprovalPrompt.opened") is True and AP.eval("aiApprovalWindow.visible") is False,
              "in-window prompt shown above the modal Dialog")
        focus1 = AP.eval("'' + root.activeFocusItem")
        check(focus1 == focus0, f"prompt took no keyboard focus ({focus0} -> {focus1})")
        AP.api.screenshot(os.path.join(OUT_DIR, "approval_over_modal_dialog.png"))
        click_item(AP, "aiApprovalPrompt.allowButton", "Allow (over the modal Dialog)")
        wait_until(lambda: "claude-modal" in AP.eval("AiControl.approvedClients"), 5, "approved by click")
        check(True, "Allow clicked through while the modal Dialog is open")
        check(AP.eval("noGPUDialog.opened") is True, "the Dialog stayed open")
        AP.exec("noGPUDialog.close(); return true;")

        AP.exec("aboutWindow.show(); return true;")
        wait_until(lambda: AP.eval("aboutWindow.visible") is True, 5, "modal About window")
        AP.settle()
        r2 = McpStdioClient(relay_cmd("--pid", str(AP.pid)), env=relay_env(),
                            stderr_path=os.path.join(OUT_DIR, "mcp_edits_ap2.stderr.log"))
        relays.append(r2)
        active0 = xdo("getactivewindow")
        r2.initialize(name="claude-modal-2")
        wait_until(lambda: AP.eval("AiControl.approvalPending") is True, 10, "prompt pending")
        wait_until(lambda: AP.eval("aiApprovalWindow.visible") is True, 5, "prompt window over the modal window")
        AP.settle()
        check(xdo("getactivewindow") == active0, "prompt window did not take activation")
        AP.api.screenshot(os.path.join(OUT_DIR, "approval_over_modal_window.png"))
        click_item(AP, "aiApprovalWindow.allowButton", "Allow (modal window open)")
        wait_until(lambda: "claude-modal-2" in AP.eval("AiControl.approvedClients"), 5, "approved by click")
        check(True, "Allow clicked while the application-modal window is open")
        wait_until(lambda: AP.eval("aiApprovalWindow.visible") is False, 5, "prompt window gone")
        AP.exec("aboutWindow.close(); return true;")

        # ---- 11 indicator rules (same instance)
        log("== 11: AI indicator visibility rules")
        AP.exec("AiControl.enableForNewWindows = true; AiControl.serverEnabled = false; return true;")
        wait_until(lambda: AP.eval("AiControl.state") == "off", 5, "server off")
        check(AP.eval("aiStatusIndicator.visible") is True and AP.eval("aiStatusIndicator.label") == "AI off"
              and AP.eval("aiStatusIndicator.children[0].opacity") < 1, "enabled in Settings, off here -> dimmed 'AI off'")
        AP.exec("AiControl.enableForNewWindows = false; return true;")
        check(AP.eval("aiStatusIndicator.visible") is False, "disabled in Settings and off -> hidden")
        AP.exec("AiControl.serverEnabled = true; return true;")
        wait_until(lambda: AP.eval("AiControl.state") != "off", 5, "server on")
        check(AP.eval("aiStatusIndicator.visible") is True, "server on (even with Settings default off) -> shown")
        AP.exec("AiControl.enableForNewWindows = true; return true;")
    finally:
        for r in relays:
            r.close()
        AP.quit()


# ---------------------------------------------------------------- 12
def section_empty_env(E):
    log("== 12: relay with an empty environment")
    env = {"HOME": os.environ["HOME"], "XDG_RUNTIME_DIR": os.environ["XDG_RUNTIME_DIR"]}
    r = McpStdioClient(relay_cmd("--pid", str(E.pid)), env=env,
                       stderr_path=os.path.join(OUT_DIR, "mcp_edits_emptyenv.stderr.log"))
    try:
        info = r.initialize(name="empty-env")
        tools = r.list_tools()
        data, is_err, _ = r.call_tool("get_status")
        check(info.get("serverInfo") and len(tools) == mcp_env.TOOL_COUNT and not is_err and data["project"]["open"] is True,
              "env -i HOME XDG_RUNTIME_DIR gpu-cine-studio --mcp: initialize, every tool, get_status")
    finally:
        r.close()
    rp = subprocess.run(["readelf", "-d", mcp_env.APP_BIN], capture_output=True, text=True).stdout
    check("(RPATH)" in rp and "(RUNPATH)" not in rp, "binary carries DT_RPATH (covers transitive deps)")


def main():
    fx_dir = tempfile.mkdtemp(prefix="efx.", dir=RUN_DIR)
    p24, p2997 = edits_fixture.make(fx_dir)
    mcp_env.remove_autosaves(fx_dir)
    E = Instance("E").start().wait_mcp()
    c = McpStdioClient(relay_cmd("--pid", str(E.pid)), env=relay_env(),
                       stderr_path=os.path.join(OUT_DIR, "mcp_edits_relay.stderr.log"))
    try:
        c.initialize(name=CLIENT)
        tools = c.list_tools()
        section_schemas(tools)
        E.load_project(p24, 4)
        E.settle()
        engine_idle(E)
        st0 = state(E)
        section_strict(c, E)
        section_time24(c, E)
        section_playhead(c, E)
        section_keyframes(c, E)
        section_tools(c, E)
        section_queue(c, E)
        section_busy(c, E)
        check(state(E) == st0, "24 fps project back at its loaded state")
        section_empty_env(E)
        section_fps2997(c, E, p2997)
    finally:
        c.close()
        E.quit()
        mcp_env.remove_autosaves(fx_dir)
    section_approval_modal()

    log("")
    log(f"=== {PASSES[0]} passed, {len(FAILS)} failed ===")
    for f in FAILS:
        log(f"  FAIL {f}")
    sys.exit(1 if FAILS else 0)


if __name__ == "__main__":
    main()
