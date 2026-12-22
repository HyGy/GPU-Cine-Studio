#!/usr/bin/env python3
"""preview_frame (MCP tool) and the engine seams under it.

Run: tests/mcp/run_mcp_test.sh test_mcp_preview.py        (GCS_GL_TIMELINE=1|0)

  a  engine seams: set_playhead lands INSIDE the requested frame at 29.97
     (round-up to the ms), seekSerial / previewSettled / lastCanvasPtsNs,
     transientSeek stops the timeline auto-scroll
  b  one frame: red / blue / dissolve midpoint / keyframed brightness, the
     result shape (frames[], image content items, structuredContent),
     jpeg + png, maxDimension, tc / frame / seconds forms, past the end
  c  pixels: a full-size png == grabCanvasFrame (the preview sink's own
     frame) byte for byte, at the dissolve and at two keyframe times
  d  nothing changes: playhead, revision, undo history, unsaved flag,
     timeline view; restorePlayhead:false; a pending edit is waited for
  e  window minimised: works, window stays minimised, focus unchanged
  f  playing: a time argument is `busy`/playing, no time = the frame shown
  g  `times` (3 frames in order, 9 -> invalid_argument), argument errors
  h  two sessions at once; AI pause -> `paused`; read-only mode lists it
  i  no project -> no_project; Logging workspace: still delivers (sink stays
     installed) or preview_unavailable, never switches workspace
  j  GST_TRACERS=leaks: the probe leaks no GstSample / GstBuffer (vs a control run)
"""
import base64
import json
import math
import os
import re
import signal
import subprocess
import sys
import tempfile
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

import mcp_env  # noqa: E402
from mcp_env import Instance, log, relay_cmd, relay_env, wait_until, OUT_DIR, RUN_DIR  # noqa: E402
from mcp_stdio_client import McpStdioClient  # noqa: E402
import png_decode  # noqa: E402
import preview_fixture  # noqa: E402
import schema_check  # noqa: E402

FAILS = []
PASSES = [0]
P = "root.timelinePanelRef"
E = "root.timelineEngineRef"
CLIENT = "claude-code"
FPS = 25
XENV = {**os.environ, "DISPLAY": mcp_env.DISPLAY}
SCHEMA = {}


def check(cond, what):
    if cond:
        PASSES[0] += 1
        log(f"  ok   {what}")
    else:
        FAILS.append(what)
        log(f"  FAIL {what}")
    return cond


def xdo(*args):
    return subprocess.run(["xdotool", *args], env=XENV, capture_output=True, text=True, timeout=15).stdout.strip()


def call(c, name, args=None, timeout=40.0):
    data, is_err, raw = c.call_tool(name, args if args is not None else {}, timeout=timeout)
    return data, is_err


def look(c, args=None, timeout=40.0):
    """preview_frame -> (data, is_err, [(mime, bytes)], t_seconds)."""
    t0 = time.monotonic()
    r = c.request("tools/call", {"name": "preview_frame", "arguments": args or {}}, timeout)
    dt = time.monotonic() - t0
    res = r["result"]
    text = next((x["text"] for x in res["content"] if x["type"] == "text"), None)
    data = res.get("structuredContent")
    if data is None and text:
        data = json.loads(text)
    imgs = [(x["mimeType"], base64.b64decode(x["data"])) for x in res["content"] if x["type"] == "image"]
    if not res.get("isError") and SCHEMA:
        probs = schema_check.validate(SCHEMA, data)
        if probs:
            check(False, f"preview_frame result matches its outputSchema: {probs[:3]}")
    return data, bool(res.get("isError")), imgs, dt


def err_code(data):
    return (data or {}).get("error", {}).get("code")


def idle(inst, what="engine idle"):
    wait_until(lambda: inst.eval(f"{E} && {E}.commitStats().inFlight === false && {E}.previewSettled()"), 30, what)


def start_client(inst, tag):
    c = McpStdioClient(relay_cmd("--pid", str(inst.pid)), env=relay_env(),
                       stderr_path=os.path.join(OUT_DIR, f"mcp_preview_{tag}.stderr.log"))
    c.initialize(name=CLIENT)
    return c


def mixed(m):
    """A red/blue dissolve: both channels clearly present, no green."""
    return m[0] > 25 and m[2] > 60 and m[1] < 40 and m[0] < 230 and m[2] < 230


def rgb_of(img):
    return png_decode.decode(img[1])


def near_rgb(rgb, want, tol=40):
    if isinstance(rgb, tuple):
        rgb = rgb[2]
    m = png_decode.mean_rgb(rgb)
    return all(abs(a - b) <= tol for a, b in zip(m, want)), tuple(round(x) for x in m)


def engine_grab(inst, frame, path, fps=FPS):
    """The preview sink's own frame, the render_equiv way: accurate seek to
    the middle of the frame, wait for it, grabCanvasFrame."""
    inst.exec(f"{E}.seek({(2 * frame + 1) * 1000 // (2 * fps)}); return true;")
    info = {}

    def ok():
        nonlocal info
        j = inst.eval(f"{E}.grabCanvasFrame({json.dumps(path)})")
        if not j:
            return False
        info = json.loads(j)
        return info["pts"] * fps // 1000000000 == frame and inst.eval(f"{E}.previewSettled()")
    wait_until(ok, 20, f"preview frame {frame}")
    inst.settle(f"{E}.previewSettled()", 10)
    ok()
    with open(path, "rb") as f:
        raw = f.read()
    return info, raw


def rgba_to_rgb(raw):
    out = bytearray()
    for i in range(0, len(raw), 4):
        out += raw[i:i + 3]
    return bytes(out)


# ---------------------------------------------------------------- a
def section_seams(c, inst, fps_num, fps_den):
    log("== a: engine seams (29.97)")
    idle(inst)
    ser0 = inst.eval(f"{E}.seekSerial()")
    for n in (1, 2, 3, 29, 30, 31, 33, 100, 298):
        s0 = inst.eval(f"{E}.seekSerial()")
        data, is_err = call(c, "set_playhead", {"position_frame": n})
        ms = inst.eval(f"{E}.position")
        got = ms * fps_num // (fps_den * 1000)
        check(not is_err and got == n and data["position_frame"] == n and data["settled"] is True,
              f"set_playhead frame {n} lands in frame {n} ({ms} ms -> frame {got})")
        check(inst.eval(f"{E}.seekSerial()") == s0 + 1, f"frame {n}: exactly one seek counted")
    idle(inst)
    check(inst.eval(f"{E}.previewSettled()") is True, "previewSettled() true when idle")
    pts = inst.eval(f"{E}.lastCanvasPtsNs()")
    check(pts is not None and pts >= 0, f"lastCanvasPtsNs() readable ({pts})")
    j = inst.eval(f"{E}.grabCanvasFrame('{RUN_DIR}/seam.raw')")
    check(bool(j) and json.loads(j)["pts"] == pts, "lastCanvasPtsNs() == grabCanvasFrame pts")
    check(inst.eval(f"{E}.seekSerial()") > ser0, "seekSerial moved")

    # transientSeek: no timeline auto-scroll for a probe's seek
    pps0 = inst.eval(f"{P}.pixelsPerSecond")
    inst.exec(f"{P}.pixelsPerSecond = 400; return true;")
    inst.settle(f"{E}.previewSettled()", 10)
    call(c, "set_playhead", {"position_s": 0.0})
    idle(inst)
    cx0 = inst.eval(f"{P}.tracksFlickable.contentX")
    inst.exec(f"{E}.transientSeek = true; return true;")
    call(c, "set_playhead", {"position_s": 9.0})
    idle(inst)
    cx1 = inst.eval(f"{P}.tracksFlickable.contentX")
    inst.exec(f"{E}.transientSeek = false; return true;")
    check(cx1 == cx0, f"transientSeek: timeline view stays put ({cx0} -> {cx1})")
    call(c, "set_playhead", {"position_s": 0.0})
    idle(inst)
    call(c, "set_playhead", {"position_s": 9.0})
    idle(inst)
    cx2 = inst.eval(f"{P}.tracksFlickable.contentX")
    check(cx2 > cx0, f"control: without transientSeek the view follows ({cx0} -> {cx2})")
    inst.exec(f"{P}.pixelsPerSecond = {pps0}; return true;")
    call(c, "set_playhead", {"position_s": 0.0})
    idle(inst)


# ---------------------------------------------------------------- b
def section_single(c, A):
    log("== b: one frame")
    idle(A)
    d, e, imgs, dt = look(c, {"time_s": 1.0})
    ok_shape = not e and len(imgs) == 1 and len(d["frames"]) == 1
    check(ok_shape, f"red frame: one image content item + frames[] ({dt:.2f} s)")
    if not ok_shape:
        return
    f = d["frames"][0]
    check(imgs[0][0] == "image/jpeg" and imgs[0][1][:2] == b"\xff\xd8" and d["format"] == "jpeg",
          "default format is jpeg")
    w, h, rgb = rgb_of(imgs[0])
    ok, m = near_rgb(rgb, (255, 0, 0), 45)
    check(ok and m[0] > 200, f"t=1 s is red (mean {m})")
    check(f["frame"] == 25 and f["ptsFrame"] == 25 and f["time_s"] == 1.0 and f["time_tc"] == "00:00:01:00"
          and f["clamped"] is False and f["bytes"] == len(imgs[0][1]),
          f"frame entry ({f})")
    check((f["width"], f["height"]) == (320, 180) == (w, h) and f["canvasWidth"] == 320 and f["canvasHeight"] == 180
          and d["previewScale"] == 1 and d["limitedByPreviewScale"] is False,
          "320x180 canvas: not upscaled by the default maxDimension 768, previewScale 1")
    check(d["fps"] == 25 and d["readback"] == "gl" and d["glTimeline"] is (os.environ.get("GCS_GL_TIMELINE") != "0")
          and d["playing"] is False and d["playheadRestored"] is True and d["revisionChanged"] is False
          and "restoreSkippedReason" not in d and "_content" not in d and "instance" in d,
          f"result fields (glTimeline {d.get('glTimeline')}, readback {d.get('readback')})")

    d, e, imgs, dt = look(c, {"time_frame": 75, "format": "png"})
    w, h, rgb = rgb_of(imgs[0])
    ok, m = near_rgb(rgb, (0, 0, 255), 45)
    check(not e and imgs[0][0] == "image/png" and imgs[0][1][:4] == b"\x89PNG" and ok and d["frames"][0]["frame"] == 75,
          f"time_frame 75 png is blue (mean {m})")
    d, e, imgs, dt = look(c, {"time_tc": "00:00:03:00", "maxDimension": 160})
    w, h, rgb = rgb_of(imgs[0])
    check(not e and (w, h) == (160, 90) and d["frames"][0]["width"] == 160 and d["frames"][0]["frame"] == 75
          and d["frames"][0]["canvasWidth"] == 320,
          f"time_tc 00:00:03:00, maxDimension 160 -> {w}x{h}")
    d, e, imgs, dt = look(c, {"time_s": 2.0, "format": "png"})
    w, h, rgb = rgb_of(imgs[0])
    m = png_decode.mean_rgb(rgb)
    check(not e and mixed(m) and d["frames"][0]["frame"] == 50,
          f"dissolve midpoint (t=2 s) is a red/blue mix (mean {tuple(round(x) for x in m)})")
    # keyframed brightness (clip k1 5..9 s, kf 0.2 -> 0.8 over 4 s): two times differ
    d1, _e1, i1, _ = look(c, {"time_s": 5.5, "format": "png"})
    d2, _e2, i2, _ = look(c, {"time_s": 8.5, "format": "png"})
    m1 = png_decode.mean_rgb(rgb_of(i1[0])[2])
    m2 = png_decode.mean_rgb(rgb_of(i2[0])[2])
    check(m1[1] > 40 and m2[1] > 40 and sum(abs(a - b) for a, b in zip(m1, m2)) > 15,
          f"keyframed brightness differs between 5.5 s and 8.5 s ({tuple(round(x) for x in m1)} vs "
          f"{tuple(round(x) for x in m2)})")
    d, e, imgs, dt = look(c, {"time_s": 500.0, "format": "png"})
    check(not e and d["frames"][0]["clamped"] is True and d["frames"][0]["frame"] == d["frames"][0]["ptsFrame"]
          and d["frames"][0]["frame"] < 500 * FPS, f"past the end -> last frame {d['frames'][0]['frame']} (clamped)")
    idle(A)


# ---------------------------------------------------------------- c
def section_pixels(c, A):
    log("== c: png == the preview sink's own frame")
    idle(A)
    for frame in (50, 137, 212, 25):
        d, e, imgs, dt = look(c, {"time_frame": frame, "format": "png", "maxDimension": 320})
        w, h, rgb = rgb_of(imgs[0])
        path = os.path.join(RUN_DIR, f"seam_{frame}.raw")
        info, raw = engine_grab(A, frame, path)
        same = (w, h) == (info["width"], info["height"]) and rgb == rgba_to_rgb(raw)
        diff = sum(1 for a, b in zip(rgb, rgba_to_rgb(raw)) if a != b) if not same else 0
        check(not e and same, f"frame {frame}: png RGB bytes == grabCanvasFrame ({diff} differing bytes)")
    idle(A)


# ---------------------------------------------------------------- d
def undo_count(inst):
    return inst.eval(f"{P}.undoCount")


def section_nothing_changes(c, A):
    log("== d: the project and the view stay as they were")
    A.exec(f"{P}.pixelsPerSecond = 400; return true;")
    A.settle(f"{E}.previewSettled()", 10)
    call(c, "set_playhead", {"position_s": 1.2})
    idle(A)
    A.exec(f"{P}.tracksFlickable.contentX = 40; return true;")
    ms0 = A.eval(f"{E}.position")
    st0 = call(c, "get_status")[0]
    u0, ser0 = undo_count(A), A.eval(f"{P}.serializeTimelineState()")
    cx0 = A.eval(f"{P}.tracksFlickable.contentX")
    d, e, imgs, dt = look(c, {"time_s": 8.5})
    st1 = call(c, "get_status")[0]
    check(not e and d["playheadRestored"] is True and A.eval(f"{E}.position") == ms0
          and st1["playback"]["position_s"] == st0["playback"]["position_s"],
          f"playhead back at {ms0} ms")
    check(st1["revision"] == st0["revision"] and d["revision"] == st0["revision"] and d["revisionChanged"] is False
          and undo_count(A) == u0 and A.eval(f"{P}.serializeTimelineState()") == ser0
          and st1["project"]["unsaved"] == st0["project"]["unsaved"],
          "revision, undo history, model and unsaved flag unchanged")
    check(A.eval(f"{P}.tracksFlickable.contentX") == cx0 and A.eval(f"{E}.transientSeek") is False,
          f"timeline view did not scroll ({cx0}), transientSeek cleared")
    check(st1["preview"]["probeActive"] is False, "get_status preview.probeActive false when idle")

    # restorePlayhead:false leaves it at the looked-at frame
    d, e, imgs, dt = look(c, {"time_s": 3.0, "restorePlayhead": False})
    pos = A.eval(f"{E}.position")
    check(not e and d["playheadRestored"] is False and d["restoreSkippedReason"] == "disabled"
          and abs(pos - 3000) < 40, f"restorePlayhead:false stays at the frame ({pos} ms)")
    # already at that frame: no movement needed, still right
    s0 = A.eval(f"{E}.seekSerial()")
    d, e, imgs, dt = look(c, {"time_s": 3.0})
    check(not e and d["playheadRestored"] is True and A.eval(f"{E}.seekSerial()") == s0,
          "looking at the frame the playhead is on does not seek at all")
    call(c, "set_playhead", {"position_s": 1.2})
    idle(A)

    # a pending edit is waited for: the brightness effect of k1 switched off
    # just before the look - the frame must show the unprocessed green
    d0, _e0, i0, _ = look(c, {"time_s": 8.5, "format": "png"})
    m0 = png_decode.mean_rgb(rgb_of(i0[0])[2])
    r, is_err = call(c, "set_effect_enabled", {"clipId": "k1", "effectId": "fx_br_1", "enabled": False})
    d1, e1, i1, _ = look(c, {"time_s": 8.5, "format": "png"})
    m1 = png_decode.mean_rgb(rgb_of(i1[0])[2])
    check(not is_err and not e1 and m1[0] < 25 and m1[2] < 25 and m1[1] > 100 and sum(abs(a - b) for a, b in zip(m0, m1)) > 15,
          f"look right after an edit shows the edited state (before {tuple(round(x) for x in m0)}, "
          f"after {tuple(round(x) for x in m1)})")
    r, is_err = call(c, "undo", {})
    check(not is_err, "undo of the test edit")
    idle(A)
    A.exec(f"{P}.tracksFlickable.contentX = 0; {P}.pixelsPerSecond = 60; return true;")
    call(c, "set_playhead", {"position_s": 0.0})
    idle(A)


# ---------------------------------------------------------------- e
def section_minimised(c, A):
    log("== e: window minimised")
    idle(A)
    wid = A.window_id()
    xdo("windowminimize", wid)
    wait_until(lambda: call(c, "get_status")[0]["preview"]["minimized"] is True, 10, "minimised")
    time.sleep(0.5)
    active0 = xdo("getactivewindow")
    for t, want in ((1.0, (255, 0, 0)), (3.0, (0, 0, 255))):
        d, e, imgs, dt = look(c, {"time_s": t})
        if e or not imgs:
            check(False, f"minimised look at {t} s: {d}")
            continue
        ok, m = near_rgb(rgb_of(imgs[0]), want, 45)
        check(ok and dt < 3.0, f"minimised: t={t} s correct colour {m} in {dt:.2f} s")
    check(call(c, "get_status")[0]["preview"]["minimized"] is True, "window is still minimised")
    check(xdo("getactivewindow") == active0, "active window unchanged by the look")
    xdo("windowmap", wid)
    xdo("windowactivate", "--sync", wid)
    wait_until(lambda: call(c, "get_status")[0]["preview"]["minimized"] is False, 10, "restored")
    idle(A)


# ---------------------------------------------------------------- f
def section_playing(c, A):
    log("== f: playing")
    idle(A)
    call(c, "set_playhead", {"position_s": 0.5})
    A.exec(f"{E}.play(); return true;")
    wait_until(lambda: A.eval(f"{E}.playing") is True, 10, "playing")
    d, e, imgs, dt = look(c, {"time_s": 3.0})
    check(e and err_code(d) == "busy" and d["error"]["details"]["reason"] == "playing"
          and A.eval(f"{E}.playing") is True, f"time argument while playing -> busy/playing ({err_code(d)})")
    d, e, imgs, dt = look(c, {"format": "png"})
    check(not e and len(imgs) == 1 and d["playing"] is True and A.eval(f"{E}.playing") is True
          and d["frames"][0]["frame"] == d["frames"][0]["ptsFrame"] and d["playheadRestored"] is True,
          f"no time while playing -> the frame shown now (frame {d['frames'][0]['frame'] if not e else '?'}), playback goes on")
    A.exec(f"{E}.pause(); return true;")
    wait_until(lambda: A.eval(f"{E}.playing") is False and A.eval(f"{E}.previewSettled()"), 10, "paused")
    # no time, paused: the frame shown
    call(c, "set_playhead", {"position_s": 3.0})
    idle(A)
    s0 = A.eval(f"{E}.seekSerial()")
    d, e, imgs, dt = look(c, {})
    ok, m = near_rgb(rgb_of(imgs[0]), (0, 0, 255), 45)
    check(not e and ok and A.eval(f"{E}.seekSerial()") == s0 and d["frames"][0]["frame"] == 75,
          "no time, paused: the frame shown (no seek), blue")
    call(c, "set_playhead", {"position_s": 0.0})
    idle(A)


# ---------------------------------------------------------------- g
def section_times(c, A):
    log("== g: times[] and argument errors")
    idle(A)
    call(c, "set_playhead", {"position_s": 0.4})
    idle(A)
    ms0 = A.eval(f"{E}.position")
    s0 = call(c, "get_status")[0]["revision"]
    d, e, imgs, dt = look(c, {"times": [{"time_s": 1.0}, {"time_frame": 50}, {"time_tc": "00:00:03:00"}],
                              "format": "png"})
    ms = [png_decode.mean_rgb(rgb_of(i)[2]) for i in imgs]
    cols = [(len(ms) == 3 and near_rgb(rgb_of(imgs[0]), (255, 0, 0), 45)[0], ms[0] if ms else None),
            (len(ms) == 3 and mixed(ms[1]), ms[1] if ms else None),
            (len(ms) == 3 and near_rgb(rgb_of(imgs[2]), (0, 0, 255), 45)[0], ms[2] if ms else None)]
    check(not e and len(imgs) == 3 and [f["frame"] for f in d["frames"]] == [25, 50, 75] and all(x[0] for x in cols)
          and d["playheadRestored"] is True and A.eval(f"{E}.position") == ms0,
          f"times[3]: red / mix / blue in order, one restore ({[tuple(round(v) for v in x[1]) for x in cols if x[1]]}, {dt:.2f} s)")
    d, e, imgs, dt = look(c, {"times": [{"time_s": 1.0}] * 9})
    check(e and err_code(d) == "invalid_argument" and not imgs, "9 times -> invalid_argument")
    d, e, imgs, dt = look(c, {"times": [{"time_s": 1.0}], "time_s": 2.0})
    check(e and err_code(d) == "invalid_argument", "times + time_s -> invalid_argument")
    d, e, imgs, dt = look(c, {"time_s": 1.0, "time_frame": 25})
    check(e and err_code(d) == "invalid_argument", "two time forms -> invalid_argument")
    d, e, imgs, dt = look(c, {"times": [{}]})
    check(e and err_code(d) == "invalid_argument", "empty times entry -> invalid_argument")
    d, e, imgs, dt = look(c, {"format": "gif"})
    check(e and err_code(d) == "invalid_argument", "format gif -> invalid_argument")
    d, e, imgs, dt = look(c, {"maxDimension": 10})
    check(e and err_code(d) == "invalid_argument", "maxDimension 10 -> invalid_argument")
    d, e, imgs, dt = look(c, {"time_tc": "00:00:03"})
    check(e and err_code(d) == "invalid_argument", "bad timecode -> invalid_argument")
    d, e, imgs, dt = look(c, {"time_s": -1})
    check(e and err_code(d) == "invalid_argument", "negative time -> invalid_argument")
    check(A.eval(f"{E}.position") == ms0 and call(c, "get_status")[0]["revision"] == s0, "errors moved nothing")
    # too large: 8 png frames at full size stay below 8 MiB, so force it with a tiny limit-free check:
    d, e, imgs, dt = look(c, {"times": [{"time_frame": 10 * i} for i in range(8)], "format": "png", "maxDimension": 320})
    check(not e and len(imgs) == 8, "8 frames in one call")


# ---------------------------------------------------------------- h
def section_sessions(c, A, c2):
    log("== h: two sessions, pause, read-only")
    idle(A)
    ms0 = A.eval(f"{E}.position")
    out = {}

    def run(key, cl, frames):
        res = []
        for fr in frames:
            res.append(look(cl, {"time_frame": fr, "format": "png"}))
        out[key] = res
    ta = threading.Thread(target=run, args=("a", c, [25, 75, 25]))
    tb = threading.Thread(target=run, args=("b", c2, [75, 25, 75]))
    ta.start()
    tb.start()
    ta.join(120)
    tb.join(120)
    good = True
    for key, want in (("a", [(255, 0, 0), (0, 0, 255), (255, 0, 0)]), ("b", [(0, 0, 255), (255, 0, 0), (0, 0, 255)])):
        for (d, e, imgs, dt), w in zip(out.get(key, []), want):
            good = good and not e and near_rgb(rgb_of(imgs[0]), w, 45)[0] and d["playheadRestored"] is True
    check(good and len(out.get("a", [])) == 3 and len(out.get("b", [])) == 3,
          "two sessions looking at once: all six frames correct")
    check(A.eval(f"{E}.position") == ms0, "playhead back after the interleaved calls")

    A.exec("AiControl.paused = true; return true;")
    wait_until(lambda: A.eval("AiControl.paused") is True, 5, "paused")
    s0 = A.eval(f"{E}.seekSerial()")
    d, e, imgs, dt = look(c, {"time_s": 1.0})
    check(e and err_code(d) == "paused" and A.eval(f"{E}.seekSerial()") == s0 and not imgs,
          "AI paused -> `paused`, nothing moved")
    A.exec("AiControl.paused = false; return true;")
    wait_until(lambda: A.eval("AiControl.paused") is False, 5, "resumed")
    A.exec("AiControl.readOnly = true; return true;")
    A.settle(f"{E}.previewSettled()", 10)
    names = [t["name"] for t in c.list_tools()]
    d, e, imgs, dt = look(c, {"time_s": 1.0})
    check("preview_frame" in names and "set_playhead" not in names and not e and len(imgs) == 1,
          "read-only mode: preview_frame listed and works, edit tools hidden")
    A.exec("AiControl.readOnly = false; return true;")
    A.settle(f"{E}.previewSettled()", 10)


# ---------------------------------------------------------------- i
def section_unavailable(c, A):
    log("== i: Logging workspace")
    idle(A)
    A.exec('root.currentWorkspace = "Logging"; return true;')
    wait_until(lambda: A.eval("root.currentWorkspace") == "Logging", 10, "Logging workspace")
    A.settle(f"{E}.previewSettled()", 10)
    ws0 = A.eval("root.currentWorkspace")
    d, e, imgs, dt = look(c, {"time_s": 1.0})
    # The engine keeps its preview sink installed while another workspace is
    # shown (empirical: the frame is still delivered), so the look works; a
    # missing sink would be preview_unavailable / no_preview_sink.
    ok = (not e and near_rgb(rgb_of(imgs[0]), (255, 0, 0), 45)[0]) or \
         (e and err_code(d) == "preview_unavailable" and d["error"]["details"]["reason"] == "no_preview_sink")
    check(ok and A.eval("root.currentWorkspace") == ws0,
          f"Logging workspace: correct frame or preview_unavailable ({'frame' if not e else err_code(d)}), workspace not switched")
    A.exec('root.currentWorkspace = "Editing"; return true;')
    wait_until(lambda: A.eval("root.currentWorkspace") == "Editing", 10, "Editing workspace")
    A.settle(f"{E}.previewSettled()", 10)
    idle(A)
    d, e, imgs, dt = look(c, {"time_s": 1.0})
    ok = (not e) and near_rgb(rgb_of(imgs[0]), (255, 0, 0), 45)[0]
    check(ok, f"back in Editing the look works again ({err_code(d) if e else 'ok'})")


def section_no_project():
    log("== i: no project")
    N = Instance("N").start().wait_mcp()
    c = start_client(N, "N")
    try:
        d, e, imgs, dt = look(c, {"time_s": 1.0})
        check(e and err_code(d) == "no_project", f"no project open -> no_project ({err_code(d)})")
        d, e, imgs, dt = look(c, {})
        check(e and err_code(d) == "no_project", "no project, no time -> no_project")
    finally:
        c.close()
        N.quit()


# ---------------------------------------------------------------- j
def leak_dump(inst, tag):
    """SIGUSR1 -> the leaks tracer lists the live objects; -> {type: count}."""
    with open(inst.log_path, "rb") as f:
        f.seek(0, 2)
        pos = f.tell()
    os.kill(inst.pid, signal.SIGUSR1)

    def read():
        with open(inst.log_path, "rb") as f:
            f.seek(pos)
            return f.read().decode("utf-8", "replace")
    text = wait_until(lambda: (lambda t: t if "object-alive" in t else None)(read()), 20, f"{tag}: leaks dump")
    time.sleep(1.0)
    text = read()
    counts = {}
    for m in re.finditer(r"object-alive, type-name=\(string\)(\w+)", text):
        counts[m.group(1)] = counts.get(m.group(1), 0) + 1
    return counts


def section_leaks(pa):
    log("== j: GST_TRACERS=leaks")
    inst = Instance("L", env={"GST_TRACERS": "leaks", "GST_DEBUG": "GST_TRACER:7", "GST_LEAKS_TRACER_SIG": "1"}).start().wait_mcp()
    c = start_client(inst, "L")
    try:
        inst.load_project(pa, 3)
        inst.settle(f"{E}.previewSettled()", 10)
        idle(inst)
        for i in range(3):   # warm up: first looks may create pools / caches
            look(c, {"time_frame": 11 * i, "maxDimension": 200})
        idle(inst)
        # control: the same 40 seeks without any look
        before = leak_dump(inst, "before")
        for i in range(40):
            call(c, "set_playhead", {"position_frame": (7 * i) % 100})
        idle(inst)
        mid = leak_dump(inst, "control")
        for i in range(40):
            d, e, imgs, dt = look(c, {"time_frame": (7 * i) % 100, "maxDimension": 200})
            if e:
                check(False, f"look {i} failed: {err_code(d)}")
                break
        idle(inst)
        after = leak_dump(inst, "after")
    finally:
        c.close()
        inst.quit()
    for kind in ("GstSample", "GstBuffer"):
        b0, m0, a1 = before.get(kind, 0), mid.get(kind, 0), after.get(kind, 0)
        log(f"  leaks tracer {kind}: {b0} alive -> {m0} after 40 seeks (control) -> {a1} after 40 looks")
        # live buffers fluctuate by a few (pools, queues); a leak adds >= 1 per look
        check(a1 - m0 <= 12, f"40 looks leave no more {kind} behind than 40 plain seeks ({m0} -> {a1})")
    check(sum(before.values()) > 50, f"the leaks tracer lists the live objects ({sum(before.values())})")


def main():
    fx_dir = tempfile.mkdtemp(prefix="pvx.", dir=RUN_DIR)
    pa, pb = preview_fixture.make(fx_dir)
    mcp_env.remove_autosaves(fx_dir)
    log(f"GCS_GL_TIMELINE={os.environ.get('GCS_GL_TIMELINE')}")
    with open(os.path.join(os.path.dirname(HERE), "..", "src", "core", "ai", "schemas", "preview_frame.json")) as f:
        SCHEMA.update(json.load(f)["outputSchema"])
    B = Instance("B").start().wait_mcp()
    c = start_client(B, "B")
    try:
        B.load_project(pb, 1)
        B.settle(f"{E}.previewSettled()", 10)
        section_seams(c, B, 30000, 1001)
    finally:
        c.close()
        B.quit()
        mcp_env.remove_autosaves(fx_dir)

    A = Instance("A").start().wait_mcp()
    c = start_client(A, "A")
    c2 = start_client(A, "A2")
    try:
        tools = c.list_tools()
        t = next((x for x in tools if x["name"] == "preview_frame"), None)
        check(t is not None and t["annotations"]["readOnlyHint"] is True and "outputSchema" in t
              and "image" in t["description"], "preview_frame is listed (readOnlyHint, outputSchema)")
        A.load_project(pa, 3)
        A.settle(f"{E}.previewSettled()", 10)
        idle(A)
        st0 = call(c, "get_status")[0]
        section_single(c, A)
        section_pixels(c, A)
        section_nothing_changes(c, A)
        section_minimised(c, A)
        section_playing(c, A)
        section_times(c, A)
        section_sessions(c, A, c2)
        section_unavailable(c, A)
    finally:
        c.close()
        c2.close()
        A.quit()
        mcp_env.remove_autosaves(fx_dir)
    section_no_project()
    section_leaks(pa)

    log("")
    log(f"=== {PASSES[0]} passed, {len(FAILS)} failed ===")
    for f in FAILS:
        log(f"  FAIL {f}")
    sys.exit(1 if FAILS else 0)


if __name__ == "__main__":
    main()
