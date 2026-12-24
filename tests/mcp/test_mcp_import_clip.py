#!/usr/bin/env python3
"""MCP tools import_media, add_clip, add_clips and remove_bin_items.

Run: tests/mcp/run_mcp_test.sh test_mcp_import_clip.py

Silent, generated media only (ffmpeg lavfi, in this test's own run dir); the
runner provides the own display and PULSE_SINK=gcs_null. No approval steps:
import_media has no prompt (it is logged to operation_log.txt instead).

  1  schemas: 34 tools, import_media / add_clip / add_clips / remove_bin_items typed,
     strict, described, expectedRevision, no `duplicates` parameter, mode enum
     ["insert_empty"], undoable:false stated in the import_media description,
     the default scaling documented in add_clip
  2  import_media path validation: relative, ~, missing, unsupported,
     file twice in one call, already in the bin (path and file:// form),
     bad folderId; the WHOLE call fails and nothing is imported
  3  import_media results: files, metadata wait, undoable:false, no undo step
     and no revision change, operation_log.txt line (AI attributed), an
     already imported file is refused with the existing itemId
  4  folders: recursive tree, non-recursive, folderId target, files of a
     folder that are already in the bin refuse the whole call, a folder
     without media, the 200-item listing cap (listItems:true) with the real total,
     the summary form of big imports (roots + folders, no items), listItems / limit,
     the shared bin item fields (width / height / fps / codec ...), 6-decimal seconds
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
 12  add_clips: after_previous chains (+ gap), ONE undo step, undo / redo, ids, times
 13  add_clips atomic failures: overlap with an existing clip / between items (itemIndex),
     bad items, locked track, out_of_range duration; state, revision and undo unchanged
 14  effects at placement: effects / copyEffectsFromClipId (fresh ids, same undo step,
     video/audio routing, skipped with a warning), default fit transform + no duplicate
     transform, effects in add_clips; both args -> invalid_argument
 15  null for no audio part; audioTrackId ignored warnings; duration beyond the media
     (invalid_argument, details.reason out_of_range + maxDuration_*); 6-decimal seconds
 15b video / audio flags (video:false = audio only, audio:false = video only, both false and a
     flag for a missing stream refused, overlap / atomicity), videoClipId null without a video part
 16  8 pipelined add_clip calls in parallel: answered in order, none conflicts
 17  remove_bin_items: in_use refusal (clipIds / itemIds, nothing removed), unknown id,
     success (files on disk untouched, not undoable, logged), duplicate import of a file
     inside an imported folder
 18  a 30 fps project: frame snapping, snappedFrom, timecodes, add_clips chain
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
    lib5 = os.path.join(d, "lib5")
    os.makedirs(lib5, exist_ok=True)
    for n in ("a5.wav", "b5.wav"):
        ff("-f", "lavfi", "-i", "anullsrc=r=8000:cl=mono", "-t", "0.2", "-c:a", "pcm_s16le", os.path.join(lib5, n))
    for nm in ("big2", "big3"):
        os.makedirs(os.path.join(d, nm), exist_ok=True)
        for i in range(30):
            shutil.copy(os.path.join(lib2, "t.wav"), os.path.join(d, nm, f"{nm}_{i:02d}.wav"))
    # 320x240 (4:3) silent video: the project's "fill" fitting gives it a transform (the canvas is 16:9)
    ff("-f", "lavfi", "-i", "testsrc=size=320x240:rate=25:duration=2", "-c:v", "libx264", "-pix_fmt", "yuv420p",
       os.path.join(d, "sq.mp4"))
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
    check(len(tools) == mcp_env.TOOL_COUNT and {"add_clip", "add_clips", "import_media", "remove_bin_items"} <= names,
          f"every tool, incl. add_clip, add_clips, import_media, remove_bin_items ({len(tools)})")
    probs = []
    for t in tools:
        SCHEMAS[t["name"]] = t.get("outputSchema", {})
    for n in ("add_clip", "add_clips", "import_media", "remove_bin_items"):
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
    check(not probs, f"add_clip / add_clips / import_media / remove_bin_items strict, typed, described ({probs[:4]})")
    ac = next(t for t in tools if t["name"] == "add_clip")
    ap = ac["inputSchema"]["properties"]
    check(ap["mode"]["enum"] == ["insert_empty"] and ap["binItemId"]["type"] == ap["timelineId"]["type"] == "string"
          and {"start_s", "start_tc", "start_frame", "inPoint_s", "duration_s", "audioTrackId"} <= set(ap)
          and ac["inputSchema"]["required"] == ["trackId"],
          "add_clip: mode enum insert_empty, time forms, audioTrackId, binItemId or timelineId, required trackId")
    check("overlap" in ac["description"] and "EMPTY" in ac["description"], "add_clip description states empty-space-only / overlap")
    check({"effects", "copyEffectsFromClipId"} <= set(ap) and ap["effects"]["type"] == "array"
          and ap["copyEffectsFromClipId"]["type"] == "string", "add_clip: effects + copyEffectsFromClipId")
    check("DEFAULT SCALING" in ac["description"] and "isDefaultFit" in ac["description"] and "fill" in ac["description"]
          and "stretch" in ac["description"] and "transform" in ac["description"],
          "add_clip description documents the default scaling (clip fitting transform)")
    check(ac["outputSchema"]["properties"]["audioClipId"]["type"] == ["string", "null"]
          and ac["outputSchema"]["properties"]["audioTrackId"]["type"] == ["string", "null"],
          "add_clip output: audioClipId / audioTrackId are string|null")
    acs = next(t for t in tools if t["name"] == "add_clips")
    cp = acs["inputSchema"]["properties"]
    ip_ = cp["clips"]["items"]["properties"]
    check(cp["clips"]["minItems"] == 1 and cp["clips"]["maxItems"] == 200 and acs["inputSchema"]["required"] == ["clips"]
          and {"after_previous", "gap_s", "gap_tc", "gap_frame", "effects", "copyEffectsFromClipId", "binItemId",
               "trackId", "audioTrackId", "start_s", "inPoint_s", "duration_s"} <= set(ip_)
          and "trackId" in cp and not acs["annotations"]["readOnlyHint"],
          "add_clips: clips 1..200, item fields incl. after_previous / gap_* / effects, top-level trackId")
    check("ONE undo step" in acs["description"] and "ATOMIC" in acs["description"], "add_clips description: atomic, one undo step")
    rb = next(t for t in tools if t["name"] == "remove_bin_items")
    rp = rb["inputSchema"]["properties"]["itemIds"]
    check(rp["minItems"] == 1 and rp["maxItems"] == 500 and "NOT undoable" in rb["description"]
          and "in_use" in rb["description"] and "never touched" in rb["description"],
          "remove_bin_items: itemIds 1..500, description states in_use / not undoable / files never touched")
    check(set(next(t for t in tools if t["name"] == "import_media")["inputSchema"]["properties"]) >= {"listItems", "limit"},
          "import_media: listItems + limit")
    ae = next(t for t in tools if t["name"] == "add_effect")
    check("created.effects" in ae["description"], "add_effect description documents created.effects")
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
    # the import item carries the SAME fields as list_bin_items / get_bin_item
    lb = item_by_path(c, paths[0])
    gb = call(c, "get_bin_item", {"itemId": av["itemId"]})[0]["item"]
    shared = ("itemId", "name", "kind", "mediaType", "path", "parentId", "hasVideo", "hasAudio", "missing",
              "duration_s", "width", "height", "fps", "codec")
    check(all(k in av for k in shared) and all(av[k] == lb[k] == gb[k] for k in shared),
          f"import item = list_bin_items item = get_bin_item item for {shared}")
    check(av["width"] == 320 and av["height"] == 180 and near(av["fps"], 25, 0.01) and av["codec"] and av["hasVideo"]
          and av["hasAudio"], f"width / height / fps / codec present ({av['width']}x{av['height']} {av['fps']} {av['codec']})")
    check(all(it["duration_s"] is None or it["duration_s"] == round(it["duration_s"], 6) for it in d["items"]),
          "bin item duration_s rounded to 6 decimals")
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
    d, e = call(c, "import_media", {"paths": [big], "recursive": False, "waitForMetadata_s": 0, "listItems": True})
    check(not e and d["imported"]["files"] == 205 and d["imported"]["folders"] == 1 and d["imported"]["total"] == 206
          and d["itemsListed"] == 200 and len(d["items"]) == 200 and d["truncated"] is True,
          f"205 files + listItems:true: 200 listed, real total 206, truncated ({d.get('imported')}, listed {d.get('itemsListed')})")
    # big import without listItems: the summary form (counts, roots, folders; no items)
    big2 = os.path.join(media, "big2")
    d, e = call(c, "import_media", {"paths": [big2], "recursive": False, "waitForMetadata_s": 0})
    check(not e and d["imported"] == {"files": 30, "folders": 1, "total": 31} and "items" not in d
          and d["itemsListed"] == 0 and d["truncated"] is True and len(d["roots"]) == 1
          and d["roots"][0]["kind"] == "folder" and [f["name"] for f in d["folders"]] == ["big2"]
          and d["folders"][0]["files"] == 30 and d["folders"][0]["itemId"] == d["roots"][0]["itemId"]
          and "note" in d, f"31 items, default: summary only (roots + folders), counts right ({d.get('imported')}, {list(d)})")
    # listItems:true with a limit
    big3 = os.path.join(media, "big3")
    d, e = call(c, "import_media", {"paths": [big3], "recursive": False, "waitForMetadata_s": 0, "listItems": True, "limit": 10})
    check(not e and d["imported"]["total"] == 31 and d["itemsListed"] == 10 and len(d["items"]) == 10
          and d["truncated"] is True and "folders" not in d, "listItems:true + limit 10: 10 listed, total 31, truncated")
    # listItems:false on a small import: no items, still correct counts
    lib5 = os.path.join(media, "lib5")
    d, e = call(c, "import_media", {"paths": [lib5], "waitForMetadata_s": 0, "listItems": False})
    check(not e and d["imported"] == {"files": 2, "folders": 1, "total": 3} and "items" not in d and d["truncated"] is True
          and d["itemsListed"] == 0 and len(d["folders"]) == 1, "listItems:false: counts + folders only")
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
    check(not e and d["audioClipId"] and d["videoClipId"] is None and d["audioTrackId"] == "A1" and clips_of(E)[d["audioClipId"]]["trackId"] == "A1"
          and near(clips_of(E)[d["audioClipId"]]["durationSeconds"], 3.0, 0.2), "audio file on A1: one audio clip, ~3 s")
    undo1(c, E)
    # image: default 5 s, video only
    d, e = call(c, "add_clip", {"binItemId": ids["still"], "trackId": "V2", "start_s": 30})
    check(not e and d["audioClipId"] is None and d["audioTrackId"] is None
          and near(clips_of(E)[d["videoClipId"]]["durationSeconds"], 5.0)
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
    check(not e and d["audioClipId"] is None and d["audioTrackId"] is None, "video media without audio needs no audio track (audioClipId null)")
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
    check(not e and d["audioClipId"] is None and d["audioTrackId"] is None and d["videoClipId"], "title placed on V3, no audio clip (null)")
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


# ---------------------------------------------------------------- helpers for 12+
def snap(E):
    return E.eval(f"{P}.serializeTimelineState()")


def effects_of(E, clip_id):
    raw = clips_of(E)[clip_id].get("effects") or "[]"
    return json.loads(raw)


def unchanged(c, E, st0, u0, rev0, what):
    return check(snap(E) == st0 and undo_count(E) == u0 and call(c, "get_status")[0]["revision"] == rev0,
                 f"{what}: timeline, undo history and revision unchanged")


# ---------------------------------------------------------------- 12
def section_add_clips(c, E, ids):
    log("== 12: add_clips")
    engine_idle(E)
    u0, st0, cl0 = undo_count(E), snap(E), set(clips_of(E))
    items = [
        {"binItemId": ids["av"], "start_s": 30, "duration_s": 3},
        {"binItemId": ids["av"], "after_previous": True, "duration_s": 3},
        {"binItemId": ids["extra"], "after_previous": True, "gap_s": 1, "duration_s": 1},
        {"binItemId": ids["still"], "after_previous": True, "duration_s": 2},
    ]
    d, e = call(c, "add_clips", {"clips": items, "trackId": "V2"})
    if not check(not e and d["ok"] and d["applied"], f"add_clips with an after_previous chain ({d if e else 'ok'})"):
        return
    check(d["undoLabel"] == "AI: Add clips" and undo_count(E) == u0 + 1, f"ONE undo step 'AI: Add clips' ({d.get('undoLabel')})")
    hist, _ = call(c, "get_undo_history", {"limit": 2})
    check(hist["undo"][-1]["source"] == "ai" and hist["undo"][-1]["clientName"] == CLIENT, "attributed to the client")
    r = d["items"]
    check(len(r) == 4 and [x["index"] for x in r] == [0, 1, 2, 3], "items in input order")
    check([x["start_frame"] for x in r] == [720, 792, 888, 912] and [x["end_frame"] for x in r] == [792, 864, 912, 960]
          and [x["duration_frame"] for x in r] == [72, 72, 24, 48]
          and [x["start_tc"] for x in r][:2] == ["00:00:30:00", "00:00:33:00"],
          f"after_previous / gap_s: starts {[x['start_frame'] for x in r]} ends {[x['end_frame'] for x in r]}")
    check(all(x["end_s"] == round(x["end_s"], 6) and x["start_s"] == round(x["start_s"], 6) for x in r)
          and r[2]["start_s"] == 37.0 and r[3]["end_s"] == 40.0, "start / end seconds on the grid, 6 decimals")
    check(r[0]["audioClipId"] and r[0]["audioTrackId"] == "A2" and r[1]["audioClipId"] and r[2]["audioClipId"] is None
          and r[2]["audioTrackId"] is None and r[3]["audioClipId"] is None, "V+A pairs for av, null audio for extra / still")
    cm = clips_of(E)
    new = set(cm) - cl0
    check(new == set(d["created"]["clips"]) and len(new) == 6, f"created.clips: the 6 new clips ({len(new)})")
    ok_ = True
    for x in r:
        v = cm[x["videoClipId"]]
        ok_ &= v["trackId"] == "V2" and near(v["startTime"], x["start_s"])
        if x["audioClipId"]:
            a = cm[x["audioClipId"]]
            ok_ &= (a["trackId"] == "A2" and v["linkedClipId"] == a["clipId"] and a["linkedClipId"] == v["clipId"]
                    and near(a["startTime"], v["startTime"]))
    check(ok_, "clips on V2 / A2 at the reported starts, linked pairs")
    check(d["fps"] == 24 and d["fpsText"] == "24" and d["warnings"] == [], "fps echoed, no warnings")
    # undo removes everything in one step, redo restores it
    undo1(c, E)
    check(set(clips_of(E)) == cl0 and undo_count(E) == u0 and snap(E) == st0, "ONE undo removes all 6 clips")
    engine_idle(E)
    call(c, "redo", {})
    engine_idle(E)
    check(new <= set(clips_of(E)), "redo brings all of them back")
    undo1(c, E)
    # chain keyed by track: two tracks, interleaved
    d, e = call(c, "add_clips", {"clips": [
        {"binItemId": ids["extra"], "trackId": "V3", "start_s": 40, "duration_s": 1},
        {"binItemId": ids["extra"], "trackId": "V4", "start_s": 40, "duration_s": 1},
        {"binItemId": ids["extra"], "trackId": "V3", "after_previous": True, "duration_s": 1},
        {"binItemId": ids["extra"], "trackId": "V4", "after_previous": True, "gap_frame": 12, "duration_s": 1}]})
    r = d.get("items", [])
    check(not e and [x["start_frame"] for x in r] == [960, 960, 984, 996], f"chains are per track ({[x.get('start_frame') for x in r]})")
    undo1(c, E)
    # explicit starts only, no chain; tc / frame forms; effects absent
    d, e = call(c, "add_clips", {"clips": [{"binItemId": ids["extra"], "trackId": "V3", "start_tc": "00:00:50:00", "duration_frame": 12},
                                          {"binItemId": ids["extra"], "trackId": "V3", "start_frame": 1224, "duration_s": 1}]})
    check(not e and [x["start_frame"] for x in d["items"]] == [1200, 1224] and d["items"][0]["duration_frame"] == 12,
          "start_tc / start_frame / duration_frame forms inside items")
    undo1(c, E)
    check(snap(E) == st0, "back to the start state")


# ---------------------------------------------------------------- 13
def section_add_clips_atomic(c, E, ids):
    log("== 13: add_clips atomic failures")
    engine_idle(E)
    u0, st0, rev0 = undo_count(E), snap(E), call(c, "get_status")[0]["revision"]

    def bad(args, code, what, itemIndex=None, reason=None):
        d, e = call(c, "add_clips", args)
        det = err_det(d)
        good = e and err_code(d) == code and (itemIndex is None or det.get("itemIndex") == itemIndex) \
            and (reason is None or det.get("reason") == reason)
        check(good, f"{what} -> {code}{'' if itemIndex is None else f' at clips[{itemIndex}]'} ({err_code(d)}, {det.get('itemIndex')}, "
                    f"{(d or {}).get('error', {}).get('message', '')[:100]})")
        check(snap(E) == st0 and undo_count(E) == u0, f"  {what}: nothing placed, no undo step")
        return d

    ok1 = {"binItemId": ids["extra"], "trackId": "V2", "start_s": 300, "duration_s": 1}
    ok2 = {"binItemId": ids["extra"], "trackId": "V2", "start_s": 302, "duration_s": 1}
    # overlap with an EXISTING clip (v1 on V1 at 5 s), third item
    d = bad({"clips": [ok1, ok2, {"binItemId": ids["extra"], "trackId": "V1", "start_s": 5, "duration_s": 1}]},
            "overlap", "overlap with an existing clip", 2)
    det = err_det(d)
    check(det.get("clipIds") == ["v1"] and det.get("freeGap", {}).get("start_s") == 10.0
          and det.get("nextFitStart", {}).get("start_frame") == 240, f"  details: clipIds / freeGap / nextFitStart ({det.get('clipIds')})")
    # overlap between two items of the batch itself
    d = bad({"clips": [ok1, {"binItemId": ids["extra"], "trackId": "V2", "start_s": 300.5, "duration_s": 1}]},
            "overlap", "overlap between two items of the call", 1)
    det = err_det(d)
    check(det.get("batchItems") == [0] and det.get("clipIds") == [] and det["conflicts"][0].get("item") == 0
          and det.get("nextFitStart", {}).get("start_s") == 301.0, f"  details name the earlier item ({det.get('batchItems')}, {det.get('nextFitStart')})")
    # the V+A pair's audio half collides with an earlier item on the audio track
    d = bad({"clips": [{"binItemId": ids["av"], "trackId": "V2", "start_s": 310, "duration_s": 2},
                       {"binItemId": ids["au"], "trackId": "A2", "start_s": 311, "duration_s": 1}]},
            "overlap", "audio part of item 0 vs item 1 on A2", 1)
    # chain problems
    bad({"clips": [{"binItemId": ids["extra"], "trackId": "V2", "after_previous": True, "duration_s": 1}]},
        "invalid_argument", "after_previous without an earlier item on the track", 0)
    bad({"clips": [ok1, {"binItemId": ids["extra"], "trackId": "V3", "after_previous": True, "duration_s": 1}]},
        "invalid_argument", "after_previous: the previous item is on another track", 1)
    bad({"clips": [ok1, dict(ok2, after_previous=True)]}, "invalid_argument", "start_s together with after_previous", 1)
    bad({"clips": [ok1, {"binItemId": ids["extra"], "trackId": "V2", "gap_s": 1, "start_s": 305, "duration_s": 1}]},
        "invalid_argument", "gap_s without after_previous", 1)
    bad({"clips": [{"binItemId": ids["extra"], "duration_s": 1, "start_s": 1}]}, "invalid_argument", "no trackId anywhere", 0)
    bad({"clips": [{"binItemId": ids["extra"], "trackId": "V2", "duration_s": 1}]}, "invalid_argument", "no start", 0)
    # item errors
    bad({"clips": [ok1, {"binItemId": "item_nope", "trackId": "V2", "start_s": 305}]}, "not_found", "unknown bin item", 1)
    bad({"clips": [ok1, {"binItemId": ids["extra"], "trackId": "V9", "start_s": 305, "duration_s": 1}]}, "not_found", "unknown track", 1)
    bad({"clips": [ok1, {"binItemId": ids["av"], "trackId": "A1", "start_s": 305}]}, "invalid_argument", "video media on an audio track", 1)
    d = bad({"clips": [ok1, {"binItemId": ids["av"], "trackId": "V2", "start_s": 305, "duration_s": 9}]},
            "invalid_argument", "duration longer than the media", 1, reason="out_of_range")
    check(near(err_det(d).get("maxDuration_s"), 4.0, 0.2), f"  details.maxDuration_s ~4 ({err_det(d).get('maxDuration_s')})")
    bad({"clips": [ok1, {"binItemId": ids["extra"], "trackId": "V2", "start_s": 305, "duration_s": 1, "effects": [{"type": "brightness"}],
                         "copyEffectsFromClipId": "v1"}]}, "invalid_argument", "effects together with copyEffectsFromClipId", 1)
    bad({"clips": [ok1, {"binItemId": ids["extra"], "trackId": "V2", "start_s": 305, "duration_s": 1, "copyEffectsFromClipId": "nope"}]},
        "not_found", "copyEffectsFromClipId of an unknown clip", 1)
    bad({"clips": [ok1, {"binItemId": ids["extra"], "trackId": "V2", "start_s": 305, "duration_s": 1,
                         "effects": [{"type": "no_such_effect_type"}]}]}, "invalid_argument", "unknown effect type", 1)
    # schema-level
    d, e = call(c, "add_clips", {"clips": []})
    check(e and err_code(d) == "invalid_argument", "empty clips -> invalid_argument")
    d, e = call(c, "add_clips", {"clips": [dict(ok1, nope=1)]})
    check(e and err_code(d) == "invalid_argument", "unknown item key -> invalid_argument")
    d, e = call(c, "add_clips", {"clips": [dict(ok1, start_s=300 + i) for i in range(201)]})
    check(e and err_code(d) == "invalid_argument", "201 items -> invalid_argument")
    # locked track (the audio half's track too)
    def lock(tid, on):
        nonlocal st0                   # the lock itself is part of the saved state
        E.exec(f"var m = {P}.tracksModel; for (var i = 0; i < m.count; i++) if (m.get(i).trackId === '{tid}') "
               f"m.setProperty(i, 'locked', {'true' if on else 'false'}); return true;")
        st0 = snap(E)
    lock("A2", True)
    bad({"clips": [ok1, {"binItemId": ids["av"], "trackId": "V2", "start_s": 320, "duration_s": 2}]}, "track_locked",
        "item 1's audio track A2 is locked", 1)
    lock("A2", False)
    lock("V2", True)
    bad({"clips": [ok1]}, "track_locked", "V2 locked", 0)
    lock("V2", False)
    # stale revision
    d, e = call(c, "add_clips", {"clips": [ok1], "expectedRevision": rev0 - 1})
    check(e and err_code(d) == "conflict" and snap(E) == st0, "stale expectedRevision -> conflict, nothing placed")
    unchanged(c, E, st0, u0, rev0, "after all the refused batches")


# ---------------------------------------------------------------- 14
def section_effects(c, E, ids, media):
    log("== 14: effects at placement")
    engine_idle(E)
    types = {t["type"]: t["mediaType"] for t in call(c, "list_effect_types", {})[0]["effectTypes"]}
    check(types.get("brightness") == "video" and types.get("volume") == "audio" and "transform" in types,
          f"effect catalog: brightness video, volume audio, transform ({types.get('brightness')}, {types.get('volume')})")
    st0, u0 = snap(E), undo_count(E)
    # explicit effects: video effect -> video clip, audio effect -> the linked audio clip
    d, e = call(c, "add_clip", {"binItemId": ids["av"], "trackId": "V2", "start_s": 60, "duration_s": 2, "effects": [
        {"type": "brightness", "params": {"brightness": 0.3}}, {"type": "volume", "name": "Vol", "params": {"volume": 0.5}}]})
    if not check(not e and d["applied"], f"add_clip with effects ({d if e else 'ok'})"):
        return
    check(undo_count(E) == u0 + 1 and d["undoLabel"] == "AI: Add clip", "placement + effects = ONE undo step")
    fx = d["effects"]
    byt = {x["type"]: x for x in fx}
    check(len(fx) == 2 and byt["brightness"]["clipId"] == d["videoClipId"] and byt["volume"]["clipId"] == d["audioClipId"]
          and not any(x["isDefaultFit"] for x in fx) and len({x["effectId"] for x in fx}) == 2,
          f"result effects: brightness on the video clip, volume on the audio clip, distinct ids ({[(x['type'], x['clipId']) for x in fx]})")
    ve, ae = effects_of(E, d["videoClipId"]), effects_of(E, d["audioClipId"])
    check([x["id"] for x in ve] == [byt["brightness"]["effectId"]] and ve[0]["type"] == "brightness"
          and near(ve[0]["params"]["brightness"], 0.3) and ve[0]["enabled"] is True,
          f"video clip stack = [brightness 0.3] with the reported id ({ve})")
    check([x["id"] for x in ae] == [byt["volume"]["effectId"]] and near(ae[0]["params"]["volume"], 0.5) and ae[0].get("name") == "Vol",
          f"audio clip stack = [volume 0.5 'Vol'] ({ae})")
    gc = call(c, "get_clip", {"clipId": d["videoClipId"]})[0]["clip"]
    check([x["id"] for x in gc["effects"]] == [byt["brightness"]["effectId"]], "get_clip shows the same effect id")
    undo1(c, E)
    check(snap(E) == st0, "ONE undo removes clips and effects")
    # copyEffectsFromClipId: v1 has brightness 0.6 (id fx_br_1); m1 has volume 0.8 (fx_vol_1)
    d, e = call(c, "add_clip", {"binItemId": ids["av"], "trackId": "V2", "start_s": 60, "duration_s": 2, "copyEffectsFromClipId": "v1"})
    check(not e and len(d["effects"]) == 1 and d["effects"][0]["clipId"] == d["videoClipId"]
          and d["effects"][0]["effectId"] != "fx_br_1" and d["effects"][0]["type"] == "brightness"
          and near(effects_of(E, d["videoClipId"])[0]["params"]["brightness"], 0.6)
          and effects_of(E, d["audioClipId"]) == [], f"copy from v1: brightness 0.6 with a FRESH id on the video clip ({d.get('effects')})")
    check([x["id"] for x in effects_of(E, "v1")] == ["fx_br_1"], "  the source clip's stack is untouched")
    undo1(c, E)
    d, e = call(c, "add_clip", {"binItemId": ids["av"], "trackId": "V2", "start_s": 60, "duration_s": 2, "copyEffectsFromClipId": "m1"})
    check(not e and len(d["effects"]) == 1 and d["effects"][0]["clipId"] == d["audioClipId"] and d["effects"][0]["type"] == "volume"
          and d["effects"][0]["effectId"] != "fx_vol_1" and near(effects_of(E, d["audioClipId"])[0]["params"]["volume"], 0.8),
          f"copy from the audio clip m1: volume 0.8 goes to the new AUDIO clip ({d.get('effects')})")
    undo1(c, E)
    # skipped with a warning: audio effect on an image / video effect on audio-only media
    d, e = call(c, "add_clip", {"binItemId": ids["still"], "trackId": "V2", "start_s": 60, "effects": [{"type": "volume"}]})
    check(not e and d["effects"] == [] and any("audio effect" in w for w in d["warnings"]), f"audio effect on an image: skipped with a warning ({d.get('warnings')})")
    undo1(c, E)
    d, e = call(c, "add_clip", {"binItemId": ids["au"], "trackId": "A1", "start_s": 200, "effects": [{"type": "brightness"}, {"type": "volume"}]})
    check(not e and [x["type"] for x in d["effects"]] == ["volume"] and d["effects"][0]["clipId"] == d["audioClipId"]
          and any("video effect" in w for w in d["warnings"]), f"audio-only media: volume kept, brightness skipped ({d.get('warnings')})")
    undo1(c, E)
    # both arguments / unknown clip / unknown type / empty list
    u1 = undo_count(E)
    d, e = call(c, "add_clip", {"binItemId": ids["av"], "trackId": "V2", "start_s": 60, "duration_s": 2,
                                "effects": [{"type": "brightness"}], "copyEffectsFromClipId": "v1"})
    check(e and err_code(d) == "invalid_argument", "effects + copyEffectsFromClipId -> invalid_argument")
    d, e = call(c, "add_clip", {"binItemId": ids["av"], "trackId": "V2", "start_s": 60, "duration_s": 2, "copyEffectsFromClipId": "nope"})
    check(e and err_code(d) == "not_found", "copyEffectsFromClipId of an unknown clip -> not_found")
    d, e = call(c, "add_clip", {"binItemId": ids["av"], "trackId": "V2", "start_s": 60, "duration_s": 2, "effects": [{"type": "no_such_effect"}]})
    check(e and err_code(d) == "invalid_argument", "unknown effect type -> invalid_argument")
    d, e = call(c, "add_clip", {"binItemId": ids["av"], "trackId": "V2", "start_s": 60, "duration_s": 2, "effects": [{"name": "x"}]})
    check(e and err_code(d) == "invalid_argument", "effect without a type -> invalid_argument")
    d, e = call(c, "add_clip", {"binItemId": ids["av"], "trackId": "V1", "start_s": 5, "duration_s": 2, "effects": [{"type": "brightness"}]})
    check(e and err_code(d) == "overlap" and snap(E) == st0 and undo_count(E) == u1, "overlap with effects given: refused, nothing placed")
    d, e = call(c, "add_clip", {"binItemId": ids["extra"], "trackId": "V2", "start_s": 60, "duration_s": 1, "effects": []})
    check(not e and d["effects"] == [], "effects: [] = no effects")
    undo1(c, E)

    # default scaling + no duplicate transform. sq.mp4 is 4:3, the canvas 16:9: "fill" needs a transform.
    old = {k: E.eval(f"Backend.getSetting('{k}', '')") for k in ("project/fitScaling", "project/width", "project/height")}
    E.exec("Backend.setSetting('project/fitScaling', 'fill'); Backend.setSetting('project/width', 320); "
           "Backend.setSetting('project/height', 180); return true;")
    try:
        d, e = call(c, "import_media", {"paths": [os.path.join(media, "sq.mp4")], "waitForMetadata_s": 30})
        sq = d["items"][0]["itemId"] if not e else None
        check(sq and d["items"][0]["width"] == 320 and d["items"][0]["height"] == 240, "sq.mp4 (320x240) imported")
        d, e = call(c, "add_clip", {"binItemId": sq, "trackId": "V2", "start_s": 70, "duration_s": 1})
        tr = [x for x in d.get("effects", []) if x["type"] == "transform"]
        stack = effects_of(E, d["videoClipId"]) if not e else []
        check(not e and len(tr) == 1 and tr[0]["isDefaultFit"] is True and tr[0]["clipId"] == d["videoClipId"]
              and len(stack) == 1 and stack[0]["id"] == tr[0]["effectId"]
              and near(stack[0]["params"]["fwidth"], 320) and near(stack[0]["params"]["fheight"], 240)
              and near(stack[0]["params"]["fposy"], -30), f"no effects given: the default 'fill' transform 320x240 at y=-30 ({stack})")
        undo1(c, E)
        tfx = {"type": "transform", "params": {"fposx": 0, "fposy": 0, "fwidth": 160, "fheight": 120}}
        d, e = call(c, "add_clip", {"binItemId": sq, "trackId": "V2", "start_s": 70, "duration_s": 1,
                                    "effects": [tfx, {"type": "brightness"}]})
        stack = effects_of(E, d["videoClipId"]) if not e else []
        check(not e and [x["type"] for x in stack] == ["transform", "brightness"] and not any(x["isDefaultFit"] for x in d["effects"])
              and near(stack[0]["params"]["fwidth"], 160), f"own transform given: no second (default) transform ({[x['type'] for x in stack]})")
        undo1(c, E)
        # copy of a clip that has a transform: its transform is the one copied, no default one on top
        d, e = call(c, "add_clip", {"binItemId": sq, "trackId": "V2", "start_s": 70, "duration_s": 1, "effects": [tfx]})
        src = d["videoClipId"]
        d2, e2 = call(c, "add_clip", {"binItemId": sq, "trackId": "V2", "start_s": 75, "duration_s": 1, "copyEffectsFromClipId": src})
        stack = effects_of(E, d2["videoClipId"]) if not e2 else []
        check(not e2 and [x["type"] for x in stack] == ["transform"] and near(stack[0]["params"]["fwidth"], 160)
              and stack[0]["id"] != effects_of(E, src)[0]["id"], "copyEffectsFromClipId with a transform: exactly one (copied, fresh id)")
        undo1(c, E)
        undo1(c, E)
        # the same inside add_clips, mixed items, one undo step
        u2 = undo_count(E)
        d, e = call(c, "add_clips", {"trackId": "V2", "clips": [
            {"binItemId": sq, "start_s": 80, "duration_s": 1},
            {"binItemId": sq, "after_previous": True, "duration_s": 1, "effects": [tfx]},
            {"binItemId": ids["av"], "after_previous": True, "duration_s": 2, "copyEffectsFromClipId": "m1"},
            {"binItemId": ids["extra"], "after_previous": True, "duration_s": 1, "effects": [{"type": "brightness", "params": {"brightness": 0.1}}]}]})
        r = d.get("items", [])
        check(not e and undo_count(E) == u2 + 1 and len(r) == 4, f"add_clips with effects: one undo step ({d if e else 'ok'})")
        if not e:
            t0 = [x["type"] for x in r[0]["effects"]]
            check(t0 == ["transform"] and r[0]["effects"][0]["isDefaultFit"] is True, f"item 0: default transform ({t0})")
            check([x["type"] for x in r[1]["effects"]] == ["transform"] and not r[1]["effects"][0]["isDefaultFit"]
                  and len(effects_of(E, r[1]["videoClipId"])) == 1, "item 1: own transform only")
            check([(x["type"], x["clipId"]) for x in r[2]["effects"]] == [("volume", r[2]["audioClipId"])], "item 2: m1's volume -> the audio clip")
            check([x["type"] for x in r[3]["effects"]] == ["brightness"] and len({x["effectId"] for it in r for x in it["effects"]}) == sum(len(it["effects"]) for it in r),
                  "item 3: brightness; every effect id in the batch is distinct")
        undo1(c, E)
    finally:
        E.exec(f"Backend.setSetting('project/fitScaling', {json.dumps(old['project/fitScaling'] or 'fit')}); "
               f"Backend.setSetting('project/width', {json.dumps(old['project/width'] or 'auto')}); "
               f"Backend.setSetting('project/height', {json.dumps(old['project/height'] or 'auto')}); return true;")
    engine_idle(E)
    check(snap(E) == st0 and undo_count(E) == u0, "all effect placements undone: state identical")


# ---------------------------------------------------------------- 15
def section_nulls_ranges(c, E, ids):
    log("== 15: null audio fields, audioTrackId, duration beyond the media, rounding")
    engine_idle(E)
    st0, u0 = snap(E), undo_count(E)
    d, e = call(c, "add_clip", {"binItemId": ids["extra"], "trackId": "V2", "start_s": 90, "duration_s": 1})
    check(not e and d["audioClipId"] is None and d["audioTrackId"] is None and isinstance(d["videoClipId"], str),
          "no audio part: audioClipId / audioTrackId are JSON null")
    undo1(c, E)
    d, e = call(c, "add_clip", {"binItemId": ids["av"], "trackId": "V2", "start_s": 90, "duration_s": 2})
    check(not e and d["audioClipId"] and d["audioTrackId"] == "A2", "pair: audioClipId set, audioTrackId A2")
    undo1(c, E)
    # audioTrackId given
    d, e = call(c, "add_clip", {"binItemId": ids["av"], "trackId": "V2", "start_s": 90, "duration_s": 2, "audioTrackId": "A3"})
    check(not e and d["audioTrackId"] == "A3" and clips_of(E)[d["audioClipId"]]["trackId"] == "A3", "audioTrackId A3 given: audio goes there")
    undo1(c, E)
    d, e = call(c, "add_clip", {"binItemId": ids["extra"], "trackId": "V2", "start_s": 90, "duration_s": 1, "audioTrackId": "A3"})
    check(not e and d["audioClipId"] is None and any("audioTrackId ignored" in w for w in d["warnings"]),
          f"audioTrackId for media without audio: warning, null ({d.get('warnings')})")
    undo1(c, E)
    d, e = call(c, "add_clip", {"binItemId": ids["au"], "trackId": "A1", "start_s": 200, "audioTrackId": "A3"})
    check(not e and clips_of(E)[d["audioClipId"]]["trackId"] == "A1" and any("audioTrackId ignored" in w for w in d["warnings"]),
          "audioTrackId for audio-only media: ignored with a warning, clip on trackId")
    undo1(c, E)
    # duration beyond the media's remaining length: refused, with the longest fit
    d, e = call(c, "add_clip", {"binItemId": ids["av"], "trackId": "V2", "start_s": 90, "duration_s": 6})
    det = err_det(d)
    check(e and err_code(d) == "invalid_argument" and det.get("reason") == "out_of_range" and near(det.get("maxDuration_s"), 4.0, 0.2)
          and det.get("maxDuration_frame") == round(det["maxDuration_s"] * 24) and det.get("maxDuration_tc")
          and near(det.get("mediaDuration_s"), 4.0, 0.2) and "out_of_range" in d["error"]["message"],
          f"duration 6 s on a 4 s media: out_of_range + maxDuration ({det})")
    d, e = call(c, "add_clip", {"binItemId": ids["av"], "trackId": "V2", "start_s": 90, "duration_s": 3.5, "inPoint_s": 1.0})
    det = err_det(d)
    check(e and det.get("reason") == "out_of_range" and near(det.get("maxDuration_s"), 3.0, 0.2) and near(det.get("inPoint_s"), 1.0),
          f"inPoint 1 + duration 3.5 on a 4 s media: max ~3 s ({det.get('maxDuration_s')})")
    d, e = call(c, "add_clip", {"binItemId": ids["au"], "trackId": "A1", "start_s": 200, "duration_s": 3.5})
    check(e and err_det(d).get("reason") == "out_of_range", "audio-only media: the same check")
    check(snap(E) == st0 and undo_count(E) == u0, "refused calls placed nothing")
    # the longest duration it names is accepted
    d, e = call(c, "add_clip", {"binItemId": ids["av"], "trackId": "V2", "start_s": 90, "duration_s": 3.0, "inPoint_s": 1.0})
    check(not e, f"inPoint 1 + duration 3 (= the rest of a 4 s media) is accepted ({d if e else 'ok'})")
    undo1(c, E)
    # float noise: 5 frames at 24 fps = 0.208333.. s
    d, e = call(c, "add_clip", {"binItemId": ids["extra"], "trackId": "V2", "start_frame": 5, "duration_frame": 7, "inPoint_frame": 0})
    if not e:
        vals = [d[k] for k in ("start_s", "duration_s", "end_s", "inPoint_s")]
        check(vals == [round(v, 6) for v in vals] and d["start_s"] == 0.208333 and d["end_s"] == 0.5 and d["duration_s"] == 0.291667,
              f"seconds rounded to 6 decimals: {vals}")
        check(d["start_frame"] == 5 and d["duration_frame"] == 7 and d["end_frame"] == 12 and d["start_tc"] == "00:00:00:05",
              "frame / timecode values unchanged")
        undo1(c, E)
    else:
        check(False, f"float-noise add_clip failed: {d}")
    # overlap error values are rounded too
    d, e = call(c, "add_clip", {"binItemId": ids["extra"], "trackId": "V1", "start_frame": 5, "duration_frame": 7})
    det = err_det(d)
    vals = [det["conflicts"][0]["start_s"], det["conflicts"][0]["end_s"], det["freeGap"]["start_s"]]
    check(e and err_code(d) == "overlap" and vals == [round(v, 6) for v in vals], f"overlap details: seconds rounded ({vals})")
    check(snap(E) == st0, "state unchanged")


# ---------------------------------------------------------------- 15b
def section_parts(c, E, ids):
    log("== 15b: video / audio flags, null videoClipId")
    engine_idle(E)
    st0, u0 = snap(E), undo_count(E)
    # audio-only media: videoClipId is null
    d, e = call(c, "add_clip", {"binItemId": ids["au"], "trackId": "A1", "start_s": 200})
    check(not e and d["videoClipId"] is None and d["audioClipId"], "audio-only media: videoClipId null")
    undo1(c, E)
    # video:false on video media, trackId a video track: audio only, matching A track
    d, e = call(c, "add_clip", {"binItemId": ids["av"], "trackId": "V2", "start_s": 90, "duration_s": 2, "video": False})
    cm = clips_of(E)
    check(not e and d["videoClipId"] is None and d["audioClipId"] and d["audioTrackId"] == "A2" and d["created"]["clips"] == [d["audioClipId"]]
          and cm[d["audioClipId"]]["trackId"] == "A2" and not cm[d["audioClipId"]]["isLinked"] and cm[d["audioClipId"]]["linkedClipId"] == ""
          and cm[d["audioClipId"]]["hasAudio"] and not cm[d["audioClipId"]]["hasVideo"],
          f"video:false on V2: ONE unlinked audio clip on A2, videoClipId null ({d if e else d['created']})")
    check(undo_count(E) == u0 + 1, "one undo step")
    undo1(c, E)
    # explicit audioTrackId decides; trackId an audio track works too (audioTrackId then ignored)
    d, e = call(c, "add_clip", {"binItemId": ids["av"], "trackId": "V2", "start_s": 90, "duration_s": 2, "video": False, "audioTrackId": "A3"})
    check(not e and d["audioTrackId"] == "A3" and clips_of(E)[d["audioClipId"]]["trackId"] == "A3", "video:false + audioTrackId A3 -> A3")
    undo1(c, E)
    d, e = call(c, "add_clip", {"binItemId": ids["av"], "trackId": "A3", "start_s": 90, "duration_s": 2, "video": False})
    check(not e and d["videoClipId"] is None and d["audioTrackId"] == "A3", "video:false with an audio trackId: clip on that track")
    undo1(c, E)
    d, e = call(c, "add_clip", {"binItemId": ids["av"], "trackId": "V2", "start_s": 90, "duration_s": 2, "video": False, "audioTrackId": "V1"})
    check(e and err_code(d) == "invalid_argument", "video:false with audioTrackId a video track -> invalid_argument")
    d, e = call(c, "add_clip", {"binItemId": ids["av"], "trackId": "A1", "start_s": 90, "duration_s": 2})
    check(e and err_code(d) == "invalid_argument" and "video:false" in d["error"]["message"], "video media on an audio track without video:false stays invalid_argument")
    # no matching A track (V4 has no A4): refused, never another track
    d, e = call(c, "add_clip", {"binItemId": ids["av"], "trackId": "V4", "start_s": 90, "duration_s": 2, "video": False})
    check(e and err_code(d) == "invalid_argument" and "A4" in d["error"]["message"], "video:false: no matching A track -> refused")
    # overlap on the audio track is still checked and atomic
    d, e = call(c, "add_clip", {"binItemId": ids["av"], "trackId": "V2", "start_s": 5, "duration_s": 2, "video": False})
    check(e and err_code(d) == "overlap" and err_det(d).get("tracks") == ["A2"] and err_det(d).get("clipIds") == ["s1"],
          f"video:false: overlap on A2 only ({err_det(d).get('tracks')})")
    # audio:false: video clip only, no link
    d, e = call(c, "add_clip", {"binItemId": ids["av"], "trackId": "V2", "start_s": 90, "duration_s": 2, "audio": False})
    cm = clips_of(E)
    check(not e and d["audioClipId"] is None and d["audioTrackId"] is None and d["videoClipId"] and d["created"]["clips"] == [d["videoClipId"]]
          and not cm[d["videoClipId"]]["isLinked"], "audio:false: video clip only, unlinked, audio fields null")
    undo1(c, E)
    d, e = call(c, "add_clip", {"binItemId": ids["av"], "trackId": "V2", "start_s": 5, "duration_s": 2, "audio": False, "audioTrackId": "A3"})
    check(not e and any("audioTrackId ignored" in w for w in d["warnings"]), "audio:false + audioTrackId: ignored with a warning")
    undo1(c, E)
    # audio:false lets the video go where no audio track matches
    d, e = call(c, "add_clip", {"binItemId": ids["av"], "trackId": "V4", "start_s": 90, "duration_s": 2, "audio": False})
    check(not e and d["audioClipId"] is None, "audio:false on V4 (no A4) works")
    undo1(c, E)
    # invalid flag combinations
    for args, what in (({"video": False, "audio": False}, "both false"),
                       ({"audio": True}, "audio:true on media without audio (extra)"),):
        d, e = call(c, "add_clip", dict({"binItemId": ids["extra"], "trackId": "V2", "start_s": 90, "duration_s": 1}, **args))
        check(e and err_code(d) == "invalid_argument", f"{what} -> invalid_argument")
    d, e = call(c, "add_clip", {"binItemId": ids["au"], "trackId": "A1", "start_s": 200, "video": True})
    check(e and err_code(d) == "invalid_argument" and "no video" in d["error"]["message"], "video:true on audio-only media -> invalid_argument")
    d, e = call(c, "add_clip", {"binItemId": ids["au"], "trackId": "A1", "start_s": 200, "audio": False})
    check(e and err_code(d) == "invalid_argument", "audio:false on audio-only media (nothing left) -> invalid_argument")
    d, e = call(c, "add_clip", {"binItemId": ids["still"], "trackId": "V2", "start_s": 90, "audio": True})
    check(e and err_code(d) == "invalid_argument", "audio:true on an image -> invalid_argument")
    d, e = call(c, "add_clip", {"binItemId": ids["au"], "trackId": "A1", "start_s": 200, "video": False})
    check(not e and d["audioClipId"], "video:false on audio-only media is fine (the default anyway)")
    undo1(c, E)
    check(snap(E) == st0 and undo_count(E) == u0, "refusals placed nothing")
    # add_clips with parts, mixed, one undo step, atomic with a bad item
    d, e = call(c, "add_clips", {"trackId": "V2", "clips": [
        {"binItemId": ids["av"], "start_s": 90, "duration_s": 2, "video": False},
        {"binItemId": ids["av"], "start_s": 93, "duration_s": 2, "audio": False},
        {"binItemId": ids["av"], "after_previous": True, "duration_s": 2},
        {"binItemId": ids["au"], "trackId": "A1", "start_s": 200}]})
    r = d.get("items", [])
    check(not e and undo_count(E) == u0 + 1 and len(r) == 4
          and r[0]["videoClipId"] is None and r[0]["audioTrackId"] == "A2"
          and r[1]["audioClipId"] is None and r[1]["videoClipId"]
          and r[2]["videoClipId"] and r[2]["audioClipId"]
          and r[3]["videoClipId"] is None and r[3]["audioTrackId"] == "A1",
          f"add_clips with video:false / audio:false items ({d if e else 'ok'})")
    undo1(c, E)
    d, e = call(c, "add_clips", {"trackId": "V2", "clips": [
        {"binItemId": ids["av"], "start_s": 90, "duration_s": 2, "video": False},
        {"binItemId": ids["av"], "start_s": 91, "duration_s": 1, "video": False}]})
    check(e and err_code(d) == "overlap" and err_det(d).get("itemIndex") == 1 and err_det(d).get("batchItems") == [0]
          and snap(E) == st0, "add_clips: audio parts of two items overlap on A2 -> overlap at clips[1], nothing placed")
    d, e = call(c, "add_clips", {"trackId": "V2", "clips": [
        {"binItemId": ids["av"], "start_s": 90, "duration_s": 2},
        {"binItemId": ids["av"], "start_s": 92, "duration_s": 1, "video": False, "audio": False}]})
    check(e and err_code(d) == "invalid_argument" and err_det(d).get("itemIndex") == 1 and snap(E) == st0, "add_clips: both false at clips[1], nothing placed")


# ---------------------------------------------------------------- 16
def section_parallel8(c, E, ids):
    log("== 16: 8 pipelined add_clip calls")
    engine_idle(E)
    u0, st0 = undo_count(E), snap(E)
    order0 = len(c.response_order)
    rids = [f"par{i}" for i in range(8)]
    for i, rid in enumerate(rids):
        c._send({"jsonrpc": "2.0", "id": rid, "method": "tools/call",
                 "params": {"name": "add_clip", "arguments": {"binItemId": ids["extra"], "trackId": "V3", "start_s": 100 + 2 * i,
                                                              "duration_s": 1}}})
    res = [c.wait_response(r, 120)["result"] for r in rids]
    got = [x for x in c.response_order[order0:] if x in rids]
    body = [json.loads(r["content"][0]["text"]) for r in res]
    check(got == rids, f"answered in call order ({got})")
    check(all(not r.get("isError") and b["ok"] and b["applied"] for r, b in zip(res, body)),
          f"all 8 succeeded, no conflict / busy ({[b.get('error', {}).get('code') for b in body if not b.get('ok')]})")
    check(undo_count(E) == u0 + 8 and len({b["videoClipId"] for b in body}) == 8, "8 undo steps, 8 distinct clips")
    check([b["start_frame"] for b in body] == [2400 + 48 * i for i in range(8)], "each at its own start")
    revs = [b["revision"] for b in body]
    check(revs == sorted(revs) and len(set(revs)) == 8, f"revisions strictly increasing ({revs})")
    for _ in range(8):
        undo1(c, E)
    check(snap(E) == st0, "undone")
    # a pipelined add_clips + add_clip: the second sees the first
    msgs = [("add_clips", {"clips": [{"binItemId": ids["extra"], "trackId": "V3", "start_s": 100, "duration_s": 1},
                                    {"binItemId": ids["extra"], "trackId": "V3", "after_previous": True, "duration_s": 1}]}),
            ("add_clip", {"binItemId": ids["extra"], "trackId": "V3", "start_s": 101, "duration_s": 1}),
            ("add_clip", {"binItemId": ids["extra"], "trackId": "V3", "start_s": 103, "duration_s": 1})]
    rids = ["pb1", "pb2", "pb3"]
    for rid, (n, a) in zip(rids, msgs):
        c._send({"jsonrpc": "2.0", "id": rid, "method": "tools/call", "params": {"name": n, "arguments": a}})
    res = [c.wait_response(r, 60)["result"] for r in rids]
    body = [json.loads(r["content"][0]["text"]) for r in res]
    check(not res[0].get("isError") and res[1].get("isError") and body[1]["error"]["code"] == "overlap" and not res[2].get("isError"),
          "add_clips then add_clip: the second saw the batch's clips (overlap), the third fit")
    undo1(c, E)
    undo1(c, E)
    check(snap(E) == st0, "undone")


# ---------------------------------------------------------------- 17
def section_remove(c, E, media, ids, log_path):
    log("== 17: remove_bin_items + duplicate imports")
    engine_idle(E)
    st0, u0, rev0 = snap(E), undo_count(E), call(c, "get_status")[0]["revision"]
    total0 = bin_total(c)
    lib = os.path.join(media, "lib")
    # duplicate import: a file that is in the bin only because its folder was imported
    nested = os.path.join(lib, "sub", "nested.mp4")
    it = item_by_path(c, nested)
    d, e = call(c, "import_media", {"paths": [nested]})
    pr = err_det(d).get("paths", [])
    check(e and err_code(d) == "invalid_argument" and pr and pr[0]["problem"] == "already_in_bin"
          and pr[0].get("itemId") == (it or {}).get("itemId") and bin_total(c) == total0,
          f"file inside an imported folder: already_in_bin with its itemId ({pr[:1]})")
    d, e = call(c, "import_media", {"paths": [lib]})
    pr = err_det(d).get("paths", [])
    check(e and len(pr) >= 3 and all(p["problem"] == "already_in_bin" and p.get("inFolder") == lib for p in pr),
          "re-importing the whole folder: every file reported already_in_bin (inFolder)")
    # --- in use
    top = item_by_path(c, os.path.join(lib, "top.mp4"))
    lib_id = top["parentId"]
    d, e = call(c, "add_clip", {"binItemId": top["itemId"], "trackId": "V3", "start_s": 400, "duration_s": 1})
    placed = d["videoClipId"]
    d, e = call(c, "add_clip", {"binItemId": ids["av"], "trackId": "V2", "start_s": 400, "duration_s": 2})
    av_v, av_a = d["videoClipId"], d["audioClipId"]
    st1, u1, rev1 = snap(E), undo_count(E), call(c, "get_status")[0]["revision"]
    tot1 = bin_total(c)
    d, e = call(c, "remove_bin_items", {"itemIds": [ids["av"], ids["au"]]})
    det = err_det(d)
    check(e and err_code(d) == "conflict" and det.get("reason") == "in_use" and set(det.get("clipIds", [])) == {av_v, av_a}
          and det.get("itemIds") == [ids["av"]] and det["items"][0]["itemId"] == ids["av"],
          f"item in use: conflict / in_use with clipIds + itemIds ({err_code(d)}, {det.get('reason')}, {det.get('clipIds')}, {det.get('itemIds')})")
    check(bin_total(c) == tot1 and call(c, "get_bin_item", {"itemId": ids["au"]})[1] is not True,
          "nothing removed - not even the unused au.wav of the same call")
    d, e = call(c, "remove_bin_items", {"itemIds": [lib_id]})
    det = err_det(d)
    check(e and err_code(d) == "conflict" and det.get("reason") == "in_use" and det.get("clipIds") == [placed]
          and det.get("itemIds") == [top["itemId"]], f"a folder holding a used item: conflict / in_use ({det.get('itemIds')})")
    check(bin_total(c) == tot1 and snap(E) == st1 and undo_count(E) == u1, "nothing removed, timeline and undo untouched")
    # --- unknown / pseudo
    d, e = call(c, "remove_bin_items", {"itemIds": [ids["au"], "item_nope_9"]})
    check(e and err_code(d) == "not_found" and bin_total(c) == tot1, "unknown id -> not_found, nothing removed (the valid id neither)")
    d, e = call(c, "remove_bin_items", {"itemIds": []})
    check(e and err_code(d) == "invalid_argument", "empty itemIds -> invalid_argument")
    d, e = call(c, "remove_bin_items", {"itemIds": ["item_nope_9"], "expectedRevision": rev1 - 1})
    check(e and err_code(d) == "conflict" and err_det(d).get("reason") != "in_use", "stale expectedRevision -> conflict (not in_use)")
    # --- success: free the folder's clip first
    undo_to = 2
    for _ in range(undo_to):
        undo1(c, E)
    check(snap(E) == st0, "test clips undone")
    rev2 = call(c, "get_status")[0]["revision"]
    on_disk = [os.path.join(lib, "top.mp4"), nested, os.path.join(lib, "sub", "deep", "deeper.wav"), os.path.join(media, "lib2", "t.wav")]
    tot2 = bin_total(c)
    d, e = call(c, "remove_bin_items", {"itemIds": [lib_id, ids["au"]]})
    check(not e and d["ok"] and d["applied"] and d["undoable"] is False, f"removal ok, undoable:false ({d if e else 'ok'})")
    if e:
        return
    rm = d["removedItems"]
    check(rm["total"] == rm["files"] + rm["folders"] and rm["folders"] == 3 and rm["files"] == 5 and bin_total(c) == tot2 - rm["total"],
          f"folder tree (3 folders, 4 files) + au.wav removed ({rm}); bin total {tot2} -> {bin_total(c)}")
    check(d["itemsListed"] == len(d["items"]) == rm["total"] and d["truncated"] is False
          and {x["itemId"] for x in d["items"]} >= {lib_id, ids["au"]}, "items lists what was removed")
    check(all(os.path.exists(p) for p in on_disk) and os.path.exists(os.path.join(media, "au.wav")),
          "the media files on disk are untouched")
    check(undo_count(E) == u0 and call(c, "get_status")[0]["revision"] == rev2 and d["revision"] == rev2, "no undo step, revision unchanged")
    gi, ge = call(c, "get_bin_item", {"itemId": ids["au"]})
    check(ge and err_code(gi) == "not_found" and item_by_path(c, nested) is None, "the items are gone from the bin")
    wait_until(lambda: os.path.exists(log_path), 5, "operation_log.txt")
    lines = [l for l in open(log_path, errors="replace").read().splitlines() if "mcp_remove_bin_items" in l]
    check(lines and "source=ai" in lines[-1] and f"client={CLIENT}" in lines[-1] and lib_id in lines[-1] and ids["au"] in lines[-1]
          and "nested.mp4" in lines[-1], f"operation_log.txt line: {lines[-1][:200] if lines else None}")
    # the same removal again: the ids are unknown now
    d, e = call(c, "remove_bin_items", {"itemIds": [ids["au"]]})
    check(e and err_code(d) == "not_found", "removing it again -> not_found")
    # the removed file can be imported again
    d, e = call(c, "import_media", {"paths": [os.path.join(media, "au.wav")], "waitForMetadata_s": 30})
    check(not e and d["imported"]["files"] == 1, "a removed file can be imported again")
    ids["au"] = d["items"][0]["itemId"] if not e else ids["au"]
    # a folder and a file inside it given together: no double removal
    # (a fresh copy: lib5 itself is in the bin since section 4)
    shutil.copytree(os.path.join(media, "lib5"), os.path.join(media, "lib6"))
    d, e = call(c, "import_media", {"paths": [os.path.join(media, "lib6")], "waitForMetadata_s": 0})
    check(not e and bool(d.get("roots")), f"import of a folder returns its root item ({json.dumps(d)[:300]})")
    root = d["roots"][0]["itemId"]
    child = [x for x in d["items"] if x["kind"] == "file"][0]["itemId"]
    d, e = call(c, "remove_bin_items", {"itemIds": [root, child]})
    check(not e and d["removedItems"] == {"files": 2, "folders": 1, "total": 3}, f"folder + its child given together ({d.get('removedItems')})")


# ---------------------------------------------------------------- 18
def section_fps30(c, E, p30, media):
    log("== 18: 30 fps project")
    E.load_project(p30, 2)
    E.settle()
    engine_idle(E)
    d, e = call(c, "import_media", {"paths": [os.path.join(media, "av.mp4"), os.path.join(media, "extra.mp4")], "waitForMetadata_s": 30})
    av, ex = d["items"][0]["itemId"], d["items"][1]["itemId"]
    st0, u0 = snap(E), undo_count(E)
    # 1.016 s -> frame 30 (30.48): snapped to 1.0 s; 0.05 s -> 1.5 -> frame 2
    d, e = call(c, "add_clip", {"binItemId": ex, "trackId": "V1", "start_s": 20.016, "duration_s": 0.5})
    check(not e and d["fps"] == 30 and d["start_frame"] == 600 and d["start_tc"] == "00:00:20:00" and d["start_s"] == 20.0
          and d["duration_frame"] == 15 and d["end_frame"] == 615 and d["end_tc"] == "00:00:20:15",
          f"30 fps: start_s 20.016 -> frame 600, 0.5 s = 15 frames ({d if e else (d['start_frame'], d['duration_frame'])})")
    check(near(d.get("snappedFrom", {}).get("start_s"), 20.016) and "duration_s" not in d.get("snappedFrom", {}), f"snappedFrom.start_s only ({d.get('snappedFrom')})")
    undo1(c, E)
    d, e = call(c, "add_clip", {"binItemId": ex, "trackId": "V1", "start_s": 21, "duration_s": 0.05, "inPoint_s": 0.016})
    sf = d.get("snappedFrom", {})
    check(not e and d["duration_frame"] == 2 and d["inPoint_frame"] == 0 and near(sf.get("duration_s"), 0.05) and near(sf.get("inPoint_s"), 0.016)
          and d["duration_s"] == round(2 / 30, 6), f"duration 0.05 s -> 2 frames (0.066667 s), inPoint 0.016 -> 0, snappedFrom lists both ({sf})")
    undo1(c, E)
    d, e = call(c, "add_clip", {"binItemId": ex, "trackId": "V1", "start_tc": "00:00:22:29", "duration_frame": 1})
    check(not e and d["start_frame"] == 22 * 30 + 29 and d["start_tc"] == "00:00:22:29" and d["fps"] == 30, "start_tc FF 29 is valid at 30 fps")
    undo1(c, E)
    d, e = call(c, "add_clip", {"binItemId": ex, "trackId": "V1", "start_tc": "00:00:22:30", "duration_frame": 1})
    check(e and err_code(d) == "invalid_argument" and "30" in d["error"]["message"], "FF 30 is out of range at 30 fps")
    # batch at 30 fps: chain + a gap in frames, tc echoes
    d, e = call(c, "add_clips", {"trackId": "V1", "clips": [
        {"binItemId": av, "start_s": 30.016, "duration_s": 2.0},
        {"binItemId": av, "after_previous": True, "gap_frame": 15, "duration_frame": 45},
        {"binItemId": ex, "after_previous": True, "duration_s": 0.5}]})
    r = d.get("items", [])
    check(not e and [x["start_frame"] for x in r] == [900, 975, 1020] and [x["end_frame"] for x in r] == [960, 1020, 1035]
          and r[0]["start_tc"] == "00:00:30:00" and r[1]["start_tc"] == "00:00:32:15" and d["fps"] == 30
          and near(r[0]["snappedFrom"]["start_s"], 30.016) and r[1]["duration_s"] == 1.5,
          f"30 fps chain: starts {[x.get('start_frame') for x in r]}")
    undo1(c, E)
    check(snap(E) == st0 and undo_count(E) == u0, "undone")


def main():
    work = tempfile.mkdtemp(prefix="icx.", dir=RUN_DIR)
    fx_dir = os.path.join(work, "project")
    media = os.path.join(work, "media")
    p24, p2997 = edits_fixture.make(fx_dir)
    # a 30 fps twin of the 29.97 fixture (2 clips)
    with open(p2997) as f:
        prj30 = json.load(f)
    prj30["projectSettings"]["profile"]["fps"] = "30.00"
    for t in prj30["timelines"]["items"]:
        t["settings"]["fps"] = "30.00"
    prj30["projectSettings"]["name"] = "edits30"
    prj30["projectSettings"]["fileName"] = "edits30.gpucs"
    p30 = os.path.join(fx_dir, "edits30.gpucs")
    with open(p30, "w") as f:
        json.dump(prj30, f, indent=2)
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
        E.settle()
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
        section_add_clips(c, E, ids)
        section_add_clips_atomic(c, E, ids)
        section_effects(c, E, ids, media)
        section_nulls_ranges(c, E, ids)
        section_parts(c, E, ids)
        section_parallel8(c, E, ids)
        section_remove(c, E, media, ids, log_path)
        section_fps30(c, E, p30, media)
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
