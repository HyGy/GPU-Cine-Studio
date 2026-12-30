#!/usr/bin/env python3
"""MCP phase 2 slice 3: timeline / project / bin read tools via the relay.

Run: tests/mcp/run_mcp_test.sh test_mcp_read.py

Every read tool's output is checked against an independent oracle read
through the test API (TimelinePanel.serializeTimelineState(), the
clipsModel mediaMissing role, the ProjectBinModel roles, project
settings), plus:
  - schemas: every tool's inputSchema / outputSchema inside the subset
    (tests/mcp/schema_check.py), read tools strict; every read result
    validates against its outputSchema
  - paging (list_clips / list_bin_items chains cover everything once),
    filters (track, range, clipIds, fields incl. effects.params)
  - invalid arguments -> invalid_argument naming the problem; unknown ids
    -> not_found; no project -> get_status OK, others no_project
  - reads change nothing: revision, undo count, playhead, timeline state,
    engine commits (no rebuild), unsaved flag
  - 29.97 fps fixture: frames / timecodes; 2025-03-26 text-only results
  - perf: 2000 extra clips -> list_clips(limit 1000) time (app log)
"""
import json
import math
import os
import re
import sys
import tempfile
import time
import urllib.parse

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

import mcp_env  # noqa: E402
from mcp_env import Instance, log, relay_cmd, relay_env, wait_until, OUT_DIR, RUN_DIR  # noqa: E402
from mcp_stdio_client import McpStdioClient  # noqa: E402
import read_fixture  # noqa: E402
import schema_check  # noqa: E402

FAILS = []
PASSES = [0]
READ_TOOLS = ["get_status", "get_project", "get_timeline", "list_tracks", "list_clips", "get_clip", "list_transitions",
              "list_bin_items", "get_bin_item", "list_effect_types", "list_timelines"]
P = "root.timelinePanelRef"


def check(cond, what):
    if cond:
        PASSES[0] += 1
        log(f"  ok   {what}")
    else:
        FAILS.append(what)
        log(f"  FAIL {what}")
    return cond


SCHEMAS = {}


def call(c, name, args=None):
    """-> (data, is_err); validates every successful result against the
    tool's outputSchema."""
    data, is_err, raw = c.call_tool(name, args or {})
    if is_err is None:
        return raw, None
    if not is_err and name in SCHEMAS:
        probs = schema_check.validate(SCHEMAS[name], data)
        if probs:
            check(False, f"{name} result matches its outputSchema: {probs[:3]}")
        else:
            PASSES[0] += 1
    return data, is_err


def err_code(data):
    return (data or {}).get("error", {}).get("code")


def err_msg(data):
    return (data or {}).get("error", {}).get("message", "")


# ---------------------------------------------------------------- oracle

def frame_of(s, fps):
    return int(math.floor(s * fps + 0.5)) if s > 0 else 0


def tc_of_frame(f, fps):
    base = max(1, int(math.floor(fps + 0.5)))
    ff = f % base
    tot = f // base
    width = 3 if base >= 100 else 2
    return f"{tot // 3600:02d}:{(tot // 60) % 60:02d}:{tot % 60:02d}:{ff:0{width}d}"


def local(p):
    if p.startswith("file:"):
        return urllib.parse.unquote(urllib.parse.urlparse(p).path)
    return p


def state(inst):
    return json.loads(inst.eval(f"{P}.serializeTimelineState()"))


def missing_clips(inst):
    return set(json.loads(inst.eval(
        f"(function(){{var m={P}.clipsModel,o=[];for(var i=0;i<m.count;i++)if(m.get(i).mediaMissing)"
        f"o.push(m.get(i).clipId);return JSON.stringify(o);}})()")))


def transitions_of(st, fps):
    """A-clip id -> expected transition (TimelinePanel model: hasTransition on the LEFT clip)."""
    clips = st["clips"]
    out = {}
    for a in clips:
        if not a["hasTransition"]:
            continue
        d = a["transitionDuration"]
        end = a["startTime"] + a["durationSeconds"]
        b = a.get("transitionOriginalBId") or None
        out[a["clipId"]] = {"transitionId": a["clipId"], "trackId": a["trackId"], "fromClipId": a["clipId"],
                            "toClipId": b, "type": a["transitionType"], "start_s": end - d, "duration_s": d,
                            "end_s": end, "cutOffset_s": a["transitionCutOffset"],
                            "cut_s": end - d + a["transitionCutOffset"],
                            "start_tc": tc_of_frame(frame_of(end - d, fps), fps),
                            "end_tc": tc_of_frame(frame_of(end, fps), fps)}
    return out


def expected_clip(c, fps, trans, missing, full):
    title = c.get("clipKind") == "title"
    s, d = c["startTime"], c["durationSeconds"]
    e = s + d
    sf, ef = frame_of(s, fps), frame_of(e, fps)
    t_out = None
    if c["clipId"] in trans:
        t = dict(trans[c["clipId"]])
        for k in ("trackId", "fromClipId", "cut_s", "start_tc", "end_tc"):
            t.pop(k)
        t_out = t
    t_in = None
    for a, t in trans.items():
        if t["toClipId"] == c["clipId"]:
            t_in = {"transitionId": a, "fromClipId": a}
    effects = []
    grade = None
    for x in json.loads(c["effects"]) if c["effects"] else []:
        if x.get("type") == "grade":
            grade = {"enabled": x.get("enabled", True),
                     "nodes": [dict({k: n[k] for k in ("id", "type") if k in n}, enabled=n.get("enabled", True),
                                    params=n.get("params", {}), **({"label": n["label"]} if n.get("label") else {}))
                               for n in x.get("nodes", [])]}
            continue
        y = dict(x) if full else {}
        y.update({"id": x["id"], "type": x["type"], "name": x.get("name") or x["type"],
                  "enabled": x.get("enabled", True)})
        if full:
            y["params"] = x.get("params", {})
        effects.append(y)
    o = {"clipId": c["clipId"], "trackId": c["trackId"], "kind": "title" if title else "media",
         "name": c["itemName"], "sourceItemId": c["sourceItemId"] or None,
         "sourcePath": None if title else (local(c["itemPath"]) or None),
         "start_s": s, "duration_s": d, "end_s": e, "sourceIn_s": c["sourceOffset"],
         "sourceOut_s": c["sourceOffset"] + d * (c.get("speed") or 1), "speed": c.get("speed") or 1, "startFrame": sf, "durationFrames": ef - sf, "endFrame": ef,
         "start_tc": tc_of_frame(sf, fps), "end_tc": tc_of_frame(ef, fps),
         "hasVideo": c["hasVideo"], "hasAudio": c["hasAudio"],
         "link": {"groupId": c["linkGroupId"], "clipId": c["linkedClipId"]}
         if (c["isLinked"] and c["linkedClipId"]) else None,
         "transitionOut": t_out, "transitionIn": t_in, "effects": effects,
         "status": {"mediaMissing": (not title) and c["clipId"] in missing}}
    if full:
        o["grade"] = grade
    elif grade is not None:
        o["graded"] = True
    if full:
        o["title"] = json.loads(c["titleParams"]) if title and c["titleParams"] else None
    return o


def sort_clips(st):
    tidx = {t["trackId"]: i for i, t in enumerate(st["tracks"])}
    return sorted(st["clips"], key=lambda c: (round(c["startTime"], 6), tidx.get(c["trackId"], 1 << 20), c["clipId"]))


def same(a, b, path="$"):
    """-> first difference (floats compared to 1e-9) or None."""
    if isinstance(a, dict) and isinstance(b, dict):
        if set(a) != set(b):
            return f"{path}: keys {sorted(set(a) ^ set(b))}"
        for k in a:
            r = same(a[k], b[k], f"{path}.{k}")
            if r:
                return r
        return None
    if isinstance(a, list) and isinstance(b, list):
        if len(a) != len(b):
            return f"{path}: len {len(a)} != {len(b)}"
        for i, (x, y) in enumerate(zip(a, b)):
            r = same(x, y, f"{path}[{i}]")
            if r:
                return r
        return None
    if isinstance(a, bool) or isinstance(b, bool):
        return None if a is b else f"{path}: {a!r} != {b!r}"
    if isinstance(a, (int, float)) and isinstance(b, (int, float)):
        return None if abs(a - b) <= 1e-9 else f"{path}: {a!r} != {b!r}"
    return None if a == b else f"{path}: {a!r} != {b!r}"


BIN_JS = r"""(function(){var m=Backend.projectBinModel;var R=ProjectBinModel;var out=[];
function walk(p,pid){var n=p?m.rowCount(p):m.rowCount();for(var r=0;r<n;r++){var ix=p?m.index(r,0,p):m.index(r,0);
var pseudo=m.data(ix,R.PseudoRole)===true;var id=m.data(ix,R.IdRole);
if(!pseudo)out.push({id:id,parentId:pid,folder:m.data(ix,R.IsFolderRole)===true,name:m.data(ix,R.NameRole),
type:m.data(ix,R.TypeRole),path:m.data(ix,R.PathRole),dur:m.data(ix,R.DurationRole),res:m.data(ix,R.ResolutionRole),
fr:m.data(ix,R.FrameRateRole),vc:m.data(ix,R.VideoCodecRole),ac:m.data(ix,R.AudioCodecRole),
video:m.data(ix,R.VideoRole)===true,audio:m.data(ix,R.AudioRole)===true,missing:m.data(ix,R.MissingRole)===true,
proxy:m.data(ix,R.ProxyRole),title:m.data(ix,R.TitleParamsRole)});
walk(ix,pseudo?null:id);}}
walk(null,null);return JSON.stringify(out);})()"""


def parse_dur(t):
    try:
        v = 0.0
        parts = t.strip().split(":")
        if not t.strip() or len(parts) > 3:
            return None
        for p in parts:
            x = float(p)
            if x < 0:
                return None
            v = v * 60 + x
        return v
    except ValueError:
        return None


def parse_fps(t):
    m = re.search(r"(\d+)\s*/\s*(\d+)", t or "")
    if m:
        return int(m.group(1)) / int(m.group(2))
    m = re.search(r"(\d+(?:[.,]\d+)?)", t or "")
    if not m:
        return None
    v = float(m.group(1).replace(",", "."))
    for b in (24, 30, 48, 60, 120):
        if abs(v - b * 1000 / 1001) < 0.0105:
            return b * 1000 / 1001
    return v if v > 0 else None


def expected_bin(raw, st):
    used = {}
    for c in st["clips"]:
        if c["sourceItemId"]:
            used.setdefault(c["sourceItemId"], []).append(c["clipId"])
    out = []
    for r in raw:
        folder = r["folder"]
        typ = r["type"]
        kind = "folder" if folder else ("title" if typ == "title" else "file")
        mt = "folder" if folder else (typ if typ in ("video", "audio", "image", "title") else "other")
        w = h = None
        if not folder and "x" in (r["res"] or ""):
            a, _, b = r["res"].partition("x")
            if a.strip().isdigit() and b.strip().isdigit() and int(a) > 0 and int(b) > 0:
                w, h = int(a), int(b)
        codec = None
        if not folder:
            codec = r["vc"] or r["ac"] or None
        out.append({"itemId": r["id"], "name": r["name"], "kind": kind, "mediaType": mt,
                    "path": local(r["path"]) if kind == "file" and r["path"] else None,
                    "parentId": r["parentId"], "hasVideo": (not folder) and r["video"],
                    "hasAudio": (not folder) and r["audio"], "missing": r["missing"],
                    "usedByClips": len(used.get(r["id"], [])),
                    "duration_s": None if folder else parse_dur(r["dur"] or ""),
                    "width": w, "height": h, "fps": None if folder else parse_fps(r["fr"]),
                    "codec": codec})
    return out, used


# ---------------------------------------------------------------- sections

def section_no_project(c):
    log("== no project: get_status OK, every other read -> no_project")
    data, is_err = call(c, "get_status")
    check(not is_err and data["project"]["open"] is False, "get_status works without a project")
    check(data.get("paused") is False and data["playback"].get("position_tc") == "00:00:00:00",
          f"get_status paused:false, position_tc ({data['playback'].get('position_tc')})")
    for name, args in [("get_project", {}), ("get_timeline", {}), ("list_tracks", {}), ("list_clips", {}), ("get_clip", {"clipId": "x"}),
                       ("list_transitions", {}), ("list_bin_items", {}), ("get_bin_item", {"itemId": "x"})]:
        data, is_err = call(c, name, args)
        check(is_err and err_code(data) == "no_project", f"{name} without a project -> no_project ({err_code(data)})")


def section_schemas(c, tools):
    log("== schemas of every tool")
    names = [t["name"] for t in tools]
    check(len(names) == mcp_env.TOOL_COUNT and all(n in names for n in READ_TOOLS),
          f"tools/list has the 11 read + edit tools + set_playhead, keyframes, preview_frame ({len(names)})")
    for t in tools:
        strict = t["name"] in READ_TOOLS
        probs = schema_check.check_tool(t, strict=strict)
        check(not probs, f"{t['name']}: schema {'strict ' if strict else ''}valid" + (f": {probs[:3]}" if probs else ""))
        if strict:
            check(t.get("annotations", {}).get("readOnlyHint") is True and "outputSchema" in t and t.get("title"),
                  f"{t['name']}: readOnlyHint, title, outputSchema")
            SCHEMAS[t["name"]] = t["outputSchema"]


def section_project(c, A, st, fps):
    log("== get_project / list_tracks / get_status")
    data, is_err = call(c, "get_project")
    dur = max(x["startTime"] + x["durationSeconds"] for x in st["clips"])
    check(not is_err and data["name"] == "readA" and data["fps"] == 25 and data["fpsSetting"] == "25.00"
          and data["frameRate"] == {"num": 25, "den": 1} and data["width"] == 320 and data["height"] == 180,
          f"get_project name/fps/size ({data.get('name')}, {data.get('fps')}, {data.get('width')}x{data.get('height')})")
    check(abs(data["duration_s"] - dur) < 1e-9 and data["durationFrames"] == frame_of(dur, fps)
          and data["duration_tc"] == tc_of_frame(frame_of(dur, fps), fps),
          f"get_project duration {data['duration_s']} s = {data['duration_tc']}")
    check(data["clipCount"] == len(st["clips"]) and data["trackCounts"] == {"video": 2, "audio": 2},
          "get_project clip/track counts")
    check(data["file"] == os.path.join(os.path.dirname(A.fixture), "readA.gpucs") and data["unsaved"] is False
          and data["proxy"]["enabled"] is False and data["description"] == "mcp read fixture",
          f"get_project file/unsaved/proxy ({data['file']}, unsaved {data['unsaved']})")
    check(data["glTimeline"] == A.eval("root.timelineEngineRef.glMode"), "get_project glTimeline == engine.glMode")
    check(data["revision"] == A.eval(f"{P}.undoHistory.revision"), "get_project revision == UndoStack.revision")

    data, is_err = call(c, "list_tracks")
    exp = []
    for i, t in enumerate(st["tracks"]):
        cl = [x for x in st["clips"] if x["trackId"] == t["trackId"]]
        exp.append({"trackId": t["trackId"], "type": t["type"], "name": t["name"], "index": i, "locked": t["locked"],
                    "hidden": t["hidden"], "muted": t["muted"], "solo": t["solo"], "volume": t["volume"],
                    "pan": t["pan"], "disabled": t["disabled"], "clipCount": len(cl),
                    "start_s": min(x["startTime"] for x in cl) if cl else None,
                    "end_s": max(x["startTime"] + x["durationSeconds"] for x in cl) if cl else None})
    d = same(data["tracks"], exp) if not is_err else "error"
    check(d is None, f"list_tracks == model tracks ({d})")

    data, is_err = call(c, "get_status")
    check(not is_err and data["project"]["unsaved"] is False and data["playback"]["position_tc"] == "00:00:00:00"
          and data["mode"]["decoder"] and isinstance(data["mode"]["cpuOnly"], bool)
          and data["preview"]["available"] is True and data["preview"]["minimized"] is False,
          f"get_status enriched: unsaved, position_tc, mode {data.get('mode')}, preview {data.get('preview')}")


def section_clips(c, A, st, fps):
    log("== list_clips / get_clip vs the model")
    trans = transitions_of(st, fps)
    miss = missing_clips(A)
    ordered = sort_clips(st)
    exp_list = [expected_clip(x, fps, trans, miss, False) for x in ordered]

    data, is_err = call(c, "list_clips")
    d = same(data["clips"], exp_list) if not is_err else f"error {data}"
    check(d is None, f"list_clips (defaults) == model, sorted by start/track ({d})")
    check(data["total"] == len(st["clips"]) and data["nextOffset"] is None and data["offset"] == 0
          and data["fps"] == 25, "list_clips total/offset/nextOffset/fps")

    # paging chain
    seen, off, pages = [], 0, 0
    while off is not None and pages < 20:
        data, is_err = call(c, "list_clips", {"offset": off, "limit": 4})
        if is_err:
            break
        seen += [x["clipId"] for x in data["clips"]]
        check(data["total"] == len(st["clips"]) and len(data["clips"]) <= 4, f"page offset {off}: <= 4 clips")
        off = data["nextOffset"]
        pages += 1
    check(seen == [x["clipId"] for x in ordered] and pages == 3,
          f"paging chain (limit 4) covers every clip once in order ({pages} pages)")
    data, _ = call(c, "list_clips", {"offset": 100})
    check(data["clips"] == [] and data["nextOffset"] is None and data["total"] == len(st["clips"]),
          "offset past the end -> empty page, nextOffset null")

    # filters
    data, _ = call(c, "list_clips", {"trackId": "V1"})
    check([x["clipId"] for x in data["clips"]] == ["v1a", "v1b", "v1c"], "trackId V1 filter")
    data, _ = call(c, "list_clips", {"from_s": 4.5, "to_s": 10.0})
    got = sorted(x["clipId"] for x in data["clips"])
    want = sorted(x["clipId"] for x in st["clips"]
                  if x["startTime"] < 10.0 - 1e-6 and x["startTime"] + x["durationSeconds"] > 4.5 + 1e-6)
    check(got == want and "v1a" not in got and "v1c" not in got, f"range [4.5,10) filter ({got})")
    data, _ = call(c, "list_clips", {"from_s": 12.0})
    check(sorted(x["clipId"] for x in data["clips"]) == ["a1c", "title1", "v1c"], "from_s only")
    data, _ = call(c, "list_clips", {"clipIds": ["a2a", "v2a"], "trackId": "V2"})
    check([x["clipId"] for x in data["clips"]] == ["v2a"], "clipIds AND trackId")
    data, _ = call(c, "list_clips", {"fields": ["start_s", "status"], "trackId": "V2"})
    check(all(set(x) == {"clipId", "start_s", "status"} for x in data["clips"]) and len(data["clips"]) == 2,
          "fields selects keys (+ clipId)")
    data, _ = call(c, "list_clips", {"fields": ["effects.params"], "clipIds": ["v2a"]})
    fx = data["clips"][0] if data["clips"] else {}
    check(set(fx) == {"clipId", "effects"} and fx["effects"][0]["params"] == {"brightness": 0.6}
          and fx["effects"][1]["enabled"] is False, f"fields effects.params ({fx})")
    data, _ = call(c, "list_clips", {"clipIds": ["v2a"]})
    check("params" not in data["clips"][0]["effects"][0], "default list: effects without params")

    # get_clip (full)
    bad = []
    for x in st["clips"]:
        data, is_err = call(c, "get_clip", {"clipId": x["clipId"]})
        clip = dict(data.get("clip") or {})
        clip.pop("sourceColour", None)   # get_clip-only extras (media colour info), checked in test_mcp_colour.py
        clip.pop("sourceTags", None)
        dd = same(clip, expected_clip(x, fps, trans, miss, True)) if not is_err else "error"
        if dd:
            bad.append((x["clipId"], dd))
    check(not bad, f"get_clip == model for all {len(st['clips'])} clips ({bad[:2]})")
    data, _ = call(c, "get_clip", {"clipId": "title1"})
    check(data["clip"]["kind"] == "title" and data["clip"]["title"]["text"] == "Hello"
          and data["clip"]["sourcePath"] is None, "title clip: kind title, title params")
    data, _ = call(c, "get_clip", {"clipId": "v1a"})
    cl = data["clip"]
    check(cl["link"] == {"groupId": "link_g1", "clipId": "a1a"} and cl["transitionOut"]["toClipId"] == "v1b"
          and cl["transitionOut"]["type"] == "dissolve" and abs(cl["transitionOut"]["start_s"] - 3.5) < 1e-9
          and cl["startFrame"] == 0 and cl["endFrame"] == 113 and cl["end_tc"] == "00:00:04:13"
          and cl["sourcePath"] == os.path.join(os.path.dirname(A.fixture), "pic.mp4"),
          f"v1a: link, transitionOut, frames (endFrame {cl.get('endFrame')}, {cl.get('end_tc')}), path")
    data, _ = call(c, "get_clip", {"clipId": "v1b"})
    check(data["clip"]["transitionIn"] == {"transitionId": "v1a", "fromClipId": "v1a"}, "v1b: transitionIn")

    # mediaMissing follows the clipsModel role (engine flag) - UI-only role, no undo, no rebuild
    A.exec(f"var m={P}.clipsModel;for(var i=0;i<m.count;i++)if(m.get(i).clipId==='v1c')"
           "m.setProperty(i,'mediaMissing',true);return true;")
    data, _ = call(c, "get_clip", {"clipId": "v1c"})
    check(data["clip"]["status"]["mediaMissing"] is True, "status.mediaMissing follows the engine flag")
    A.exec(f"var m={P}.clipsModel;for(var i=0;i<m.count;i++)if(m.get(i).clipId==='v1c')"
           "m.setProperty(i,'mediaMissing',false);return true;")

    # transitions
    data, is_err = call(c, "list_transitions")
    exp = sorted(trans.values(), key=lambda t: (t["start_s"], [x["trackId"] for x in st["tracks"]].index(t["trackId"])))
    d = same(data["transitions"], exp) if not is_err else "error"
    check(d is None and len(exp) == 2, f"list_transitions == hasTransition clips ({d}, {len(exp)})")
    check({(t["fromClipId"], t["toClipId"]) for t in data["transitions"]} == {("v1a", "v1b"), ("a1a", "a1b")},
          "transition pairs v1a->v1b, a1a->a1b")
    data, _ = call(c, "list_transitions", {"trackId": "A1"})
    check([t["transitionId"] for t in data["transitions"]] == ["a1a"], "list_transitions trackId filter")
    data, _ = call(c, "list_transitions", {"from_s": 5.0})
    check(data["transitions"] == [], "list_transitions range filter")


def section_bin(c, A, st):
    log("== list_bin_items / get_bin_item vs ProjectBinModel")
    raw = json.loads(A.eval(BIN_JS))
    exp, used = expected_bin(raw, st)
    data, is_err = call(c, "list_bin_items")
    d = same(data["items"], exp) if not is_err else f"error {data}"
    check(d is None and len(exp) == 6, f"list_bin_items == bin model ({d}; {len(exp)} items)")
    check([x["itemId"] for x in data["items"]] == ["folder_1", "item_1_1", "item_2_2", "folder_2", "item_3_3", "item_t1"],
          f"bin tree order ({[x['itemId'] for x in data['items']]})")
    pic = next(x for x in data["items"] if x["itemId"] == "item_1_1")
    check(pic["parentId"] == "folder_1" and pic["width"] == 320 and pic["height"] == 180 and pic["fps"] == 25
          and abs(pic["duration_s"] - 10.0) < 0.05 and pic["usedByClips"] == 2 and pic["kind"] == "file"
          and pic["hasVideo"] is True, f"pic.mp4 metadata ({pic})")
    t1 = next(x for x in data["items"] if x["itemId"] == "item_t1")
    check(t1["kind"] == "title" and t1["parentId"] is None and t1["path"] is None, "title bin item")
    data, _ = call(c, "list_bin_items", {"recursive": False})
    check([x["itemId"] for x in data["items"]] == ["folder_1", "folder_2", "item_3_3", "item_t1"], "recursive:false = top level")
    data, _ = call(c, "list_bin_items", {"folderId": "folder_1"})
    check([x["itemId"] for x in data["items"]] == ["item_1_1", "item_2_2"], "folderId filter")
    data, _ = call(c, "list_bin_items", {"folderId": "folder_2"})
    check(data["items"] == [] and data["total"] == 0, "empty folder")
    seen, off = [], 0
    while off is not None and len(seen) < 50:
        data, _ = call(c, "list_bin_items", {"offset": off, "limit": 4})
        seen += [x["itemId"] for x in data["items"]]
        off = data["nextOffset"]
    check(seen == [x["itemId"] for x in exp], "bin paging chain covers every item once")

    bad = []
    for e in exp:
        data, is_err = call(c, "get_bin_item", {"itemId": e["itemId"]})
        if is_err:
            bad.append((e["itemId"], err_code(data)))
            continue
        it = data["item"]
        base = {k: it[k] for k in e}
        dd = same(base, e)
        if dd:
            bad.append((e["itemId"], dd))
        if sorted(it["clips"]) != sorted(used.get(e["itemId"], [])):
            bad.append((e["itemId"], "clips"))
        r = next(x for x in raw if x["id"] == e["itemId"])
        if e["kind"] == "file" and (it["proxy"]["status"] != r["proxy"] or it["metadata"]["resolution"] != r["res"]):
            bad.append((e["itemId"], "proxy/metadata"))
    check(not bad, f"get_bin_item == bin model for every item ({bad[:3]})")
    data, _ = call(c, "get_bin_item", {"itemId": "folder_1"})
    check(data["item"]["children"] == ["item_1_1", "item_2_2"], "folder children")
    data, _ = call(c, "get_bin_item", {"itemId": "item_t1"})
    check(data["item"]["title"]["text"] == "Hello", "title item params")
    data, _ = call(c, "get_bin_item", {"itemId": "item_3_3"})
    check(sorted(data["item"]["clips"]) == ["a1a", "a1b", "a1c", "a2a"] and data["item"]["proxy"]["status"] == "none",
          f"sil.wav: used by 4 clips, proxy none ({data['item']['proxy']})")


def section_effects(c):
    log("== list_effect_types")
    data, is_err = call(c, "list_effect_types")
    types = {x["type"]: x for x in data.get("effectTypes", [])}
    check(not is_err and len(types) == 21 and set(types["sharpen"]["paramInfo"]) == {"amount", "radius", "threshold"} and "title" not in types and types["brightness"]["params"] == {"brightness": 0.5}
          and types["volume"]["mediaType"] == "audio" and types["curves"]["group"] == "Color"
          and types["volume"]["group"] is None and types["volume"]["category"] == "Audio Effects",
          f"list_effect_types catalog ({len(types)} types)")
    data, _ = call(c, "list_effect_types", {"mediaType": "audio"})
    check([x["type"] for x in data["effectTypes"]] == ["volume", "cleanvoice"], "mediaType audio filter")


def section_invalid(c):
    log("== invalid arguments / not_found")
    cases = [
        ("list_clips", {"bogus": 1}, "invalid_argument", "'bogus'"),
        ("list_clips", {"limit": 0}, "invalid_argument", ">= 1"),
        ("list_clips", {"limit": 1001}, "invalid_argument", "<= 1000"),
        ("list_clips", {"limit": 2.5}, "invalid_argument", "integer"),
        ("list_clips", {"offset": -1}, "invalid_argument", ">= 0"),
        ("list_clips", {"fields": ["bogus"]}, "invalid_argument", "one of"),
        ("list_clips", {"fields": []}, "invalid_argument", "at least 1"),
        ("list_clips", {"from_s": -1}, "invalid_argument", ">= 0"),
        ("list_clips", {"from_s": 5, "to_s": 5}, "invalid_argument", "to_s"),
        ("list_clips", {"trackId": 5}, "invalid_argument", "string"),
        ("list_clips", {"clipIds": []}, "invalid_argument", "at least 1"),
        ("list_clips", {"clipIds": "v1a"}, "invalid_argument", "array"),
        ("list_clips", {"trackId": "V9"}, "not_found", "V9"),
        ("list_clips", {"clipIds": ["v1a", "nope"]}, "not_found", "nope"),
        ("get_clip", {}, "invalid_argument", "clipId is required"),
        ("get_clip", {"clipId": "nope"}, "not_found", "nope"),
        ("get_project", {"x": 1}, "invalid_argument", "'x'"),
        ("get_status", {"x": 1}, "invalid_argument", "'x'"),
        ("list_transitions", {"trackId": "V9"}, "not_found", "V9"),
        ("list_bin_items", {"folderId": "nope"}, "not_found", "nope"),
        ("list_bin_items", {"folderId": "item_1_1"}, "invalid_argument", "not a folder"),
        ("list_bin_items", {"recursive": "yes"}, "invalid_argument", "boolean"),
        ("get_bin_item", {"itemId": "nope"}, "not_found", "nope"),
        ("list_effect_types", {"mediaType": "image"}, "invalid_argument", "one of"),
    ]
    for name, args, code, needle in cases:
        data, is_err = call(c, name, args)
        check(is_err and err_code(data) == code and needle in err_msg(data),
              f"{name} {json.dumps(args)} -> {code} ({err_code(data)}: {err_msg(data)!r:.90})")
    raw, _ = call(c, "no_such_tool", {})
    check(raw.get("error", {}).get("code") == -32602, "unknown tool -> -32602")


def snapshot(A, c):
    st, _ = call(c, "get_status")
    return {"state": A.eval(f"{P}.serializeTimelineState()"),
            "undo": A.eval(f"{P}.undoCount"), "rev": st["revision"],
            "pos": A.eval("root.timelineEngineRef.position"),
            "commits": A.eval("root.timelineEngineRef.commitStats().issued"),
            "unsaved": A.eval("root.hasUnsavedChanges()")}


def section_versions(A):
    log("== 2025-03-26 client: text-only results, no outputSchema")
    old = McpStdioClient(relay_cmd(), env=relay_env(), stderr_path=os.path.join(OUT_DIR, "mcp_read_old.stderr.log"))
    try:
        old.initialize(protocol="2025-03-26", name="gcs-old")
        tools = old.list_tools()
        check(all("outputSchema" not in t and "title" not in t for t in tools), "no outputSchema/title for 2025-03-26")
        r = old.request("tools/call", {"name": "list_tracks", "arguments": {}})
        res = r["result"]
        check("structuredContent" not in res and json.loads(res["content"][0]["text"])["tracks"][0]["trackId"] == "V2",
              "list_tracks result is text JSON only")
    finally:
        old.close()


def section_fps(c, A):
    log("== 29.97 fps fixture: frames / timecodes")
    A.load_project(A.fixture_b, 3)
    st = state(A)
    data, _ = call(c, "get_project")
    fps = 30000 / 1001
    check(abs(data["fps"] - fps) < 1e-12 and data["frameRate"] == {"num": 30000, "den": 1001}
          and data["fpsSetting"] == "30000/1001", f"fps 30000/1001 ({data['fps']})")
    data, _ = call(c, "list_clips")
    exp = [expected_clip(x, fps, transitions_of(st, fps), set(), False) for x in sort_clips(st)]
    d = same(data["clips"], exp)
    check(d is None, f"list_clips at 29.97 == oracle ({d})")
    by = {x["clipId"]: x for x in data["clips"]}
    check(by["x1"]["endFrame"] == 300 and by["x1"]["end_tc"] == "00:00:10:00", f"x1 10 s -> frame 300, {by['x1']['end_tc']}")
    check(by["x2"]["startFrame"] == 375 and by["x2"]["start_tc"] == "00:00:12:15"
          and by["x2"]["durationFrames"] == 24, f"x2 12.5 s -> frame 375 / {by['x2']['start_tc']}, 24 frames")
    check(by["y1"]["startFrame"] == 30 and by["y1"]["start_tc"] == "00:00:01:00", f"y1 1.001 s -> frame 30 ({by['y1']['start_tc']})")


def section_perf(c, A):
    log("== perf: 2000 synthetic clips, list_clips(limit 1000)")
    # setup, not the measurement (that is list_clips below): ~17 s on a loaded desktop, past the 10 s
    # default socket timeout
    A.api._sock.settimeout(180)
    A.exec(f"{P}.devGenerateClips(2000); return true;")
    A.api._sock.settimeout(10)
    n = A.eval(f"{P}.clipsModel.count")
    times = []
    for _ in range(3):
        t0 = time.monotonic()
        data, is_err = call(c, "list_clips", {"limit": 1000})
        times.append((time.monotonic() - t0) * 1000)
    check(not is_err and data["total"] == n and len(data["clips"]) == 1000 and data["nextOffset"] == 1000,
          f"list_clips over {n} clips: 1000 returned, nextOffset 1000")
    with open(A.log_path, errors="replace") as f:
        ms = [int(m.group(1)) for m in re.finditer(r"tool list_clips by gcs-test ok\s+(\d+) ms", f.read())]
    app_ms = ms[-3:]
    log(f"  list_clips(limit 1000) over {n} clips: app {app_ms} ms, round trip {[round(t) for t in times]} ms")
    check(app_ms and min(app_ms) < 150, f"list_clips(limit 1000) < 150 ms in the app (best {min(app_ms) if app_ms else '?'} ms)")
    for _ in range(3):
        call(c, "get_status")
        call(c, "get_project")
    with open(A.log_path, errors="replace") as f:
        txt = f.read()
    gs = [int(m.group(1)) for m in re.finditer(r"tool get_status by gcs-test ok\s+(\d+) ms", txt)][-3:]
    gp = [int(m.group(1)) for m in re.finditer(r"tool get_project by gcs-test ok\s+(\d+) ms", txt)][-3:]
    log(f"  over {n} clips: get_status {gs} ms, get_project {gp} ms (both run main.qml hasUnsavedChanges())")


def main():
    fx_dir = tempfile.mkdtemp(prefix="rfx.", dir=RUN_DIR)
    fa, fb = read_fixture.make(fx_dir)
    mcp_env.remove_autosaves(fx_dir)
    A = Instance("R").start()
    A.fixture, A.fixture_b = fa, fb
    A.wait_mcp()
    c = McpStdioClient(relay_cmd(), env=relay_env(), stderr_path=os.path.join(OUT_DIR, "mcp_read_relay.stderr.log"))
    try:
        c.initialize()
        tools = c.list_tools()
        section_schemas(c, tools)
        section_no_project(c)

        A.load_project(fa, 9)
        # Let the async metadata extraction settle (bin roles must not change mid-comparison).
        wait_until(lambda: A.eval("(function(){var b=Backend.projectBinModel;"
                                  "return b.getItemMetadata('item_1_1').resolution!==''"
                                  "&&b.getItemMetadata('item_2_2').resolution!=='';})()") is True,
                   60, "bin metadata extracted")
        time.sleep(1.5)
        wait_until(lambda: A.eval("root.timelineEngineRef && root.timelineEngineRef.commitStats().inFlight === false"),
                   30, "engine idle")
        st = state(A)
        fps = 25.0
        before = snapshot(A, c)

        section_project(c, A, st, fps)
        section_clips(c, A, st, fps)
        section_bin(c, A, st)
        section_effects(c)
        section_invalid(c)

        after = snapshot(A, c)
        for k in before:
            check(before[k] == after[k], f"reads changed nothing: {k} ({before[k] if k != 'state' else '...'}"
                                         f" -> {after[k] if k != 'state' else '...'})")
        section_versions(A)
        section_fps(c, A)
        section_perf(c, A)
    finally:
        c.close()
        A.quit()
        mcp_env.remove_autosaves(fx_dir)

    log("")
    log(f"=== {PASSES[0]} passed, {len(FAILS)} failed ===")
    for f in FAILS:
        log(f"  FAIL {f}")
    sys.exit(1 if FAILS else 0)


if __name__ == "__main__":
    main()
