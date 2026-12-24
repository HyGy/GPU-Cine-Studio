#!/usr/bin/env python3
"""MCP multiple-timeline tools (plan_timeline_impl_A.md "A" round):
list_timelines, switch_timeline, create_timeline (empty and duplicateOf),
rename_timeline, delete_timeline, plus the error messages.

Run: tests/mcp/run_mcp_test.sh test_mcp_timelines.py

Everything goes through the stdio relay (`gpu-cine-studio --mcp`) with typed
JSON arguments:
  1  list_timelines on a fresh (single-timeline) project
  2  create_timeline (empty) -> active, 0 clips
  3  create_timeline {duplicateOf} -> same clip count, fresh clip ids
  4  switch_timeline back and forth; get_timeline reports timelineId/name
  5  rename_timeline (and empty-name refusal)
  6  delete_timeline; the last timeline cannot be deleted
  7  unknown timelineId -> not_found naming the known ids
  8  create_timeline with settings (profile, fit, tracks, notes) + refusals
  9  set_timeline_settings on a stored and on the active timeline: profile,
     fit, notes; rescale_required / rescale true / false; Automatic refused
     on a timeline with clips; the Render tab follows the active profile
 10  create_timeline duplicate with another canvas size (rescale)
 11  get_undo_history / undo / redo follow the active timeline
 12  a timeline as a clip: add_clip(s) timelineId, reads, refusals, connected settings
"""
import json
import os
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


def err_msg(data):
    return (data or {}).get("error", {}).get("message", "")


def call(c, name, args=None):
    data, is_err, _ = c.call_tool(name, args if args is not None else {}, timeout=30.0)
    return data, is_err


def tl(c):
    """list_timelines -> (data, is_err)."""
    return call(c, "list_timelines")


def engine_idle(inst):
    wait_until(lambda: inst.eval(f"{ENG} && {ENG}.commitStats().inFlight === false && !{ENG}.isSeeking()"),
               30, "engine idle")


def clip_ids(inst):
    return inst.eval(f"(function(){{var m={P}.clipsModel;var r=[];for(var i=0;i<m.count;i++)r.push(m.get(i).clipId);return r;}})()")


def live_canvas(E):
    return E.eval(f"[{ENG}.canvasWidth, {ENG}.canvasHeight, String(Backend.getSetting('project/fps',''))]")


def v1_transform(E):
    return E.eval(f"(function(){{var fx={P}.clipEffects('v1');for(var i=0;i<fx.length;i++)"
                  "if(fx[i].type==='transform')return fx[i].params;return null})()")


def check_settings_tools(c, E):
    """8-10: create_timeline settings, set_timeline_settings."""
    # 8. create with settings
    data, is_err = call(c, "create_timeline", {"name": "Vertical", "width": 1080, "height": 1920, "fps": 30,
                                               "fit": {"scaling": "fill", "anchorV": "top"},
                                               "videoTracks": 3, "audioTracks": 1, "notes": "for the phone"})
    tid = data.get("id") if not is_err else None
    check(not is_err and data["active"] and data["settings"]["width"] == 1080 and data["settings"]["height"] == 1920
          and data["settings"]["fps"] == "30" and data["settings"]["fit"]["scaling"] == "fill"
          and data["settings"]["fit"]["anchorV"] == "top" and data["trackCounts"] == {"video": 3, "audio": 1}
          and data["notes"] == "for the phone",
          f"create_timeline with profile, fit, tracks, notes ({data})")
    engine_idle(E)
    wait_until(lambda: E.eval(f"{ENG}.canvasWidth === 1080 && {ENG}.canvasHeight === 1920"), 30, "1080x1920 canvas")
    check(live_canvas(E) == [1080, 1920, "30"] and E.eval("String(Backend.getSetting('project/fitScaling',''))") == "fill",
          f"the new timeline is live with its profile + fit ({live_canvas(E)})")
    check(E.eval(f"(function(){{var m={P}.tracksModel,v=0,a=0;for(var i=0;i<m.count;i++)"
                 "if(m.get(i).type==='audio')a++;else v++;return [v,a]})()") == [3, 1],
          "the panel shows the new timeline's 3 video + 1 audio tracks")
    rw = "renderWorkspaceLoader.item && renderWorkspaceLoader.item.settingsPanel"
    for args, code, what in [
        ({"width": 1081, "height": 1920, "fps": 30}, "invalid_argument", "odd width"),
        ({"width": 1920}, "invalid_argument", "width without height"),
        ({"width": 1920, "height": 1080, "fps": 26}, "invalid_argument", "unsupported fps"),
        ({"auto": True, "fps": 25}, "invalid_argument", "auto with fps"),
        ({"videoTracks": 0}, "invalid_argument", "0 video tracks"),
        ({"duplicateOf": "tl1", "videoTracks": 2}, "invalid_argument", "track counts with duplicateOf"),
        ({"fit": {"scaling": "zoom"}}, "invalid_argument", "unknown fit"),
    ]:
        n_before = len(tl(c)[0]["timelines"])
        d, e = call(c, "create_timeline", args)
        check(e and err_code(d) == code and len(tl(c)[0]["timelines"]) == n_before,
              f"create_timeline refuses {what}, nothing created ({err_code(d)}: {err_msg(d)})")
    d, e = call(c, "create_timeline", {"name": "Auto one", "auto": True})
    check(not e and d["settings"]["width"] == "auto" and d["settings"]["fps"] == "auto" and d["trackCounts"] == {"video": 2, "audio": 2},
          f"create_timeline auto: Automatic profile, default 2+2 tracks ({d})")
    auto_id = d.get("id")
    engine_idle(E)

    # 9. set_timeline_settings - a stored (not active) timeline first: tl1 gets a transform on v1
    data, is_err = call(c, "switch_timeline", {"timelineId": "tl1"})
    engine_idle(E)
    d, e = call(c, "add_effect", {"clipIds": ["v1"], "effect": {"type": "transform",
                                  "params": {"fposx": 100, "fposy": 50, "fwidth": 640, "fheight": 360}}})
    check(not e, f"transform added on v1 ({d if e else 'ok'})")
    cw, ch, _ = live_canvas(E)
    d, e = call(c, "switch_timeline", {"timelineId": tid})
    engine_idle(E)
    half = {"width": cw // 2 // 2 * 2, "height": ch // 2 // 2 * 2}
    d, e = call(c, "set_timeline_settings", dict({"timelineId": "tl1"}, **half))
    check(e and err_code(d) == "rescale_required" and "1 clip" in err_msg(d),
          f"stored timeline, size change, a transformed clip, no rescale -> rescale_required ({err_code(d)}: {err_msg(d)})")
    d, e = call(c, "set_timeline_settings", dict({"timelineId": "tl1", "rescale": True, "notes": "half size",
                                                  "fit": {"scaling": "fit"}}, **half))
    check(not e and d["active"] is False and d["rescaledClips"] == 1 and d["settings"]["width"] == half["width"]
          and d["notes"] == "half size" and live_canvas(E)[:2] == [1080, 1920],
          f"stored timeline changed (rescaled 1), the live canvas untouched ({d}, live {live_canvas(E)})")
    d, e = call(c, "set_timeline_settings", {"timelineId": "tl1", "auto": True})
    check(e and err_code(d) == "invalid_argument" and "without clips" in err_msg(d),
          f"Automatic refused on a timeline with clips ({err_msg(d)})")
    d, e = call(c, "switch_timeline", {"timelineId": "tl1"})
    engine_idle(E)
    wait_until(lambda: E.eval(f"{ENG}.canvasWidth === {half['width']}"), 30, "tl1 at half size")
    tr = v1_transform(E) or {}
    s = max(half["width"] / cw, half["height"] / ch)
    check(abs(tr.get("fwidth", 0) - 640 * s) < 1.5 and abs(tr.get("fheight", 0) - 360 * s) < 1.5,
          f"switched to tl1: its own half-size canvas and the rescaled transform ({tr}, scale {s:.3f})")

    # the ACTIVE timeline: rescale false keeps the pixel values, the Render tab follows
    d, e = call(c, "set_timeline_settings", {"timelineId": "tl1", "width": cw, "height": ch, "fps": 25, "rescale": False})
    check(not e and d["active"] and d["profileChanged"] and d["rescaledClips"] == 0,
          f"active timeline: profile back to {cw}x{ch} with rescale false ({d})")
    engine_idle(E)
    wait_until(lambda: E.eval(f"{ENG}.canvasWidth === {cw} && {ENG}.canvasHeight === {ch}"), 30, "active canvas rebuilt")
    tr2 = v1_transform(E) or {}
    check(abs(tr2.get("fwidth", 0) - tr.get("fwidth", -9)) < 0.01, f"rescale false: transform unchanged ({tr2})")
    E.exec('root.currentWorkspace = "Render"; return true;')
    wait_until(lambda: E.eval(f"!!({rw})"), 30, "render tab")
    d, e = call(c, "set_timeline_settings", {"timelineId": "tl1", "width": 640, "height": 360, "fps": 25, "rescale": True})
    engine_idle(E)
    wait_until(lambda: E.eval(f"{ENG}.canvasWidth === 640"), 30, "active canvas 640")
    res = E.eval(f"renderWorkspaceLoader.item.settingsPanel.resolutionTextForTests()")
    check(not e and d["rescaledClips"] == 1 and "640" in str(res) and "360" in str(res),
          f"active + rescale true: 1 clip rescaled, the Render tab resolution follows ({d.get('rescaledClips')}, '{res}')")
    E.exec('root.currentWorkspace = "Editing"; return true;')
    d, e = call(c, "set_timeline_settings", {"timelineId": auto_id, "fit": {"scaling": "stretch"}})
    check(not e and d["settings"]["width"] == "auto" and d["settings"]["fit"]["scaling"] == "stretch" and not d["profileChanged"],
          f"fit only: the Automatic profile stays ({d})")
    d, e = call(c, "set_timeline_settings", {"timelineId": "nope", "fps": 25})
    check(e and err_code(d) == "not_found", f"set_timeline_settings unknown id -> not_found ({err_code(d)})")

    # 10. duplicate with another size
    d, e = call(c, "create_timeline", {"duplicateOf": "tl1", "name": "Big", "width": 1280, "height": 720, "fps": 25})
    check(e and err_code(d) == "rescale_required", f"duplicate to another size without rescale -> rescale_required ({err_code(d)})")
    d, e = call(c, "create_timeline", {"duplicateOf": "tl1", "name": "Big", "width": 1280, "height": 720, "fps": 25, "rescale": True})
    engine_idle(E)
    wait_until(lambda: E.eval(f"{ENG}.canvasWidth === 1280"), 30, "duplicate canvas 1280")
    clips = clip_ids(E)
    tr3 = E.eval(f"(function(){{var ids={json.dumps(clips)};for(var k=0;k<ids.length;k++){{var fx={P}.clipEffects(ids[k]);"
                 "for(var i=0;i<fx.length;i++)if(fx[i].type==='transform'&&fx[i].params.fwidth>0)return fx[i].params}return null})()") or {}
    check(not e and d["settings"]["width"] == 1280 and d["notes"] == "half size" and abs(tr3.get("fwidth", 0) - 1280) < 1.5,
          f"duplicate at 1280x720 with rescale: notes copied, transform 640 -> 1280 ({d}, {tr3})")


def undo_labels(c):
    d, _ = call(c, "get_undo_history")
    return [[e["label"] for e in d["undo"]], [e["label"] for e in d["redo"]]]


def check_undo_tools(c, E):
    """11: every timeline has its own undo / redo history."""
    call(c, "switch_timeline", {"timelineId": "tl1"})
    engine_idle(E)
    b0 = len(undo_labels(c)[0])
    d, e = call(c, "split_clips", {"clipIds": ["v1"], "at_s": 2.0})
    check(not e and len(undo_labels(c)[0]) == b0 + 1, f"tl1: an AI edit ({d if e else 'ok'})")
    d, e = call(c, "add_track", {"type": "video"})
    d, e = call(c, "undo", {})
    engine_idle(E)
    h1, _ = call(c, "get_undo_history")
    ids1 = clip_ids(E)
    check(not e and h1["canUndo"] and h1["canRedo"] and h1["undo"][-1]["source"] == "ai",
          f"tl1: undo + redo steps ({undo_labels(c)})")

    d, e = call(c, "create_timeline", {"name": "Other"})
    other = d.get("id")
    engine_idle(E)
    h2, _ = call(c, "get_undo_history")
    check(not h2["canUndo"] and not h2["canRedo"] and h2["undoTotal"] == 0 and h2["redoTotal"] == 0
          and h2["revision"] > h1["revision"], f"a new timeline: empty history, newer revision ({h2})")
    d, e = call(c, "undo", {})
    check(e and err_code(d) == "invalid_argument" and "Nothing to undo" in err_msg(d), f"undo there: nothing to undo ({err_msg(d)})")
    d, e = call(c, "add_track", {"type": "audio"})
    check(not e and len(undo_labels(c)[0]) == 1, f"one step on the new timeline ({undo_labels(c)})")

    d, e = call(c, "switch_timeline", {"timelineId": "tl1"})
    h3, _ = call(c, "get_undo_history")               # right after the switch
    check(not e and h3["undo"] == h1["undo"] and h3["redo"] == h1["redo"] and h3["nextRedo"] == h1["nextRedo"],
          f"back on tl1: its own history with clients and times ({undo_labels(c)})")
    engine_idle(E)
    d, e = call(c, "redo", {"expectLabel": h1["nextRedo"]})
    check(not e and d.get("redone") == h1["nextRedo"], f"redo after the switch ({d.get('redone')})")
    call(c, "undo", {})
    d, e = call(c, "undo", {"expectLabel": h1["nextUndo"]})
    engine_idle(E)
    check(not e and d.get("undone") == h1["nextUndo"] and "v1" in clip_ids(E) and len(clip_ids(E)) == len(ids1) - 1,
          f"undo after the switch joins the split again ({clip_ids(E)})")
    call(c, "switch_timeline", {"timelineId": other})
    check([len(x) for x in undo_labels(c)] == [1, 0], f"the other timeline's step is still there ({undo_labels(c)})")
    engine_idle(E)

    # a size change is one step of that timeline, by the AI client
    call(c, "switch_timeline", {"timelineId": "tl1"})
    engine_idle(E)
    w, h, _ = live_canvas(E)
    n = [len(x) for x in undo_labels(c)]
    call(c, "switch_timeline", {"timelineId": other})
    engine_idle(E)
    m = [len(x) for x in undo_labels(c)]
    d, e = call(c, "set_timeline_settings", {"timelineId": "tl1", "width": 1280, "height": 720, "fps": 25, "rescale": True})
    check(not e and [len(x) for x in undo_labels(c)] == m, f"stored timeline resized: no step on the active one ({undo_labels(c)})")
    call(c, "switch_timeline", {"timelineId": "tl1"})
    engine_idle(E)
    lab = undo_labels(c)
    check([len(x) for x in lab] == [n[0] + 1, 0] and lab[0][-1] == "AI: Change timeline size", f"one step on tl1 ({lab})")
    d, e = call(c, "undo", {"expectLabel": "AI: Change timeline size"})
    wait_until(lambda: E.eval(f"{ENG}.canvasWidth === {w} && {ENG}.canvasHeight === {h}"), 30, "canvas undone")
    check(not e and d["applied"], f"undo brings the old canvas back ({live_canvas(E)})")
    engine_idle(E)
    d, e = call(c, "set_timeline_settings", {"timelineId": "tl1", "fps": 30})
    d, e = call(c, "undo", {})
    check(not e and d["applied"] and d.get("undone") == "AI: Change frame rate" and live_canvas(E)[2] == "25",
          f"a frame rate change is undone too ({d.get('undone')}, {live_canvas(E)})")
    engine_idle(E)


def check_nested_tools(c, E):
    """A timeline as a clip: add_clip / add_clips {timelineId}, the reads, the refusals, connected settings + undo."""
    engine_idle(E)
    first = next(t for t in tl(c)[0]["timelines"] if t["active"])
    inner = first["id"]
    st = first["settings"]
    check(str(st["width"]).isdigit(), f"nested: the inner timeline has a fixed size ({st})")
    data, _ = call(c, "create_timeline", {"name": "Outer"})
    outer = data["id"]
    data, is_err = call(c, "add_clip", {"timelineId": inner, "trackId": "V1", "start_s": 1})
    if is_err and "Automatic" in err_msg(data):
        check(True, "nested: an Automatic timeline is refused with what to do")
        data, is_err = call(c, "set_timeline_settings", {"timelineId": outer, "width": int(st["width"]), "height": int(st["height"]), "fps": str(st["fps"])})
        check(not is_err, f"nested: size set ({data})")
        data, is_err = call(c, "add_clip", {"timelineId": inner, "trackId": "V1", "start_s": 1})
    engine_idle(E)
    vid, aud = (data or {}).get("videoClipId"), (data or {}).get("audioClipId")
    check(not is_err and vid and aud and data["start_s"] == 1, f"nested: add_clip timelineId places picture and sound ({data})")
    length = data.get("duration_s", 0)
    inner_len = E.eval(f"(function(){{var s=root.timelineStoreRef.items.get({json.dumps(inner)}).state.clips, e=0;"
                       " s.forEach(function(c){e=Math.max(e,c.startTime+c.durationSeconds)}); return e})()")
    check(abs(length - inner_len) < 0.05, f"nested: the whole length ({length}, {inner_len})")
    data, is_err = call(c, "get_clip", {"clipId": vid})
    clip = data.get("clip", {})
    check(not is_err and clip.get("kind") == "timeline" and clip.get("timelineId") == inner and clip.get("name") == first["name"]
          and clip["status"]["mediaMissing"] is False, f"nested: get_clip ({clip.get('kind')}, {clip.get('timelineId')}, {clip.get('name')})")
    data, is_err = call(c, "list_clips", {"fields": ["kind", "timelineId"]})
    check(not is_err and [x.get("timelineId") for x in data["clips"]] == [inner, inner], f"nested: list_clips ({data.get('clips')})")
    data, is_err = call(c, "get_timeline", {})
    media = json.dumps(data.get("media"))
    check(not is_err and media.count('"timeline:' + inner + '"') == 1, f"nested: get_timeline media table ({media})")

    data, is_err = call(c, "add_clips", {"trackId": "V1", "clips": [
        {"timelineId": inner, "start_s": 1 + length, "inPoint_s": 1, "duration_s": 1}, {"timelineId": inner, "after_previous": True, "duration_s": 2, "audio": False}]})
    engine_idle(E)
    check(not is_err and len(data["items"]) == 2 and data["items"][0]["audioClipId"] and data["items"][1]["audioClipId"] is None,
          f"nested: add_clips, a part and picture only ({data})")
    for args, code, text in (({"timelineId": outer}, "invalid_argument", "into itself"), ({"timelineId": "nope"}, "not_found", "nope"),
                             ({}, "invalid_argument", "exactly one"), ({"timelineId": inner, "duration_s": length + 5}, "invalid_argument", "out_of_range")):
        data, is_err = call(c, "add_clip", dict({"trackId": "V1", "start_s": 60}, **args))
        check(is_err and err_code(data) == code and text in err_msg(data), f"nested: refused {args} ({err_code(data)}: {err_msg(data)})")
    data, is_err = call(c, "delete_timeline", {"timelineId": inner})
    check(is_err and "Outer" in err_msg(data), f"nested: a used timeline is not deleted ({err_msg(data)})")

    # connected settings: one undo takes both back
    def sizes():
        return {t["id"]: t["settings"]["width"] for t in tl(c)[0]["timelines"] if t["id"] in (inner, outer)}
    was = sizes()
    data, is_err = call(c, "set_timeline_settings", {"timelineId": outer, "width": 320, "height": 180, "rescale": False})
    check(is_err and err_code(data) == "connected_timelines" and sizes() == was, f"nested: connected timelines need a yes ({err_code(data)})")
    data, is_err = call(c, "set_timeline_settings", {"timelineId": outer, "width": 320, "height": 180, "rescale": False, "connected": True})
    engine_idle(E)
    check(not is_err and {str(v) for v in sizes().values()} == {"320"}, f"nested: both changed ({sizes()})")
    data, is_err = call(c, "undo", {})
    engine_idle(E)
    check(not is_err and data["applied"] and sizes() == was, f"nested: one undo, both back ({sizes()}, was {was})")


def main():
    fx_dir = tempfile.mkdtemp(prefix="tl.", dir=RUN_DIR)
    p24, _ = edits_fixture.make(fx_dir)
    mcp_env.remove_autosaves(fx_dir)
    E = Instance("T").start().wait_mcp()
    c = McpStdioClient(relay_cmd("--pid", str(E.pid)), env=relay_env(),
                       stderr_path=os.path.join(OUT_DIR, "mcp_timelines_relay.stderr.log"))
    try:
        c.initialize(name="claude-code")
        E.load_project(p24, 4)
        E.settle()
        engine_idle(E)

        # 1. list_timelines on the single-timeline fixture
        data, is_err = tl(c)
        check(not is_err and data["timelines"][0]["id"] == "tl1"
              and data["timelines"][0]["name"] == "Timeline 1"
              and data["timelines"][0]["active"] is True
              and data["timelines"][0]["clipCount"] == 4,
              f"list_timelines: single active timeline, 4 clips ({data})")
        t0 = data["timelines"][0] if not is_err else {}
        live = E.eval("[String(Backend.getSetting('project/width','')), String(Backend.getSetting('project/fitScaling',''))]")
        check(isinstance(t0.get("trackCounts", {}).get("video"), int) and isinstance(t0.get("trackCounts", {}).get("audio"), int)
              and str(t0.get("settings", {}).get("width")) == live[0]
              and t0.get("settings", {}).get("fit", {}).get("scaling") == live[1],
              f"list_timelines: per-timeline settings (profile + fit) and trackCounts ({t0}, live {live})")

        # 2. create empty
        data, is_err = call(c, "create_timeline", {})
        check(not is_err and data["ok"] and data["id"] == "tl2" and data["name"] == "Timeline 2",
              f"create_timeline empty -> tl2 ({data})")
        E.exec('root.timelineStoreRef.switchTo("tl1", null); return true;')
        E.settle()
        data, is_err = tl(c)
        ids = [t["id"] for t in data["timelines"]]
        check(not is_err and ids == ["tl1", "tl2"], f"two timelines after create ({ids})")

        # 3. create by duplicate
        data, is_err = call(c, "create_timeline", {"name": "Copy", "duplicateOf": "tl1"})
        check(not is_err and data["ok"] and data["name"] == "Copy" and data["id"] == "tl3",
              f"create_timeline duplicate -> tl3 Copy ({data})")
        engine_idle(E)
        tl_data, _ = tl(c)
        dup = next(t for t in tl_data["timelines"] if t["id"] == "tl3")
        check(dup["clipCount"] == 4, f"duplicate has the same clip count ({dup})")
        dup_ids = set(clip_ids(E))
        check(len(dup_ids) == 4 and not (dup_ids & {"v1", "v2", "m1", "s1"}),
              f"duplicate clip ids are fresh ({sorted(dup_ids)})")

        # 4. switch + get_timeline timelineId/name
        data, is_err = call(c, "switch_timeline", {"timelineId": "tl2"})
        check(not is_err and data["ok"] and data["id"] == "tl2",
              f"switch_timeline -> tl2 ({data})")
        gt, is_err = call(c, "get_timeline", {})
        check(not is_err and gt.get("timelineId") == "tl2" and gt.get("timelineName") == "Timeline 2",
              f"get_timeline reports timelineId/Name ({gt.get('timelineId')}, {gt.get('timelineName')})")

        # 5. rename
        data, is_err = call(c, "rename_timeline", {"timelineId": "tl2", "name": "Empty"})
        check(not is_err and data["ok"] and data["name"] == "Empty",
              f"rename_timeline tl2 -> Empty ({data})")
        data, is_err = call(c, "rename_timeline", {"timelineId": "tl2", "name": "   "})
        check(is_err and err_code(data) == "invalid_argument",
              f"rename to whitespace refused ({err_code(data)})")

        # 6. delete (non-last) + last refused
        data, is_err = call(c, "delete_timeline", {"timelineId": "tl3"})
        check(not is_err and data["ok"] and data["id"] == "tl3",
              f"delete_timeline tl3 ({data})")
        data, is_err = call(c, "delete_timeline", {"timelineId": "tl2"})
        check(not is_err and data["ok"], f"delete_timeline tl2 ({data})")
        data, is_err = call(c, "delete_timeline", {"timelineId": "tl1"})
        check(is_err and err_code(data) == "invalid_argument" and "last timeline" in err_msg(data),
              f"cannot delete the last timeline ({err_code(data)}: {err_msg(data)})")

        # 7. unknown id
        data, is_err = call(c, "switch_timeline", {"timelineId": "nope"})
        check(is_err and err_code(data) == "not_found" and "nope" in err_msg(data) and "tl1" in err_msg(data),
              f"unknown timelineId -> not_found naming known ids ({err_msg(data)})")

        check_settings_tools(c, E)
        check_undo_tools(c, E)
        check_nested_tools(c, E)

    finally:
        c.close()
        E.quit()

    log(f"\nPASS {PASSES[0]} FAIL {len(FAILS)}")
    for f in FAILS:
        log("  FAIL " + f)
    return 1 if FAILS else 0


if __name__ == "__main__":
    sys.exit(main())
