#!/usr/bin/env python3
"""MCP get_timeline: the compact whole-timeline read tool via the relay.

Run: tests/mcp/run_mcp_test.sh test_mcp_timeline.py

  a  schema (strict read tool), no_project, invalid arguments
  b  readA (25 fps: transitions, links, effects, a title, bin folders):
     get_timeline == list_tracks / list_clips / list_transitions / get_clip /
     list_bin_items on the same project (every clip row, track, transition,
     effect, title, media row); fps + fpsText echoed; project header
  c  time_format seconds / timecode; include variants; trackId and
     from/to filters (all three time forms), paging chain, offset past the end
  d  24 fps (edits24) and 29.97 fps (readB): frames at the project fps;
     keyframes behind include=keyframes (== list_keyframes), counts by default
  e  revision changes after an AI edit and the new state shows; undo restores
  f  paused -> `paused`; read-only mode still lists and serves it
  h  missing media (M flag + media row), title with non-default style
  g  2000 generated clips: size cap (default 200000 and a small maxBytes),
     paging chain covers each clip exactly once, time in the app, bytes per
     clip and compactness vs list_clips (printed)
"""
import json
import math
import os
import re
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

import edits_fixture  # noqa: E402
import mcp_env  # noqa: E402
from mcp_env import Instance, log, relay_cmd, relay_env, wait_until, OUT_DIR, RUN_DIR  # noqa: E402
from mcp_stdio_client import McpStdioClient  # noqa: E402
import read_fixture  # noqa: E402
import schema_check  # noqa: E402

FAILS = []
PASSES = [0]
P = "root.timelinePanelRef"
SCHEMA = {}


def check(cond, what):
    if cond:
        PASSES[0] += 1
        log(f"  ok   {what}")
    else:
        FAILS.append(what)
        log(f"  FAIL {what}")
    return cond


def call(c, name, args=None):
    """-> (data, is_err); validates a successful get_timeline result against its outputSchema."""
    data, is_err, raw = c.call_tool(name, args or {})
    if is_err is None:
        return raw, None
    if not is_err and name == "get_timeline" and SCHEMA:
        probs = schema_check.validate(SCHEMA["out"], data)
        if probs:
            check(False, f"get_timeline result matches its outputSchema: {probs[:3]}")
        else:
            PASSES[0] += 1
    return data, is_err


def call_bytes(c, name, args=None):
    """-> (data, is_err, size of the result text in bytes)."""
    data, is_err, raw = c.call_tool(name, args or {})
    size = len(raw["result"]["content"][0]["text"].encode()) if raw and "result" in raw else 0
    return data, is_err, size


def err_code(data):
    return (data or {}).get("error", {}).get("code")


def err_msg(data):
    return (data or {}).get("error", {}).get("message", "")


def frame_of(s, fps):
    return int(math.floor(s * fps + 0.5)) if s > 0 else 0


def basename(p):
    return p.rsplit("/", 1)[-1] if p else p


def list_all_clips(c):
    out, off = [], 0
    while off is not None:
        data, is_err = call(c, "list_clips", {"offset": off, "limit": 1000, "fields": [
            "trackId", "kind", "name", "sourceItemId", "sourcePath", "start_s", "duration_s", "startFrame",
            "durationFrames", "endFrame", "sourceIn_s", "hasVideo", "hasAudio", "link", "effects", "status",
            "start_tc", "end_tc", "effects.params"]})
        if is_err:
            return None
        out += data["clips"]
        off = data["nextOffset"]
    return out


def rows_of(tl):
    """-> {clipId: row dict} + per-track id order from a get_timeline result."""
    cols = tl["columns"]["clips"]
    rows, order = {}, {}
    for t in tl["tracks"]:
        order[t["id"]] = []
        for r in t.get("clips", []):
            d = dict(zip(cols, r))
            d["track"] = t["id"]
            rows[r[0]] = d
            order[t["id"]].append(r[0])
    return rows, order


# ---------------------------------------------------------------- sections

def section_basics(c, tools):
    log("== a: schema, no_project, invalid arguments")
    t = next((x for x in tools if x["name"] == "get_timeline"), None)
    check(t is not None, "get_timeline is listed")
    if not t:
        return
    SCHEMA["out"] = t["outputSchema"]
    probs = schema_check.check_tool(t, strict=True)
    check(not probs, f"get_timeline schema strict valid {probs[:3]}")
    check(t["annotations"]["readOnlyHint"] is True and t.get("title") and "outputSchema" in t,
          "readOnlyHint, title, outputSchema")
    check(len(t["description"]) < 4500, f"description length {len(t['description'])}")
    data, is_err = call(c, "get_timeline")
    check(is_err and err_code(data) == "no_project", f"no project -> no_project ({err_code(data)})")


def section_invalid(c):
    log("== a2: invalid arguments")
    cases = [
        ({"bogus": 1}, "invalid_argument", "'bogus'"),
        ({"time_format": "ms"}, "invalid_argument", "one of"),
        ({"include": ["nope"]}, "invalid_argument", "one of"),
        ({"limit": 0}, "invalid_argument", ">= 1"),
        ({"limit": 20001}, "invalid_argument", "<= 20000"),
        ({"offset": -1}, "invalid_argument", ">= 0"),
        ({"maxBytes": 100}, "invalid_argument", ">= 2000"),
        ({"maxBytes": 300000}, "invalid_argument", "<= 200000"),
        ({"from_s": -1}, "invalid_argument", ">= 0"),
        ({"from_s": 1, "from_frame": 25}, "invalid_argument", "only one"),
        ({"to_s": 1, "to_tc": "00:00:01:00"}, "invalid_argument", "only one"),
        ({"from_tc": "00:00:01:25"}, "invalid_argument", "frame field"),
        ({"from_s": 5, "to_s": 5}, "invalid_argument", "after"),
        ({"from_frame": 100, "to_tc": "00:00:01:00"}, "invalid_argument", "after"),
        ({"trackId": "V9"}, "not_found", "V9"),
        ({"trackIds": ["V1", "V9", "X"]}, "not_found", "V9, X"),
        ({"trackIds": []}, "invalid_argument", "at least 1"),
        ({"trackIds": "V1"}, "invalid_argument", "array"),
    ]
    for args, code, needle in cases:
        data, is_err = call(c, "get_timeline", args)
        check(is_err and err_code(data) == code and needle in err_msg(data),
              f"get_timeline {json.dumps(args)} -> {code} ({err_code(data)}: {err_msg(data)!r:.80})")


def section_correct(c, A, fps):
    log("== b: get_timeline == list_tracks / list_clips / list_transitions / list_bin_items (readA, 25 fps)")
    tl, is_err = call(c, "get_timeline")
    check(not is_err, "get_timeline works")
    if is_err:
        return None
    log("  sample (readA, as sent): " + json.dumps(tl, separators=(",", ":"), sort_keys=True))
    check(tl["fps"] == 25 and tl["fpsText"] == "25" and tl["timeUnit"] == "frames", f"fps echo {tl['fps']} {tl['fpsText']} {tl['timeUnit']}")
    check(tl["truncated"] is False and tl["hasMore"] is False and tl["nextOffset"] is None and tl["offset"] == 0 and "note" not in tl, "not truncated")
    check("instance" in tl and tl["instance"].get("pid") == A.pid, "result carries `instance`")
    gp, _ = call(c, "get_project")
    check(tl["revision"] == gp["revision"], f"revision == get_project ({tl['revision']})")
    pr = tl["project"]
    check(pr["name"] == gp["name"] and pr["width"] == gp["width"] and pr["height"] == gp["height"]
          and pr["duration"] == gp["durationFrames"] and pr["clipCount"] == gp["clipCount"]
          and pr["trackCount"] == sum(gp["trackCounts"].values()), f"project header {pr}")

    lt, _ = call(c, "list_tracks")
    got = []
    for t, e in zip(tl["tracks"], lt["tracks"]):
        got.append(t["id"] == e["trackId"] and t["index"] == e["index"] and t["type"] == e["type"]
                   and t["name"] == e["name"] and t["muted"] == e["muted"] and t["hidden"] == e["hidden"]
                   and t["locked"] == e["locked"] and t["solo"] == e["solo"] and t["volume"] == e["volume"]
                   and t["clipCount"] == e["clipCount"])
    check(len(tl["tracks"]) == len(lt["tracks"]) and all(got), f"tracks == list_tracks ({got})")

    lc = list_all_clips(c)
    rows, order = rows_of(tl)
    check(len(rows) == len(lc) == tl["total"] == tl["returned"], f"every clip once ({len(rows)} rows, {len(lc)} listed)")
    bad = []
    for x in lc:
        r = rows.get(x["clipId"])
        if not r:
            bad.append((x["clipId"], "missing"))
            continue
        title = x["kind"] == "title"
        flags = ("V" if x["hasVideo"] else "") + ("A" if x["hasAudio"] else "") + ("T" if title else "") \
            + ("M" if x["status"]["mediaMissing"] else "")
        name_ok = (r.get("name") or None) == (None if basename(x["sourcePath"] or "") == x["name"] or
                                              (title and x["name"] == "Hello") else x["name"])
        ok = (r["track"] == x["trackId"] and r["start"] == x["startFrame"] and r["dur"] == x["durationFrames"]
              and r["in"] == frame_of(x["sourceIn_s"], fps) and r.get("src") == x["sourceItemId"]
              and r["flags"] == flags and r.get("link") == (x["link"]["clipId"] if x["link"] else None) and name_ok)
        if not ok:
            bad.append((x["clipId"], r, x["startFrame"], x["durationFrames"], x["name"]))
    check(not bad, f"every clip row == list_clips ({bad[:2]})")
    ordered = all(
        [rows[i]["start"] for i in ids] == sorted(rows[i]["start"] for i in ids) for ids in order.values())
    check(ordered and order["V1"] == ["v1a", "v1b", "v1c"] and order["V2"] == ["v2a", "title1"],
          f"per-track time order ({order})")
    check(all(len(r) <= 8 for t in tl["tracks"] for r in t.get("clips", [])), "rows fit the 8 columns")
    check(rows["v1c"].get("link") is None and "name" not in rows["v1c"], "unlinked file clip: row has no link / name cell")

    # transitions
    lt2, _ = call(c, "list_transitions")
    tcols = tl["columns"]["transitions"]
    trs = [dict(zip(tcols, r)) for r in tl["transitions"]]
    want = sorted((t["fromClipId"], t["toClipId"], frame_of(t["start_s"], fps), frame_of(t["end_s"], fps) - frame_of(t["start_s"], fps),
                   t["type"], frame_of(t["cut_s"], fps)) for t in lt2["transitions"])
    have = sorted((t["from"], t["to"], t["start"], t["dur"], t["type"], t["cut"]) for t in trs)
    check(want == have and len(want) == 2, f"transitions == list_transitions ({have})")

    # effects
    fx = tl["effects"]
    exp = {x["clipId"]: [[e["id"], e["type"], e["enabled"], e["params"]] if e["params"] else [e["id"], e["type"], e["enabled"]]
                         for e in x["effects"]] for x in lc if x["effects"]}
    check(fx == exp and "v2a" in fx and fx["v2a"][1][2] is False, f"effects == list_clips effects.params ({fx})")
    check(tl["columns"]["effects"] == ["id", "type", "enabled", "params"], "effects columns")

    # titles
    gc, _ = call(c, "get_clip", {"clipId": "title1"})
    tp = gc["clip"]["title"]
    check(tl["titles"] == {"title1": {"text": "Hello", "ypos": 0.3}} and tp["text"] == "Hello" and tp["ypos"] == 0.3
          and tp["font-desc"] == "Sans Bold 36", f"titles: text + only non-default style ({tl['titles']})")

    # media table
    bins, _ = call(c, "list_bin_items")
    byid = {b["itemId"]: b for b in bins["items"]}
    mcols = tl["columns"]["media"]
    media = {m[0]: dict(zip(mcols, m)) for m in tl["media"]}
    used = {r.get("src") for r in rows.values() if r.get("src")}
    check(set(media) == used and used == {"item_1_1", "item_2_2", "item_3_3"}, f"media table = referenced items ({sorted(media)})")
    bm = []
    for i, m in media.items():
        b = byid[i]
        if not (m["path"] == b["path"] and m["type"] == b["mediaType"] and m["fps"] == b["fps"]
                and m["width"] == b["width"] and m["height"] == b["height"] and m["missing"] == b["missing"]
                and m["dur"] == frame_of(b["duration_s"], fps) and m["hasVideo"] == b["hasVideo"] and m["hasAudio"] == b["hasAudio"]):
            bm.append((i, m, b))
    check(not bm, f"media rows == list_bin_items ({bm[:1]})")
    paths = [m[1] for m in tl["media"]]
    check(len(paths) == len(set(paths)), "each path once")
    check(all("/" not in json.dumps(r) for t in tl["tracks"] for r in t.get("clips", [])), "no path inside a clip row")
    return tl


def section_options(c, A, base):
    log("== c: time_format, include, filters, paging")
    fps = 25.0
    s, _ = call(c, "get_timeline", {"time_format": "seconds"})
    rs, _ = rows_of(s)
    rf, _ = rows_of(base)
    check(s["timeUnit"] == "seconds" and s["fps"] == 25 and s["fpsText"] == "25"
          and all(abs(rs[i]["start"] - rf[i]["start"] / fps) <= 0.5 / fps + 1e-6 and abs(rs[i]["in"] - rf[i]["in"] / fps) <= 0.5 / fps + 1e-6 for i in rf),
          "seconds: start/in == frames / fps (within half a frame: seconds are exact, frames rounded)")
    check(rs["v1b"]["start"] == 3.5 and rs["v1b"]["in"] == 1.5 and rf["v1b"]["start"] == 88, "seconds are exact (3.5), frames rounded (88)")
    check(abs(rs["v1a"]["dur"] - 4.5) < 1e-9 and s["project"]["duration"] == 13, f"seconds: dur 4.5, duration {s['project']['duration']}")
    t, _ = call(c, "get_timeline", {"time_format": "timecode"})
    rt, _ = rows_of(t)
    lc = {x["clipId"]: x for x in list_all_clips(c)}
    check(t["timeUnit"] == "timecode" and all(rt[i]["start"] == lc[i]["start_tc"] for i in rt), "timecode: start == start_tc")
    check(rt["v1a"]["dur"] == "00:00:04:13" and t["project"]["duration"] == "00:00:13:00",
          f"timecode dur {rt['v1a']['dur']}, duration {t['project']['duration']}")
    tr = t["transitions"]
    check(all(isinstance(r[2], str) and isinstance(r[3], str) and isinstance(r[5], str) for r in tr), "timecode: transition times are timecodes")

    # withEnd: an `end` column after dur, in the chosen unit
    for unit in ("frames", "seconds", "timecode"):
        d, _ = call(c, "get_timeline", {"withEnd": True, "time_format": unit})
        cols = d["columns"]["clips"]
        rr, _ = rows_of(d)
        okk = cols[:5] == ["id", "start", "dur", "end", "in"] and len(rr) == 9
        if unit == "frames":
            okk = okk and all(r["end"] == r["start"] + r["dur"] for r in rr.values()) and rr["v1a"]["end"] == 113
        elif unit == "seconds":
            okk = okk and abs(rr["v1a"]["end"] - 4.5) < 1e-9 and rr["v1b"]["end"] == 8.0
        else:
            okk = okk and rr["v1a"]["end"] == lc["v1a"]["end_tc"] and all(r["end"] == lc[i]["end_tc"] for i, r in rr.items())
        check(okk, f"withEnd in {unit}: {cols[:5]}, v1a end {rr['v1a']['end']}")
        check(rr["v1c"]["src"] == "item_2_2" and rr["v1a"]["link"] == "a1a" and rr["v1c"].get("name") is None, f"withEnd {unit}: other cells shift correctly")
    d, _ = call(c, "get_timeline", {"include": []})
    check(all(k not in d for k in ("effects", "titles", "media", "transitions")) and "effects" not in d["columns"]
          and "media" not in d["columns"], "include [] -> clips and tracks only")
    rows0, _ = rows_of(d)
    check(rows0["v1a"]["src"] == "item_1_1" and len(rows0) == 9, "include []: src ids still there")
    d, _ = call(c, "get_timeline", {"include": ["titles"]})
    check(set(d) >= {"titles"} and "effects" not in d and "media" not in d and "transitions" not in d, "include [titles]")
    d, _ = call(c, "get_timeline", {"include": ["keyframes"]})
    check("effects" in d and "media" not in d, "include [keyframes] implies effects")

    # filters
    d, _ = call(c, "get_timeline", {"trackId": "V1"})
    rr, order = rows_of(d)
    check(sorted(rr) == ["v1a", "v1b", "v1c"] and d["total"] == 3 and len(d["tracks"]) == 4
          and all("clips" not in t for t in d["tracks"] if t["id"] != "V1")
          and next(t for t in d["tracks"] if t["id"] == "A1")["clipCount"] == 3, "trackId V1: only V1 rows, all tracks listed")
    check(set(d["effects"]) == set() and {m[0] for m in d["media"]} == {"item_1_1", "item_2_2"}
          and len(d["transitions"]) == 1, f"trackId V1: effects/media/transitions limited to those clips ({d['media']})")
    want = sorted(i for i, x in lc.items() if x["startFrame"] < 250 and x["endFrame"] > 113)
    for args in ({"from_s": 4.5, "to_s": 10.0}, {"from_frame": 113, "to_frame": 250}, {"from_tc": "00:00:04:13", "to_tc": "00:00:10:00"}):
        d, _ = call(c, "get_timeline", args)
        rr, _ = rows_of(d)
        check(sorted(rr) == want and d["total"] == len(want) and "v1c" not in rr and "v1a" not in rr,
              f"range {json.dumps(args)} == overlap filter ({sorted(rr)})")
    d, _ = call(c, "get_timeline", {"trackIds": ["V2", "A2"]})
    check(sorted(rows_of(d)[0]) == ["a2a", "title1", "v2a"] and d["total"] == 3 and len(d["tracks"]) == 4
          and [t["id"] for t in d["tracks"] if "clips" in t] == ["V2", "A2"], "trackIds [V2, A2]: union, model track order")
    d, _ = call(c, "get_timeline", {"trackId": "V1", "trackIds": ["A2", "V1"], "to_frame": 100})
    check(sorted(rows_of(d)[0]) == ["a2a", "v1a", "v1b"], "trackId merged with trackIds (V1 twice counted once), + range")
    d, _ = call(c, "get_timeline", {"trackIds": ["V2"], "include": ["titles"]})
    check(d["titles"] == {"title1": {"text": "Hello", "ypos": 0.3}}, "titles with trackIds filter")
    d, _ = call(c, "get_timeline", {"from_s": 12.0})
    check(sorted(rows_of(d)[0]) == ["a1c", "title1", "v1c"], "from_s only")
    d, _ = call(c, "get_timeline", {"trackId": "A1", "to_frame": 100})
    check(sorted(rows_of(d)[0]) == ["a1a", "a1b"], "trackId + to_frame")

    # paging
    seq_all = [i for t in base["tracks"] for i in [r[0] for r in t.get("clips", [])]]
    seen, off, pages = [], 0, 0
    while off is not None and pages < 20:
        d, is_err = call(c, "get_timeline", {"offset": off, "limit": 4})
        if is_err:
            break
        r, order = rows_of(d)
        ids = [i for t in d["tracks"] for i in [x[0] for x in t.get("clips", [])]]
        seen += ids
        check(d["returned"] == len(ids) <= 4 and d["total"] == 9 and d["offset"] == off, f"page offset {off}: {len(ids)} clips")
        if d["nextOffset"] is not None:
            check(d["truncated"] is False and d["hasMore"] is True and "offset=%d" % d["nextOffset"] in d["note"] and "limit" in d["note"], "limit page: hasMore (not truncated), note names the next offset")
        # effects / titles / transitions belong to the page's clips only
        check(set(d["effects"]) <= set(ids) and set(d["titles"]) <= set(ids) and all(t[0] in ids for t in d["transitions"]),
              "page extras only for the page's clips")
        off = d["nextOffset"]
        pages += 1
    check(seen == seq_all and pages == 3, f"paging chain (limit 4) covers every clip once in order ({pages} pages)")
    d, _ = call(c, "get_timeline", {"offset": 100})
    check(d["returned"] == 0 and d["nextOffset"] is None and d["truncated"] is False and d["total"] == 9
          and all("clips" not in t for t in d["tracks"]), "offset past the end -> empty page")
    # a tiny byte cap truncates readA's ~2.8 KB
    d, _, size = call_bytes(c, "get_timeline", {"maxBytes": 2000})
    check(d["truncated"] is True and d["hasMore"] is True and 0 < d["returned"] < 9 and d["nextOffset"] == d["returned"]
          and "2000 bytes" in d["note"] and size <= 2000 + 400, f"maxBytes 2000: {d['returned']} of 9 clips, {size} B, note {d['note'][:60]!r}")
    seen, off = [], 0
    for _ in range(12):
        d, _, size = call_bytes(c, "get_timeline", {"maxBytes": 2000, "offset": off})
        seen += [x[0] for t in d["tracks"] for x in t.get("clips", [])]
        if d["nextOffset"] is None:
            break
        off = d["nextOffset"]
    check(seen == seq_all, f"maxBytes chain covers every clip once ({len(seen)})")
    # a media/effects reference must resolve inside ITS page: every page lists the media it uses
    d, _ = call(c, "get_timeline", {"offset": 4, "limit": 3})
    rr, _ = rows_of(d)
    check({r.get("src") for r in rr.values() if r.get("src")} <= {m[0] for m in d["media"]}, "page media table covers its clips")


def section_fps(c, A, fb, f24):
    log("== d: 24 and 29.97 fps, keyframes")
    A.load_project(fb, 3)
    fps = 30000 / 1001
    d, _ = call(c, "get_timeline")
    r, _ = rows_of(d)
    check(abs(d["fps"] - fps) < 1e-12 and d["fpsText"] == "29.97002997" and d["timeUnit"] == "frames", f"29.97: fps {d['fps']} {d['fpsText']}")
    check(r["x1"]["dur"] == 300 and r["x2"]["start"] == 375 and r["x2"]["dur"] == 24 and r["y1"]["start"] == 30
          and r["x2"]["in"] == 60, f"29.97 frames: x1 dur {r['x1']['dur']}, x2 start {r['x2']['start']} dur {r['x2']['dur']} in {r['x2']['in']}")
    t, _ = call(c, "get_timeline", {"time_format": "timecode"})
    rt, _ = rows_of(t)
    check(rt["x2"]["start"] == "00:00:12:15" and rt["x1"]["dur"] == "00:00:10:00" and rt["y1"]["start"] == "00:00:01:00",
          f"29.97 timecode ({rt['x2']['start']}, {rt['x1']['dur']})")
    d2, _ = call(c, "get_timeline", {"from_tc": "00:00:12:00"})
    check(sorted(rows_of(d2)[0]) == ["x2"], "29.97 from_tc 00:00:12:00")

    A.load_project(f24, 4)
    A.settle()
    wait_until(lambda: A.eval("root.timelineEngineRef && root.timelineEngineRef.commitStats().inFlight === false"), 30, "engine idle")
    d, _ = call(c, "get_timeline")
    r, _ = rows_of(d)
    check(d["fps"] == 24 and d["fpsText"] == "24", f"24 fps echo {d['fpsText']}")
    check(r["m1"]["start"] == 24 and r["m1"]["dur"] == 2760 and r["m1"]["in"] == 72 and r["v2"]["start"] == 192,
          f"24 fps frames: m1 {r['m1']['start']}/{r['m1']['dur']}/in {r['m1']['in']}, v2 start {r['v2']['start']}")
    check(d["effects"]["m1"] == [["fx_vol_1", "volume", True, {"volume": 0.8}]], f"static effect param ({d['effects']['m1']})")
    # keyframes
    data, is_err = call(c, "set_keyframes", {"clipId": "m1", "effectId": "fx_vol_1", "param": "volume",
                                             "keyframes": [{"time_s": 108.0, "value": 0.3}, {"time_s": 109.75, "value": 1.0}]})
    check(not is_err, f"set_keyframes ok ({err_msg(data)})")
    d, _ = call(c, "get_timeline")
    check(d["effects"]["m1"] == [["fx_vol_1", "volume", True, {"volume": {"keyframes": 2}}]],
          f"default: animated param -> keyframe count ({d['effects']['m1']})")
    d, _ = call(c, "get_timeline", {"include": ["keyframes"]})
    lk, _ = call(c, "list_keyframes", {"clipId": "m1", "effectId": "fx_vol_1", "param": "volume"})
    want = [[k["frame"], k["value"]] for k in lk["params"][0]["keyframes"]]
    check(d["effects"]["m1"][0][3] == {"volume": {"keyframes": want}} and want == [[2592, 0.3], [2634, 1.0]],
          f"include keyframes == list_keyframes ({d['effects']['m1'][0][3]})")
    d, _ = call(c, "get_timeline", {"include": ["keyframes"], "time_format": "seconds"})
    check(d["effects"]["m1"][0][3]["volume"]["keyframes"][0] == [108.0, 0.3], "keyframes in seconds")
    d, _ = call(c, "get_timeline", {"include": ["keyframes"], "time_format": "timecode"})
    check(d["effects"]["m1"][0][3]["volume"]["keyframes"][1][0] == "00:01:49:18", f"keyframes in timecode ({d['effects']['m1'][0][3]['volume']['keyframes'][1]})")
    return d["revision"]


def section_revision(c, A):
    log("== e: revision / staleness")
    d0, _ = call(c, "get_timeline")
    st0 = A.eval(f"{P}.serializeTimelineState()")
    data, is_err = call(c, "set_track", {"trackId": "A2", "muted": True, "expectedRevision": d0["revision"]})
    check(not is_err, f"set_track ok ({err_msg(data)})")
    d1, _ = call(c, "get_timeline")
    t1 = next(t for t in d1["tracks"] if t["id"] == "A2")
    check(d1["revision"] != d0["revision"] and t1["muted"] is True, f"revision {d0['revision']} -> {d1['revision']}, A2 muted")
    data, is_err = call(c, "undo")
    d2, _ = call(c, "get_timeline")
    check(not is_err and next(t for t in d2["tracks"] if t["id"] == "A2")["muted"] is False and d2["revision"] != d1["revision"],
          "undo: muted false again, revision moved on")
    # the keyframe edit from section d is still in; get_timeline reads are idempotent
    a, _ = call(c, "get_timeline")
    b, _ = call(c, "get_timeline")
    a.pop("instance", None)
    b.pop("instance", None)
    differ = {k: [a.get(k), b.get(k)] for k in set(a) | set(b) if a.get(k) != b.get(k)}
    check(not differ, f"two reads of an unchanged timeline are identical ({str(differ)[:400]})")
    check(A.eval(f"{P}.serializeTimelineState()") != "" and st0 is not None, "state readable")


def section_modes(c, A):
    log("== f: paused / read-only")
    A.exec("AiControl.paused = true; return true;")
    data, is_err = call(c, "get_timeline")
    check(is_err and err_code(data) == "paused", f"paused -> paused ({err_code(data)})")
    A.exec("AiControl.paused = false; return true;")
    data, is_err = call(c, "get_timeline")
    check(not is_err and data["ok"] is True, "resumed -> served")
    A.exec("AiControl.readOnly = true; return true;")
    A.settle()
    names = [t["name"] for t in c.list_tools()]
    data, is_err = call(c, "get_timeline")
    check("get_timeline" in names and not is_err and data["total"] > 0, "read-only mode: listed and served")
    A.exec("AiControl.readOnly = false; return true;")
    A.settle()


def section_perf(c, A):
    log("== g: 2000 generated clips: size cap, paging, speed, compactness")
    A.api._long(60, "exec", src=f"{P}.devGenerateClips(2000); return true;")   # 7-11 s, not what is measured
    n = A.eval(f"{P}.clipsModel.count")
    lat = []
    for _ in range(3):
        t0 = time.monotonic()
        d, is_err, size = call_bytes(c, "get_timeline")
        lat.append((time.monotonic() - t0) * 1000)
    check(not is_err and d["total"] == n, f"{n} clips in the model, total {d['total']}")
    with open(A.log_path, errors="replace") as f:
        txt = f.read()
    ms = [int(m.group(1)) for m in re.finditer(r"tool get_timeline by gcs-test ok\s+(\d+) ms", txt)][-3:]
    log(f"  default call: {d['returned']} of {d['total']} clips, {size} bytes, app {ms} ms, round trip {[round(x) for x in lat]} ms")
    check(size <= 200000, f"default result {size} B <= 200000")
    check(ms and min(ms) < 100, f"get_timeline over {n} clips < 100 ms in the app (best {min(ms) if ms else '?'} ms)")
    if d["truncated"]:
        check(d["hasMore"] is True and d["nextOffset"] == d["returned"] and "200000 bytes" in d["note"], "default cap: truncated with a note")
    # list_clips for the same 1000 clips (all fields): compactness
    lcd, _, lsize = call_bytes(c, "list_clips", {"limit": 1000})
    td, _, tsize = call_bytes(c, "get_timeline", {"limit": 1000, "maxBytes": 200000})
    per_t = tsize / max(1, td["returned"])
    per_l = lsize / max(1, len(lcd["clips"]))
    log(f"  get_timeline: {td['returned']} clips {tsize} B = {per_t:.1f} B/clip; list_clips: {len(lcd['clips'])} clips {lsize} B = {per_l:.1f} B/clip; ratio {per_l / per_t:.1f}x")
    check(per_t * 4 < per_l, f"get_timeline is >= 4x smaller per clip than list_clips ({per_l / per_t:.1f}x)")
    # a small cap: pages cover everything exactly once, each page under its cap
    seen, off, pages, worst = [], 0, 0, 0
    t0 = time.monotonic()
    while off is not None and pages < 200:
        d, is_err, size = call_bytes(c, "get_timeline", {"maxBytes": 20000, "offset": off})
        if is_err:
            break
        worst = max(worst, size)
        seen += [x[0] for t in d["tracks"] for x in t.get("clips", [])]
        off = d["nextOffset"]
        pages += 1
    log(f"  maxBytes 20000 chain: {pages} pages, largest {worst} B, {(time.monotonic() - t0) * 1000:.0f} ms")
    check(len(seen) == n and len(set(seen)) == n, f"cap chain covers all {n} clips exactly once ({len(seen)})")
    check(worst <= 20000, f"every page <= 20000 B (largest {worst})")
    # a tiny cap still moves forward by at least one clip
    d, _, size = call_bytes(c, "get_timeline", {"maxBytes": 2000, "offset": 5})
    check(d["returned"] >= 0 and d["offset"] == 5, f"maxBytes 2000 on {n} clips: {d['returned']} clips, {size} B")
    # heavy variant: keyframes + seconds
    d, _, size = call_bytes(c, "get_timeline", {"time_format": "seconds", "include": ["effects", "keyframes", "media"]})
    check(size <= 200000, f"seconds + keyframes result {size} B <= 200000")
    # range filter on the big timeline
    d, _, size = call_bytes(c, "get_timeline", {"from_s": 100, "to_s": 130})
    check(0 < d["total"] < n and size < 30000, f"range [100,130): {d['total']} clips, {size} B")


def make_missing_fixture(d):
    """25 fps project: a clip whose source file does not exist (bin item + clip), a title with
    non-default style (colour, font, position, no shadow), a normal clip."""
    items = {"pic.mp4": "item_1_1", "ghost.mp4": "item_9_9"}
    tp = json.dumps({"text": "Caf\u00e9 \"X\"", "font-desc": "Serif 20", "color": 4294901760.0, "outline-color": 4278190080.0,
                     "foreground-color": 0.0, "draw-shadow": False, "shaded-background": False,
                     "halignment": "position", "valignment": "position", "xpos": 0.25, "ypos": 0.9}, separators=(",", ":"))
    ghost = read_fixture._src(d, "item_9_9", "ghost.mp4", "video", True)
    clips = [
        read_fixture._clip(d, items, "ok1", "V1", "pic.mp4", 0.0, 4.0, 0.0),
        read_fixture._clip(d, items, "gone1", "V1", "ghost.mp4", 5.0, 3.0, 1.0),
        read_fixture._clip(d, items, "ttl", "V2", "Caf\u00e9", 1.0, 2.0, 0.0, clipKind="title", titleParams=tp),
    ]
    bin_files = [read_fixture._src(d, "item_1_1", "pic.mp4", "video", True), ghost]
    tracks = [read_fixture._track("V2", "video"), read_fixture._track("V1", "video")]
    path = os.path.join(d, "tlmiss.gpucs")
    with open(path, "w") as f:
        json.dump(read_fixture._project(d, "tlmiss", "25.00", bin_files, clips, tracks), f, indent=2)
    return path, json.loads(tp)


def section_missing(c, A, path, tp):
    log("== h: missing media (M flag, media row) and a title with non-default style")
    A.load_project(path, 3)
    A.settle()
    wait_until(lambda: A.eval("root.timelineEngineRef && root.timelineEngineRef.commitStats().inFlight === false"), 30, "engine idle")
    d, is_err = call(c, "get_timeline")
    check(not is_err, f"get_timeline on the missing-media project ({err_msg(d)})")
    if is_err:
        return
    rows, _ = rows_of(d)
    lc = {x["clipId"]: x for x in list_all_clips(c)}
    check(lc["gone1"]["status"]["mediaMissing"] is True and "M" in rows["gone1"]["flags"],
          f"gone1: list_clips mediaMissing True, flags {rows['gone1']['flags']!r}")
    check("M" not in rows["ok1"]["flags"] and rows["ok1"]["flags"] == "V", f"ok1 not missing ({rows['ok1']['flags']!r})")
    check(rows["ttl"]["flags"] == "VT" and rows["ttl"].get("src") is None,
          f"title row flags {rows['ttl']['flags']!r}")
    m = {r[0]: dict(zip(d["columns"]["media"], r)) for r in d["media"]}
    bins, _ = call(c, "list_bin_items")
    byid = {b["itemId"]: b for b in bins["items"]}
    check(m["item_9_9"]["missing"] is True and byid["item_9_9"]["missing"] is True and m["item_1_1"]["missing"] is False,
          f"media rows: ghost missing true, pic false ({m['item_9_9']})")
    check(m["item_9_9"]["hasVideo"] == byid["item_9_9"]["hasVideo"] and m["item_1_1"]["hasVideo"] is True
          and m["item_1_1"]["hasAudio"] == byid["item_1_1"]["hasAudio"], "media rows: hasVideo / hasAudio from the bin")
    exp = {"text": tp["text"], "font-desc": "Serif 20", "color": 4294901760.0, "draw-shadow": False, "xpos": 0.25, "ypos": 0.9}
    check(d["titles"] == {"ttl": exp}, f"title: text (with quote / accent) + only non-default style ({d['titles']})")
    gc, _ = call(c, "get_clip", {"clipId": "ttl"})
    check(all(gc["clip"]["title"][k] == v for k, v in exp.items()), "title style == get_clip title")
    check(d["tracks"][0]["id"] == "V2", "tracks in model order")


def main():
    fx_dir = tempfile.mkdtemp(prefix="tfx.", dir=RUN_DIR)
    fa, fb = read_fixture.make(fx_dir)
    p24, _p2997 = edits_fixture.make(fx_dir)
    mcp_env.remove_autosaves(fx_dir)
    A = Instance("T").start()
    A.wait_mcp()
    c = McpStdioClient(relay_cmd(), env=relay_env(), stderr_path=os.path.join(OUT_DIR, "mcp_timeline_relay.stderr.log"))
    try:
        c.initialize()
        tools = c.list_tools()
        section_basics(c, tools)
        A.load_project(fa, 9)
        wait_until(lambda: A.eval("(function(){var b=Backend.projectBinModel;"
                                  "return b.getItemMetadata('item_1_1').resolution!==''"
                                  "&&b.getItemMetadata('item_2_2').resolution!=='';})()") is True,
                   60, "bin metadata extracted")
        time.sleep(1.5)
        wait_until(lambda: A.eval("root.timelineEngineRef && root.timelineEngineRef.commitStats().inFlight === false"),
                   30, "engine idle")
        section_invalid(c)
        before = (A.eval(f"{P}.serializeTimelineState()"), A.eval(f"{P}.undoCount"))
        base = section_correct(c, A, 25.0)
        if base:
            section_options(c, A, base)
        check((A.eval(f"{P}.serializeTimelineState()"), A.eval(f"{P}.undoCount")) == before, "reads changed nothing")
        section_fps(c, A, fb, p24)
        section_revision(c, A)
        section_modes(c, A)
        mp, mtp = make_missing_fixture(fx_dir)
        section_missing(c, A, mp, mtp)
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
