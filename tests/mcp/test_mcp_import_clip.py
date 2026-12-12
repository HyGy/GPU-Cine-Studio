#!/usr/bin/env python3
"""MCP tools import_media and add_clip.

Run: tests/mcp/run_mcp_test.sh test_mcp_import_clip.py

Silent, generated media only (ffmpeg lavfi, in this test's own run dir); the
runner provides the own display and PULSE_SINK=gcs_null. No approval steps:
import_media has no prompt (it is logged to operation_log.txt instead).

  1  schemas: 31 tools, import_media / add_clip typed, strict, described,
     expectedRevision, no `duplicates` parameter, mode enum ["insert_empty"],
     undoable:false stated in the import_media description
  2  import_media path validation: relative, ~, missing, unsupported,
     file twice in one call, already in the bin (path and file:// form),
     bad folderId; the WHOLE call fails and nothing is imported
  3  import_media results: files, metadata wait, undoable:false, no undo step
     and no revision change, operation_log.txt line (AI attributed), an
     already imported file is refused with the existing itemId
  4  folders: recursive tree, non-recursive, folderId target, files of a
     folder that are already in the bin refuse the whole call, a folder
     without media, the 200-item listing cap with the real total
  5  add_clip basics: linked V+A pair, ids, ONE undo entry "AI: Add clip",
     undo / redo, audio only, image default length, inPoint / duration
  6  time forms: start_s / start_tc / start_frame (+ snapping) give the
     same clip
  7  overlap: error `overlap` with clipIds / freeGap / nextFitStart, the
     audio half blocked -> overlap (never another track), atomic
  8  types / locks: video on an audio track, audio on a video track, locked
     main / audio track, unknown ids, no matching audio track, bad mode
  9  title bin item
 10  expectedRevision (conflict / current) for both tools
 11  pipelined calls answered FIFO; the second add_clip sees the first
"""
import json
import os
import shutil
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
import schema_check  # noqa: E402

FAILS = []
PASSES = [0]
P = "root.timelinePanelRef"
ENG = "root.timelineEngineRef"
CLIENT = "claude-code"
SCHEMAS = {}


def check(cond, what):
    if cond:
        PASSES[0] += 1
        log(f"  ok   {what}")
    else:
        FAILS.append(what)
        log(f"  FAIL {what}")
    return cond


def call(c, name, args=None, timeout=60.0):
    """-> (data, is_err); a successful result must match the tool's outputSchema."""
    data, is_err, raw = c.call_tool(name, args if args is not None else {}, timeout=timeout)
    if is_err is None:
        return raw, None
    if not is_err and name in SCHEMAS:
        probs = schema_check.validate(SCHEMAS[name], data)
        if probs:
            check(False, f"{name} result matches its outputSchema: {probs[:3]}")
    return data, is_err


def err_code(d):
    return (d or {}).get("error", {}).get("code")


def err_det(d):
    return (d or {}).get("error", {}).get("details", {}) or {}


def near(a, b, eps=1e-6):
    return a is not None and b is not None and abs(a - b) <= eps


def state(E):
    return json.loads(E.eval(f"{P}.serializeTimelineState()"))


def clips_of(E):
    return {c["clipId"]: c for c in state(E)["clips"]}


def undo_count(E):
    return E.eval(f"{P}.undoCount")


def engine_idle(E):
    wait_until(lambda: E.eval(f"{ENG} && {ENG}.commitStats().inFlight === false && !{ENG}.isSeeking()"), 30,
               "engine idle")


def undo1(c, E):
    """One undo step, with the engine rebuilds around it settled."""
    engine_idle(E)
    call(c, "undo", {})
    engine_idle(E)


def bin_total(c):
    d, e = call(c, "list_bin_items", {"limit": 1})
    return d["total"]


def shape(E):
    return sorted((c["trackId"], round(c["startTime"], 6), round(c["durationSeconds"], 6),
                   round(c.get("sourceOffset", 0), 6)) for c in state(E)["clips"])


def ff(*args):
    subprocess.run(["ffmpeg", "-v", "error", "-y", *args], check=True)


def make_media(d):
    """Silent media: av.mp4 (video + silent audio, 4 s), au.wav (3 s), still.png, a text file,
    a folder tree and a folder of 205 tiny wavs."""
    os.makedirs(d, exist_ok=True)
    ff("-f", "lavfi", "-i", "testsrc=size=320x180:rate=25:duration=4", "-f", "lavfi", "-i", "anullsrc=r=48000:cl=stereo",
       "-t", "4", "-c:v", "libx264", "-pix_fmt", "yuv420p", "-c:a", "aac", "-shortest", os.path.join(d, "av.mp4"))
    ff("-f", "lavfi", "-i", "anullsrc=r=48000:cl=stereo", "-t", "3", "-c:a", "pcm_s16le", os.path.join(d, "au.wav"))
    ff("-f", "lavfi", "-i", "testsrc=size=320x180", "-frames:v", "1", os.path.join(d, "still.png"))
    ff("-f", "lavfi", "-i", "smptebars=size=320x180:rate=25:duration=1", "-c:v", "libx264", "-pix_fmt", "yuv420p",
       os.path.join(d, "extra.mp4"))
    with open(os.path.join(d, "notes.txt"), "w") as f:
        f.write("not media\n")
    lib = os.path.join(d, "lib")
    for sub in ("sub/deep", "skip"):
        os.makedirs(os.path.join(lib, sub), exist_ok=True)
    shutil.copy(os.path.join(d, "extra.mp4"), os.path.join(lib, "top.mp4"))
    shutil.copy(os.path.join(d, "extra.mp4"), os.path.join(lib, "sub", "nested.mp4"))
    shutil.copy(os.path.join(d, "au.wav"), os.path.join(lib, "sub", "deep", "deeper.wav"))
    with open(os.path.join(lib, "skip", "readme.txt"), "w") as f:
        f.write("x\n")
    lib2 = os.path.join(d, "lib2")
    os.makedirs(os.path.join(lib2, "inner"), exist_ok=True)
    ff("-f", "lavfi", "-i", "anullsrc=r=8000:cl=mono", "-t", "0.2", "-c:a", "pcm_s16le", os.path.join(lib2, "t.wav"))
    shutil.copy(os.path.join(lib2, "t.wav"), os.path.join(lib2, "inner", "i.wav"))
    lib3 = os.path.join(d, "lib3")
    os.makedirs(os.path.join(lib3, "inner"), exist_ok=True)
    ff("-f", "lavfi", "-i", "anullsrc=r=8000:cl=mono", "-t", "0.3", "-c:a", "pcm_s16le", os.path.join(lib3, "top3.wav"))
    ff("-f", "lavfi", "-i", "anullsrc=r=8000:cl=mono", "-t", "0.4", "-c:a", "pcm_s16le", os.path.join(lib3, "inner", "i3.wav"))
    os.makedirs(os.path.join(d, "textonly"), exist_ok=True)
    shutil.copy(os.path.join(d, "notes.txt"), os.path.join(d, "textonly", "a.txt"))
    big = os.path.join(d, "big")
    os.makedirs(big, exist_ok=True)
    for i in range(205):
        shutil.copy(os.path.join(lib2, "t.wav"), os.path.join(big, f"t{i:03d}.wav"))


def item_by_path(c, path):
    d, e = call(c, "list_bin_items", {"limit": 500})
    for it in d["items"]:
        if it.get("path") == path:
            return it
    return None


# ---------------------------------------------------------------- 1
def section_schemas(tools):
    log("== 1: schemas")
    names = {t["name"] for t in tools}
    check(len(tools) == 31 and {"add_clip", "import_media"} <= names, f"31 tools incl. add_clip, import_media ({len(tools)})")
    probs = []
    for t in tools:
        SCHEMAS[t["name"]] = t.get("outputSchema", {})
    for n in ("add_clip", "import_media"):
        t = next(x for x in tools if x["name"] == n)
        probs += schema_check.check_tool(t, strict=True)
        props = t["inputSchema"].get("properties", {})
        if t["annotations"]["readOnlyHint"]:
            probs.append(f"{n}: read-only")
        if props.get("expectedRevision", {}).get("type") != "integer":
            probs.append(f"{n}: no expectedRevision")
        for k, v in props.items():
            if "type" not in v or not v.get("description"):
                probs.append(f"{n}.{k}: untyped or undescribed")
    check(not probs, f"add_clip / import_media strict, typed, described ({probs[:4]})")
    ac = next(t for t in tools if t["name"] == "add_clip")
    ap = ac["inputSchema"]["properties"]
    check(ap["mode"]["enum"] == ["insert_empty"] and ap["binItemId"]["type"] == "string"
          and {"start_s", "start_tc", "start_frame", "inPoint_s", "duration_s", "audioTrackId"} <= set(ap)
          and ac["inputSchema"]["required"] == ["binItemId", "trackId"],
          "add_clip: mode enum insert_empty, time forms, audioTrackId, required binItemId + trackId")
    check("overlap" in ac["description"] and "EMPTY" in ac["description"], "add_clip description states empty-space-only / overlap")
    im = next(t for t in tools if t["name"] == "import_media")
    ip = im["inputSchema"]["properties"]
    check("duplicates" not in ip and ip["paths"]["type"] == "array" and ip["recursive"]["type"] == "boolean"
          and "folderId" in ip and "waitForMetadata_s" in ip, "import_media: paths/folderId/recursive/waitForMetadata_s, no `duplicates`")
    check("undoable:false" in im["description"].replace(" ", "") or "NOT undoable" in im["description"],
          "import_media description says bin imports are not undoable")


# ---------------------------------------------------------------- 2
def section_validation(c, E, media, fx_dir):
    log("== 2: import_media validation")
    total0, u0, rev0 = bin_total(c), undo_count(E), call(c, "get_status")[0]["revision"]
    good = os.path.join(media, "av.mp4")

    def bad(paths, problem, **extra):
        d, e = call(c, "import_media", dict({"paths": paths}, **extra))
        got = [p.get("problem") for p in err_det(d).get("paths", [])]
        return check(e and err_code(d) == "invalid_argument" and problem in got, f"{paths[-1:]} -> {problem} ({err_code(d)}, {got})"), d

    bad(["relative/av.mp4"], "not_absolute")
    bad(["~/av.mp4"], "not_absolute")
    bad([os.path.join(media, "nope.mp4")], "not_found")
    bad([os.path.join(media, "notes.txt")], "unsupported_type")
    bad([good, good], "duplicate_in_call")
    bad([os.path.join(media, "textonly")], "no_supported_media")
    ok_, d = bad([good, os.path.join(fx_dir, "pic.mp4")], "already_in_bin")
    pr = [p for p in err_det(d).get("paths", []) if p.get("problem") == "already_in_bin"]
    check(pr and pr[0].get("itemId") == "item_1_1", f"already_in_bin carries the existing itemId ({pr[:1]})")
    bad(["file://" + os.path.join(fx_dir, "pic.mp4")], "already_in_bin")
    # several problems at once are all listed
    d, e = call(c, "import_media", {"paths": ["rel.mp4", os.path.join(media, "notes.txt"), good]})
    check(e and len(err_det(d).get("paths", [])) == 2, "every problem listed, the good path is not")
    d, e = call(c, "import_media", {"paths": [good], "folderId": "nope_1"})
    check(e and err_code(d) == "not_found", "unknown folderId -> not_found")
    d, e = call(c, "import_media", {"paths": [good], "folderId": "item_1_1"})
    check(e and err_code(d) == "invalid_argument", "folderId of a file item -> invalid_argument")
    d, e = call(c, "import_media", {"paths": []})
    check(e and err_code(d) == "invalid_argument", "empty paths -> invalid_argument")
    d, e = call(c, "import_media", {"paths": [good], "duplicates": "add"})
    check(e and err_code(d) == "invalid_argument", "the removed `duplicates` argument is refused")
    check(bin_total(c) == total0 and undo_count(E) == u0
          and call(c, "get_status")[0]["revision"] == rev0, "nothing imported by any failed call")


# ---------------------------------------------------------------- 3
def section_import(c, E, media, log_path):
    log("== 3: import_media results")
    E.exec("Backend.debugLoggingEnabled = true; return true;")
    total0, u0, rev0 = bin_total(c), undo_count(E), call(c, "get_status")[0]["revision"]
    paths = [os.path.join(media, n) for n in ("av.mp4", "au.wav", "still.png")]
    d, e = call(c, "import_media", {"paths": paths, "waitForMetadata_s": 30})
    check(not e and d["ok"] and d["undoable"] is False and d["imported"]["files"] == 3 and d["imported"]["folders"] == 0
          and d["imported"]["total"] == 3 and len(d["items"]) == 3, f"3 files imported ({d.get('imported')})")
    ids = {it["path"]: it for it in d["items"]}
    check(all(p in ids for p in paths) and [r["path"] for r in d["roots"]] == paths, "items and roots list the paths")
    check(d["metadataPending"] == 0 and all(it["metadataReady"] for it in d["items"]), "metadata arrived within the wait")
    av = ids[paths[0]]
    check(av["mediaType"] == "video" and av["hasVideo"] and av["hasAudio"] and near(av["duration_s"], 4.0, 0.2),
          f"av.mp4: video with audio, ~4 s ({av.get('duration_s')})")
    check(ids[paths[1]]["mediaType"] == "audio" and not ids[paths[1]]["hasVideo"], "au.wav is audio only")
    check(ids[paths[2]]["mediaType"] == "image", "still.png is an image")
    check(bin_total(c) == total0 + 3, "list_bin_items shows them")
    check(undo_count(E) == u0 and call(c, "get_status")[0]["revision"] == rev0, "no undo step, revision unchanged")
    check(call(c, "get_bin_item", {"itemId": av["itemId"]})[0]["item"]["path"] == paths[0], "get_bin_item finds the new item")
    # operation log: AI attributed, lists the paths / items
    wait_until(lambda: os.path.exists(log_path), 5, "operation_log.txt")
    lines = [l for l in open(log_path, errors="replace").read().splitlines() if "mcp_import_media" in l]
    check(lines and "source=ai" in lines[-1] and f"client={CLIENT}" in lines[-1] and paths[0] in lines[-1]
          and av["itemId"] in lines[-1], f"operation_log.txt line: {lines[-1][:160] if lines else None}")
    # the same file again -> refused with the existing item
    d, e = call(c, "import_media", {"paths": [paths[0]]})
    pr = err_det(d).get("paths", [])
    check(e and err_code(d) == "invalid_argument" and pr and pr[0]["problem"] == "already_in_bin"
          and pr[0]["itemId"] == av["itemId"] and bin_total(c) == total0 + 3, "re-import refused (already_in_bin + itemId)")
    # file:// form
    d, e = call(c, "import_media", {"paths": ["file://" + os.path.join(media, "extra.mp4")], "waitForMetadata_s": 0})
    check(not e and d["imported"]["files"] == 1 and d["items"][0]["path"] == os.path.join(media, "extra.mp4"),
          "file:// URL accepted, local path reported")
    return {"av": av["itemId"], "au": ids[paths[1]]["itemId"], "still": ids[paths[2]]["itemId"],
            "extra": d["items"][0]["itemId"]}


# ---------------------------------------------------------------- 4
def section_folders(c, E, media, ids):
    log("== 4: folders")
    lib = os.path.join(media, "lib")
    total0 = bin_total(c)
    d, e = call(c, "import_media", {"paths": [lib], "waitForMetadata_s": 30})
    check(not e and d["imported"]["folders"] == 3 and d["imported"]["files"] == 3 and d["imported"]["total"] == 6,
          f"recursive: 3 folders (lib, sub, deep; `skip` pruned) + 3 files ({d.get('imported')})")
    root = d["roots"][0]
    check(root["kind"] == "folder" and len(d["roots"]) == 1, "one root: the folder")
    by_name = {it["name"]: it for it in d["items"]}
    check(by_name["lib"]["parentId"] is None and by_name["sub"]["parentId"] == by_name["lib"]["itemId"]
          and by_name["deeper.wav"]["parentId"] == by_name["deep"]["itemId"] and "skip" not in by_name,
          "tree structure mirrored, empty branch skipped")
    check(bin_total(c) == total0 + 6, "bin total +6")
    lib_id = root["itemId"]
    # folderId target
    d, e = call(c, "import_media", {"paths": [os.path.join(media, "lib2", "t.wav")],
                                    "folderId": lib_id, "waitForMetadata_s": 0})
    check(not e and d["items"][0]["parentId"] == lib_id, f"folderId: the file lands in the folder ({d.get('items', [{}])[0].get('parentId')})")
    # files of a folder that are already in the bin refuse the whole call
    total1 = bin_total(c)
    d, e = call(c, "import_media", {"paths": [os.path.join(lib, "sub")]})
    pr = err_det(d).get("paths", [])
    check(e and err_code(d) == "invalid_argument" and len(pr) == 2 and all(p["problem"] == "already_in_bin" and p.get("itemId") for p in pr)
          and all(p.get("inFolder") == os.path.join(lib, "sub") for p in pr) and bin_total(c) == total1,
          f"folder with files already in the bin: all listed, nothing imported ({[p.get('path') for p in pr]})")
    # non-recursive
    lib2 = os.path.join(media, "lib2")
    d, e = call(c, "import_media", {"paths": [lib2], "recursive": False, "waitForMetadata_s": 0, "folderId": lib_id})
    check(e and err_code(d) == "invalid_argument",
          "lib2/t.wav was imported above: even the non-recursive folder import refuses (already_in_bin)")
    big = os.path.join(media, "big")
    d, e = call(c, "import_media", {"paths": [big], "recursive": False, "waitForMetadata_s": 0})
    check(not e and d["imported"]["files"] == 205 and d["imported"]["folders"] == 1 and d["imported"]["total"] == 206
          and d["itemsListed"] == 200 and len(d["items"]) == 200 and d["truncated"] is True,
          f"205 files: 200 listed, real total 206, truncated ({d.get('imported')}, listed {d.get('itemsListed')})")
    # recursive=false on a tree: only the top level, no subfolder
    d, e = call(c, "import_media", {"paths": [os.path.join(media, "lib3")], "recursive": False, "waitForMetadata_s": 0})
    names = sorted(it["name"] for it in d.get("items", []))
    check(not e and names == ["lib3", "top3.wav"] and d["imported"]["files"] == 1, f"recursive false: top level only ({names})")


# ---------------------------------------------------------------- 5
def section_add_basic(c, E, ids):
    log("== 5: add_clip basics")
    engine_idle(E)
    d, e = call(c, "add_track", {"type": "av"})
    v2, a3 = d["trackIds"]
    check(v2 == "V2" and a3 == "A3", f"tracks added ({d.get('trackIds')})")
    u0 = undo_count(E)
    cl0 = set(clips_of(E))
    d, e = call(c, "add_clip", {"binItemId": ids["av"], "trackId": "V2", "start_s": 12.0})
    check(not e and d["ok"] and d["applied"] and d["videoClipId"] and d["audioClipId"] and d["audioTrackId"] == "A2",
          f"V+A pair placed, audio on the matching A2 ({d if e else (d['videoClipId'], d['audioClipId'], d['audioTrackId'])})")
    if e:
        return {}
    cm = clips_of(E)
    v, a = cm[d["videoClipId"]], cm[d["audioClipId"]]
    check(set(d["created"]["clips"]) == {v["clipId"], a["clipId"]} and set(cm) - cl0 == set(d["created"]["clips"]),
          "created.clips lists exactly the two clips")
    check(v["trackId"] == "V2" and a["trackId"] == "A2" and near(v["startTime"], 12.0) and near(a["startTime"], 12.0)
          and near(v["durationSeconds"], a["durationSeconds"]) and near(v["durationSeconds"], 4.0, 0.2)
          and v["linkedClipId"] == a["clipId"] and a["linkedClipId"] == v["clipId"] and v["isLinked"] and a["isLinked"]
          and v["linkGroupId"] == a["linkGroupId"] != "" and v["sourceItemId"] == ids["av"],
          f"linked pair, same start / length ({v['durationSeconds']})")
    check(d["start_frame"] == 288 and d["start_tc"] == "00:00:12:00" and d["fps"] == 24, "start echoed in s / tc / frame")
    check(undo_count(E) == u0 + 1 and d["undoLabel"] == "AI: Add clip", f"ONE undo step ({d.get('undoLabel')})")
    hist, _ = call(c, "get_undo_history", {"limit": 3})
    check(hist["undo"][-1]["source"] == "ai" and hist["undo"][-1]["clientName"] == CLIENT, "attributed to the client")
    undo1(c, E)
    check(set(clips_of(E)) == cl0 and undo_count(E) == u0, "undo removes both clips together")
    engine_idle(E)
    call(c, "redo", {})
    engine_idle(E)
    check(set(d["created"]["clips"]) <= set(clips_of(E)), "redo brings both back")
    undo1(c, E)
    # audio-only media on an audio track
    d, e = call(c, "add_clip", {"binItemId": ids["au"], "trackId": "A1", "start_s": 120})
    check(not e and d["audioClipId"] and d["videoClipId"] == "" and clips_of(E)[d["audioClipId"]]["trackId"] == "A1"
          and near(clips_of(E)[d["audioClipId"]]["durationSeconds"], 3.0, 0.2), "audio file on A1: one audio clip, ~3 s")
    undo1(c, E)
    # image: default 5 s, video only
    d, e = call(c, "add_clip", {"binItemId": ids["still"], "trackId": "V2", "start_s": 30})
    check(not e and d["audioClipId"] == "" and near(clips_of(E)[d["videoClipId"]]["durationSeconds"], 5.0)
          and d["duration_frame"] == 120, "image: 5 s default, no audio clip")
    undo1(c, E)
    # inPoint + duration
    d, e = call(c, "add_clip", {"binItemId": ids["av"], "trackId": "V2", "start_s": 40, "inPoint_s": 1.0, "duration_s": 2.0})
    cm = clips_of(E)
    check(not e and near(cm[d["videoClipId"]]["sourceOffset"], 1.0) and near(cm[d["videoClipId"]]["durationSeconds"], 2.0)
          and near(cm[d["audioClipId"]]["sourceOffset"], 1.0), "inPoint 1 s / duration 2 s on both halves")
    undo1(c, E)
    d, e = call(c, "add_clip", {"binItemId": ids["av"], "trackId": "V2", "start_s": 40, "inPoint_s": 3.0, "duration_s": 5.0})
    check(e and err_code(d) == "invalid_argument", "inPoint + duration beyond the media -> invalid_argument")
    d, e = call(c, "add_clip", {"binItemId": ids["still"], "trackId": "V2", "start_s": 40, "inPoint_s": 1.0})
    check(e and err_code(d) == "invalid_argument", "inPoint on an image -> invalid_argument")
    d, e = call(c, "add_clip", {"binItemId": ids["av"], "trackId": "V2"})
    check(e and err_code(d) == "invalid_argument" and "start" in d["error"]["message"], "start is required")
    engine_idle(E)
    return {"v2": v2, "a3": a3}


# ---------------------------------------------------------------- 6
def section_times(c, E, ids):
    log("== 6: time forms")
    u0 = undo_count(E)
    shapes = []
    for args in ({"start_s": 20.0}, {"start_tc": "00:00:20:00"}, {"start_frame": 480}, {"start_s": 20.01}):
        d, e = call(c, "add_clip", dict({"binItemId": ids["av"], "trackId": "V2"}, **args))
        ok = not e and d["start_frame"] == 480 and d["start_tc"] == "00:00:20:00"
        check(ok, f"{args} -> frame 480 ({d if e else d['start_frame']})")
        if args.get("start_s") == 20.01:
            check(near(d.get("snappedFrom", {}).get("start_s"), 20.01), "snapping echoed (snappedFrom.start_s)")
        shapes.append(shape(E))
        undo1(c, E)
    check(shapes[0] == shapes[1] == shapes[2] == shapes[3], "all forms give the same clips")
    d, e = call(c, "add_clip", {"binItemId": ids["av"], "trackId": "V2", "start_s": 5, "start_tc": "00:00:05:00"})
    check(e and err_code(d) == "invalid_argument" and "only one" in d["error"]["message"], "two start forms refused")
    d, e = call(c, "add_clip", {"binItemId": ids["av"], "trackId": "V2", "start_tc": "00:00:05:30"})
    check(e and err_code(d) == "invalid_argument" and "24" in d["error"]["message"], "FF out of range at 24 fps refused")
    d, e = call(c, "add_clip", {"binItemId": ids["av"], "trackId": "V2", "start_s": 5, "duration_s": 0})
    check(e and err_code(d) == "invalid_argument", "zero duration refused")
    check(undo_count(E) == u0, "no step left behind")


# ---------------------------------------------------------------- 7
def section_overlap(c, E, ids):
    log("== 7: overlap")
    u0, st0 = undo_count(E), E.eval(f"{P}.serializeTimelineState()")
    d, e = call(c, "add_clip", {"binItemId": ids["extra"], "trackId": "V1", "start_s": 5.0})
    det = err_det(d)
    check(e and err_code(d) == "overlap" and det.get("clipIds") == ["v1"],
          f"V1 occupied at 5 s: overlap with v1 ({err_code(d)}, {det.get('clipIds')})")
    gap = det.get("freeGap", {})
    check(near(gap.get("start_s"), 10.0) and gap.get("end_s") is None and det.get("nextFitStart", {}).get("start_s") == 10.0
          and det["nextFitStart"]["start_frame"] == 240, f"freeGap starts at 10 s, open ended; nextFitStart 10 s ({gap})")
    d, e = call(c, "add_clip", {"binItemId": ids["av"], "trackId": "V2", "start_s": 5.0})
    det = err_det(d)
    check(e and err_code(d) == "overlap" and det.get("clipIds") == ["s1"] and "A2" in det.get("tracks", [])
          and det["conflicts"][0]["trackId"] == "A2",
          f"video part free but the matching A2 occupied -> overlap on A2, never another track ({det.get('clipIds')})")
    check(near(det["nextFitStart"]["start_s"], 10.0), f"nextFitStart accounts for both tracks ({det['nextFitStart']})")
    check(undo_count(E) == u0 and E.eval(f"{P}.serializeTimelineState()") == st0, "atomic: nothing placed, no undo step")
    # an explicit free audio track resolves it
    d, e = call(c, "add_clip", {"binItemId": ids["av"], "trackId": "V2", "start_s": 5.0, "audioTrackId": "A3"})
    check(not e and d["audioTrackId"] == "A3" and clips_of(E)[d["audioClipId"]]["trackId"] == "A3", "audioTrackId A3 accepted")
    engine_idle(E)
    # now the same range again is occupied on V2 and A3
    d, e = call(c, "add_clip", {"binItemId": ids["av"], "trackId": "V2", "start_s": 6.0, "audioTrackId": "A3"})
    check(e and err_code(d) == "overlap" and len(err_det(d).get("clipIds", [])) == 2, "second clip into the same range: overlap on both tracks")
    # touching ends are fine (10 s on V1 right after v2)
    d, e = call(c, "add_clip", {"binItemId": ids["extra"], "trackId": "V1", "start_s": 10.0})
    check(not e, "starting exactly where a clip ends is allowed")
    undo1(c, E)
    undo1(c, E)
    check(undo_count(E) == u0, "undone")


# ---------------------------------------------------------------- 8
def section_types(c, E, ids):
    log("== 8: types, locks, ids")
    st0 = E.eval(f"{P}.serializeTimelineState()")

    def refuse(args, code, what):
        d, e = call(c, "add_clip", dict({"start_s": 50}, **args))
        check(e and err_code(d) == code, f"{what} -> {code} ({err_code(d)}: {(d or {}).get('error', {}).get('message', '')[:90]})")

    refuse({"binItemId": ids["av"], "trackId": "A1"}, "invalid_argument", "video media on an audio track")
    refuse({"binItemId": ids["au"], "trackId": "V2"}, "invalid_argument", "audio-only media on a video track")
    refuse({"binItemId": ids["av"], "trackId": "V9"}, "not_found", "unknown track")
    refuse({"binItemId": "item_nope", "trackId": "V2"}, "not_found", "unknown bin item")
    refuse({"binItemId": ids["av"], "trackId": "V2", "audioTrackId": "A9"}, "not_found", "unknown audioTrackId")
    refuse({"binItemId": ids["av"], "trackId": "V2", "audioTrackId": "V1"}, "invalid_argument", "audioTrackId that is a video track")
    refuse({"binItemId": ids["av"], "trackId": "V2", "mode": "ripple"}, "invalid_argument", "mode outside the enum")
    # a bin folder
    d, _ = call(c, "list_bin_items", {})
    folder = next(it for it in d["items"] if it["kind"] == "folder")
    refuse({"binItemId": folder["itemId"], "trackId": "V2"}, "invalid_argument", "a bin folder")
    # no matching audio track: V4 has no A4
    call(c, "add_track", {"type": "video"})
    call(c, "add_track", {"type": "video"})
    tr = [t["trackId"] for t in call(c, "list_tracks", {})[0]["tracks"]]
    check("V4" in tr and "A4" not in tr, f"V4 exists, A4 does not ({tr})")
    n0 = undo_count(E)
    d, e = call(c, "add_clip", {"binItemId": ids["av"], "trackId": "V4", "start_s": 0})
    check(e and err_code(d) == "invalid_argument" and "A4" in d["error"]["message"] and undo_count(E) == n0,
          "no matching audio track: refused, never silently another track")
    d, e = call(c, "add_clip", {"binItemId": ids["extra"], "trackId": "V4", "start_s": 0})
    check(not e and d["audioClipId"] == "", "video media without audio needs no audio track")
    undo1(c, E)
    # locked tracks
    def lock(tid, on):
        E.exec(f"var m = {P}.tracksModel; for (var i = 0; i < m.count; i++) if (m.get(i).trackId === '{tid}') "
               f"m.setProperty(i, 'locked', {'true' if on else 'false'}); return true;")
    lock("V2", True)
    d, e = call(c, "add_clip", {"binItemId": ids["av"], "trackId": "V2", "start_s": 60})
    check(e and err_code(d) == "track_locked" and err_det(d).get("trackId") == "V2", "locked video track -> track_locked")
    lock("V2", False)
    lock("A3", True)
    d, e = call(c, "add_clip", {"binItemId": ids["av"], "trackId": "V2", "start_s": 60, "audioTrackId": "A3"})
    check(e and err_code(d) == "track_locked" and err_det(d).get("trackId") == "A3", "locked audio track -> track_locked")
    lock("A3", False)
    engine_idle(E)
    # the two tracks added above stay (V3, V4); only clips matter here
    check(sorted(c_["clipId"] for c_ in json.loads(st0)["clips"]) == sorted(clips_of(E)), "no clip left behind by refused calls")


# ---------------------------------------------------------------- 9
def section_title(c, E):
    log("== 9: title bin item")
    tid = E.eval("(function(){return Backend.projectBinModel.addTitleItem('MCP title', Backend.defaultTitleParams('MCP title'));})()")
    check(bool(tid), f"title bin item {tid}")
    d, e = call(c, "add_clip", {"binItemId": tid, "trackId": "A1", "start_s": 70})
    check(e and err_code(d) == "invalid_argument", "title on an audio track -> invalid_argument")
    d, e = call(c, "add_clip", {"binItemId": tid, "trackId": "V3", "start_s": 70})
    check(not e and d["audioClipId"] == "" and d["videoClipId"], "title placed on V3, no audio clip")
    cl = clips_of(E)[d["videoClipId"]]
    check(cl["clipKind"] == "title" and near(cl["durationSeconds"], 5.0) and cl["sourceItemId"] == tid
          and json.loads(cl["titleParams"]).get("text") == "MCP title", "title clip: 5 s, stamped params, bin item recorded")
    check(not cl["isLinked"], "no link group for a title")
    d2, e2 = call(c, "add_clip", {"binItemId": tid, "trackId": "V3", "start_s": 72, "duration_s": 1})
    check(e2 and err_code(d2) == "overlap", "title into an occupied range -> overlap")
    undo1(c, E)


# ---------------------------------------------------------------- 10
def section_revision(c, E, ids, media):
    log("== 10: expectedRevision")
    rev = call(c, "get_status")[0]["revision"]
    st0 = E.eval(f"{P}.serializeTimelineState()")
    d, e = call(c, "add_clip", {"binItemId": ids["av"], "trackId": "V2", "start_s": 80, "expectedRevision": rev - 1})
    check(e and err_code(d) == "conflict" and E.eval(f"{P}.serializeTimelineState()") == st0, "add_clip: stale revision -> conflict, nothing placed")
    total0 = bin_total(c)
    d, e = call(c, "import_media", {"paths": [os.path.join(media, "lib3", "inner", "i3.wav")], "expectedRevision": rev - 1})
    check(e and err_code(d) == "conflict" and bin_total(c) == total0, "import_media: stale revision -> conflict, nothing imported")
    d, e = call(c, "add_clip", {"binItemId": ids["av"], "trackId": "V2", "start_s": 80, "expectedRevision": rev})
    check(not e and d["revision"] > rev, "current revision accepted")
    undo1(c, E)


# ---------------------------------------------------------------- 11
def section_pipelined(c, E, ids):
    log("== 11: pipelined calls")
    engine_idle(E)
    u0 = undo_count(E)
    order0 = len(c.response_order)
    msgs = [("add_clip", {"binItemId": ids["extra"], "trackId": "V2", "start_s": 90}),
            ("add_clip", {"binItemId": ids["extra"], "trackId": "V2", "start_s": 90.5}),
            ("add_clip", {"binItemId": ids["extra"], "trackId": "V2", "start_s": 95})]
    rids = ["pc1", "pc2", "pc3"]
    for rid, (n, a) in zip(rids, msgs):
        c._send({"jsonrpc": "2.0", "id": rid, "method": "tools/call", "params": {"name": n, "arguments": a}})
    res = [c.wait_response(r, 60)["result"] for r in rids]
    got = [x for x in c.response_order[order0:] if x in rids]
    body = [json.loads(r["content"][0]["text"]) for r in res]
    check(got == rids, f"answered in FIFO order {got}")
    check(not res[0].get("isError") and res[1].get("isError") and body[1]["error"]["code"] == "overlap"
          and not res[2].get("isError"), "the second call saw the first one's clip (overlap), the third fit")
    check(undo_count(E) == u0 + 2, "two undo steps (the refused call left none)")
    undo1(c, E)
    undo1(c, E)


def main():
    work = tempfile.mkdtemp(prefix="icx.", dir=RUN_DIR)
    fx_dir = os.path.join(work, "project")
    media = os.path.join(work, "media")
    p24, _p2997 = edits_fixture.make(fx_dir)
    make_media(media)
    mcp_env.remove_autosaves(fx_dir)
    log_path = os.path.join(os.environ["XDG_CONFIG_HOME"], "gpu-cine-studio", "operation_log.txt")
    E = Instance("IC").start().wait_mcp()
    c = McpStdioClient(relay_cmd("--pid", str(E.pid)), env=relay_env(),
                       stderr_path=os.path.join(OUT_DIR, "mcp_import_clip_relay.stderr.log"))
    try:
        c.initialize(name=CLIENT)
        tools = c.list_tools()
        section_schemas(tools)
        E.load_project(p24, 4)
        time.sleep(1.0)
        engine_idle(E)
        section_validation(c, E, media, fx_dir)
        ids = section_import(c, E, media, log_path)
        section_folders(c, E, media, ids)
        section_add_basic(c, E, ids)
        section_times(c, E, ids)
        section_overlap(c, E, ids)
        section_types(c, E, ids)
        section_title(c, E)
        section_revision(c, E, ids, media)
        section_pipelined(c, E, ids)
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
