#!/usr/bin/env python3
"""MCP behaviour around the Colour workspace (grading flow).

Run: tests/mcp/run_mcp_test.sh test_mcp_colour.py        (GCS_GL_TIMELINE=1|0)

  a  preview_frame `times` (3 frames) after set_clip_grade, nobody touching
     anything, in the Editing and in the Colour workspace (node thumbnails
     re-seek the held frame there): all frames delivered, playhead restored
  b2 same-position refresh seeks and edits by another session during a look are NOT a user move
  b  a REAL user move during a multi-frame look still ends it with
     interrupted / user_moved and the playhead stays where the user put it
  c  preview_frame without a time right after set_clip_grade: the frame (it
     waits for the preroll), never preview_unavailable
  d  get_status selection / colour: follows the timeline selection, null
     outside the Colour workspace, nodeId follows the node editor selection
"""
import json
import os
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

FAILS = []
PASSES = [0]
P = "root.timelinePanelRef"
E = "root.timelineEngineRef"
WS = "editingWorkspaceLoader.item"


def check(cond, what):
    if cond:
        PASSES[0] += 1
        log(f"  ok   {what}")
    else:
        FAILS.append(what)
        log(f"  FAIL {what}")
    return cond


def call(c, name, args=None, timeout=40.0):
    data, is_err, _raw = c.call_tool(name, args if args is not None else {}, timeout=timeout)
    return data, is_err


def look(c, args=None, timeout=40.0):
    t0 = time.monotonic()
    r = c.request("tools/call", {"name": "preview_frame", "arguments": args or {}}, timeout)
    dt = time.monotonic() - t0
    res = r["result"]
    text = next((x["text"] for x in res["content"] if x["type"] == "text"), None)
    data = res.get("structuredContent")
    if data is None and text:
        data = json.loads(text)
    n_img = sum(1 for x in res["content"] if x["type"] == "image")
    return data, bool(res.get("isError")), n_img, dt


def err(d):
    return (d or {}).get("error", {}).get("code")


def idle(inst):
    wait_until(lambda: inst.eval(f"{E} && {E}.commitStats().inFlight === false && {E}.previewSettled()"), 30, "engine idle")


def grade(gain):
    return {"enabled": True, "nodes": [{"id": "n1", "type": "corrector", "label": "A", "params": {"gain-master": gain}},
                                       {"id": "n2", "type": "corrector", "label": "B", "params": {"saturation": 1.1}}]}


def set_grade(c, gain):
    d, e = call(c, "set_clip_grade", {"clipId": "k1", "grade": grade(gain)})
    check(not e, f"set_clip_grade gain {gain}")


def workspace(A, name):
    A.exec(f'root.currentWorkspace = "{name}"; return true;')
    wait_until(lambda: A.eval("root.currentWorkspace") == name, 10, f"{name} workspace")
    A.settle()
    idle(A)


def times_args(frames):
    return {"times": [{"time_frame": f} for f in frames], "maxDimension": 160}


def multi_look(c, A, tag, rounds=4):
    for i in range(rounds):
        call(c, "set_playhead", {"position_frame": 150})
        idle(A)
        set_grade(c, 1.0 + 0.05 * (i + 1))
        ms0 = A.eval(f"{E}.position")
        d, e, n, dt = look(c, times_args([130, 150 + i, 170]))
        got = [f["frame"] for f in d["frames"]] if not e else None
        check(not e and n == 3 and d["playheadRestored"] is True and A.eval(f"{E}.position") == ms0,
              f"{tag} round {i}: 3 frames {got}, playhead restored ({err(d) if e else 'ok'}, {dt:.2f} s)")
        if e:
            log(f"    {d}")
        idle(A)


def section_multi(c, A):
    log("== a: times[] after set_clip_grade, nobody touching anything")
    workspace(A, "Editing")
    multi_look(c, A, "Editing")
    # the Colour workspace with the clip selected + its node thumbnails
    A.exec(f'{P}.selectOnly("k1"); return true;')
    workspace(A, "Colour")
    A.exec(f'{P}.selectOnly("k1"); return true;')
    A.settle()
    idle(A)
    multi_look(c, A, "Colour")
    call(c, "set_playhead", {"position_frame": 150})
    idle(A)


def section_user_move(c, A):
    log("== b: a real user move during a look is still detected")
    call(c, "set_playhead", {"position_frame": 150})
    idle(A)
    out = {}

    def run():
        out["r"] = look(c, times_args([130, 190, 140, 200, 150, 210, 160, 220]))
    t = threading.Thread(target=run)
    t.start()
    try:
        time.sleep(0.12)
        A.exec(f"{E}.seek(9000); return true;")   # the user clicks the ruler
    finally:
        t.join(60)
    d, e, n, dt = out["r"]
    check(e and err(d) == "interrupted" and d["error"]["details"].get("restoreSkippedReason") == "user_moved"
          and d["error"]["details"].get("playheadRestored") is False,
          f"user seek mid-look -> interrupted / user_moved, not restored ({err(d)} {d.get('error', {}).get('details')})")
    pos = A.eval(f"{E}.position")
    check(abs(pos - 9000) < 60, f"the playhead stays where the user put it ({pos} ms)")
    idle(A)
    call(c, "set_playhead", {"position_frame": 150})
    idle(A)


def section_not_a_move(c, A, c2):
    log("== b2: refresh seeks / AI edits during a look are not a user move")
    frames = [130, 190, 140, 200, 150, 210, 160, 220]
    # (1) the QML refresh helpers re-seek the held frame (same position)
    for what, poke in (
            ("same-position seek (LiveRefresh / thumbnails)", lambda: A.exec(f"{E}.seek({E}.position); return true;")),
            ("grade edit from another session", lambda: call(c2, "set_clip_grade", {"clipId": "k1", "grade": grade(1.3)}))):
        call(c, "set_playhead", {"position_frame": 150})
        idle(A)
        ms0 = A.eval(f"{E}.position")
        out = {}

        def run():
            out["r"] = look(c, times_args(frames))
        t = threading.Thread(target=run)
        t.start()
        pokes = 0
        try:
            time.sleep(0.03)
            while t.is_alive() and pokes < 60:   # keep poking for as long as the look runs
                poke()
                pokes += 1
                time.sleep(0.02)
        finally:
            t.join(60)
        d, e, n, dt = out["r"]
        check(pokes >= 1, f"{what}: poked {pokes} times while the look ran")
        check(not e and n == len(frames) and d["playheadRestored"] is True and A.eval(f"{E}.position") == ms0,
              f"{what} mid-look: all {len(frames)} frames, playhead restored ({err(d) if e else 'ok'}"
              f"{'; ' + str(d.get('error', {}).get('details')) if e else ''})")
        idle(A)


def section_no_time(c, A):
    log("== c: no time right after set_clip_grade")
    for i in range(5):
        set_grade(c, 1.0 + 0.07 * (i + 1))
        d, e, n, dt = look(c, {"maxDimension": 160})
        check(not e and n == 1, f"no-time look right after an edit {i} ({err(d) if e else 'ok'}, {dt:.2f} s)")
        if e:
            check(err(d) != "preview_unavailable", f"  not preview_unavailable ({d})")


def section_status(c, A):
    log("== d: get_status selection / colour")
    workspace(A, "Editing")
    A.exec(f'{P}.selectOnly(""); return true;')
    A.settle()
    s = call(c, "get_status")[0]
    check(s["selection"] == {"clipId": "", "clipIds": []} and s["colour"] is None,
          f"nothing selected, Editing: selection empty, colour null ({s['selection']}, {s['colour']})")
    A.exec(f'{P}.selectOnly("r1"); return true;')
    A.settle()
    s = call(c, "get_status")[0]
    check(s["selection"]["clipId"] == "r1" and s["selection"]["clipIds"] == ["r1"] and s["colour"] is None,
          f"r1 selected: selection follows, colour null ({s['selection']})")
    A.exec(f'{P}.selectedClipIds = ["r1", "b1"]; {P}.selectedClipId = "b1"; return true;')
    A.settle()
    s = call(c, "get_status")[0]
    check(s["selection"]["clipId"] == "b1" and sorted(s["selection"]["clipIds"]) == ["b1", "r1"],
          f"two selected: clipIds lists both ({s['selection']})")
    A.exec(f'{P}.selectOnly("k1"); return true;')
    # a two-node grade so the node editor has something to select
    set_grade(c, 1.2)
    workspace(A, "Colour")
    A.exec(f'{P}.selectOnly("k1"); return true;')
    A.settle()
    s = call(c, "get_status")[0]
    check(s["workspace"] == "Colour" and s["colour"] is not None and s["colour"]["clipId"] == "k1"
          and s["selection"]["clipId"] == "k1", f"Colour workspace: colour.clipId is the graded clip ({s['colour']})")
    ne = f"{WS}.colourLayout.nodeEditor"
    nodes = A.eval(f"JSON.stringify({ne}.nodes.map(function(n){{return n.id}}))")
    log(f"    node editor nodes: {nodes}")
    check(s["colour"]["nodeId"] == A.eval(f"{ne}.selectedNodeId"),
          f"colour.nodeId == the node editor's selected node ({s['colour']['nodeId']!r})")
    for nid in ("n1", "n2", "n1"):
        A.exec(f'{ne}.select("{nid}"); return true;')
        A.settle()
        s = call(c, "get_status")[0]
        check(s["colour"]["nodeId"] == nid, f"node {nid} selected in the editor -> colour.nodeId {s['colour']['nodeId']!r}")
    workspace(A, "Editing")
    s = call(c, "get_status")[0]
    check(s["colour"] is None, "back in Editing: colour null again")


def make_tagged(d, name="tagged.mp4", plain=False):
    """A small mp4 made with the project-local GStreamer: bt2020 colorimetry and
    camera tags (DJI style comment, make, model, encoder)."""
    import glob
    import subprocess
    g = os.environ.get("GCS_GST_PREFIX") or "/home/hygy/work/GPU-Cine-Studio/gstreamer/install"
    lib = glob.glob(g + "/lib/*-linux-gnu") or [g + "/lib"]
    env = dict(os.environ, GST_PLUGIN_SYSTEM_PATH_1_0=lib[0] + "/gstreamer-1.0", GST_PLUGIN_PATH="",
               LD_LIBRARY_PATH=lib[0], GST_REGISTRY=os.path.join(d, "reg.bin"))
    out = os.path.join(d, name)
    tags = 'tags="comment=\\"Type=D-Log M, HQ=Normal, RS=On\\",device-manufacturer=DJI,device-model=OsmoTest,encoder=TestEnc"'
    argv = ["videotestsrc", "num-buffers=25", "!", "video/x-raw,format=I420,width=160,height=90,framerate=25/1,colorimetry=bt2020",
            *([] if plain else ["!", "taginject", tags]), "!", "x264enc", "!", "h264parse", "!", "mp4mux", "!", "filesink", "location=" + out]
    subprocess.run([g + "/bin/gst-launch-1.0", "-q", *argv], env=env, check=True)
    return out


def make_dji_udta(d):
    """Like DJI's own files: no make/model tags the demuxer knows, only a bare
    moov/udta "\xa9mdl" atom with the model text (qtdemux ignores it)."""
    import struct
    src = make_tagged(d, "plain.mp4", plain=True)
    data = bytearray(open(src, "rb").read())
    pos, moov = 0, None
    while pos + 8 <= len(data):
        size, typ = struct.unpack(">I4s", data[pos:pos + 8])
        if typ == b"moov":
            moov = (pos, size)
        pos += size
    assert moov and moov[0] + moov[1] == len(data), "moov must be the last box"
    txt = b"DJI Osmo Action\0\0\0\0"
    mdl = struct.pack(">I4s", 8 + len(txt), b"\xa9mdl") + txt
    udta = struct.pack(">I4s", 8 + len(mdl), b"udta") + mdl
    data[moov[0]:moov[0] + 4] = struct.pack(">I", moov[1] + len(udta))
    data += udta
    out = os.path.join(d, "dji_udta.mp4")
    open(out, "wb").write(bytes(data))
    return out


def section_colour_info(c, A, media):
    log("== e: get_bin_item / get_clip colour info (GStreamer discovery)")
    d, e = call(c, "import_media", {"paths": [media], "waitForMetadata_s": 20})
    check(not e, f"import_media ({d if e else 'ok'})")
    items = d.get("items") or []
    item_id = items[0]["itemId"] if items else None
    check(item_id is not None, "imported item id")
    b, e = call(c, "get_bin_item", {"itemId": item_id})
    it = b["item"]
    col, tags = it.get("colour") or {}, it.get("tags") or {}
    check(not e and col.get("colorimetry") == "bt2020" and col.get("primaries") == "bt2020"
          and col.get("matrix") == "bt2020" and col.get("bitDepthLuma") == 8 and col.get("chromaFormat") == "4:2:0",
          f"colour from the caps: {col}")
    check(col.get("primariesIso") == 9 and col.get("matrixIso") == 9 and col.get("range") in ("limited", "full", None),
          "H.273 codes for bt2020")
    check(tags.get("comment") == "Type=D-Log M, HQ=Normal, RS=On"
          and tags.get("commentFields") == {"Type": "D-Log M", "HQ": "Normal", "RS": "On"},
          f"raw comment + parsed fields: {tags.get('comment')!r}")
    check(tags.get("cameraMake") in ("DJI", None) and tags.get("encoder") is not None,
          f"make / model / encoder tags: {tags}")
    md = it["metadata"]
    check(bool(md.get("creationTime")) and bool(md.get("encoder")),
          f"metadata.creationTime / encoder filled ({md.get('creationTime')!r}, {md.get('encoder')!r})")
    udm = make_dji_udta(os.path.dirname(media))
    r3, _e = call(c, "import_media", {"paths": [udm], "waitForMetadata_s": 20})
    t3 = call(c, "get_bin_item", {"itemId": r3["items"][0]["itemId"]})[0]["item"].get("tags") or {} if r3.get("items") else {}
    check(t3.get("cameraModel") == "DJI Osmo Action", f"camera model from a bare udta \\xa9mdl atom (DJI): {t3.get('cameraModel')!r}")
    dji = os.environ.get("GCS_TEST_REAL_CLIP", "")   # optional real camera clip, read-only, local only
    if dji and os.path.exists(dji):
        r2, _e = call(c, "import_media", {"paths": [dji], "waitForMetadata_s": 30})
        if r2.get("items"):
            b2 = call(c, "get_bin_item", {"itemId": r2["items"][0]["itemId"]})[0]["item"]
            log(f"    real clip colour: {json.dumps(b2.get('colour'))}")
            log(f"    real clip tags: {json.dumps(b2.get('tags'))}")
            log(f"    real clip metadata: {json.dumps(b2.get('metadata'))}")
    # get_clip: put it on the timeline
    r, e = call(c, "add_clip", {"binItemId": item_id, "trackId": "V1", "start_s": 20.0, "audio": False})
    cid = ((r or {}).get("created") or {}).get("clips", [None])[0]
    if cid:
        g, e = call(c, "get_clip", {"clipId": cid})
        check(not e and g["clip"].get("sourceColour", {}).get("colorimetry") == "bt2020"
              and g["clip"]["sourceTags"]["comment"].startswith("Type=D-Log M"),
              "get_clip: sourceColour / sourceTags")
        tcl = call(c, "get_clip", {"clipId": "k1"})[0]["clip"]
        check(tcl.get("sourceColour", {}).get("colorimetry") is not None, "get_clip on a fixture clip has sourceColour too")
    else:
        check(False, f"add_clip failed: {r}")


def section_param_validation(c, A):
    log("== e: corrector params outside their range / unknown names are refused with the name and range")
    def one(params):
        g = {"enabled": True, "nodes": [{"id": "n1", "type": "corrector", "params": params}]}
        d, e = call(c, "set_clip_grade", {"clipId": "k1", "grade": g})
        msg = ((d or {}).get("error") or {}).get("message", "")
        return e, err(d), msg
    for params, words in (({"gain-master": 20}, ["gain-master", "0..16", "20"]),
                          ({"temperature": -6}, ["temperature", "-5..5"]),
                          ({"lum-mix": 150}, ["lum-mix", "0..100"]),
                          ({"hue": "warm"}, ["hue", "-180..180"]),
                          ({"gain-red": 1.1}, ["unknown corrector parameter gain-red", "gain-r"])):
        e, code, msg = one(params)
        check(e and code == "invalid_argument" and all(w in msg for w in words), f"refused {params}: {msg}")
    e, code, msg = one({"gain-master": 16, "temperature": 5, "lum-mix": 0, "hue": -180, "shadows": 100})
    check(not e, f"range ends accepted ({msg})")
    # qualifier / windows (the matte): field name + range in the message
    for params, words in (({"qualifier": {"mode": "hsv"}}, ["qualifier.mode", "hsl"]),
                          ({"qualifier": {"hue": {"on": True, "center": 130}}}, ["qualifier.hue.center", "0..100"]),
                          ({"qualifier": {"lum": {"on": "yes"}}}, ["qualifier.lum.on", "true or false"]),
                          ({"qualifier": {"colour": {}}}, ["unknown field qualifier.colour"]),
                          ({"windows": [{"type": "star"}]}, ["windows[0].type", "circle"]),
                          ({"windows": [{"type": "circle", "opacity": 120}]}, ["windows[0].opacity", "0..100"]),
                          ({"windows": [{"type": "polygon", "points": [[0, 0], [1]]}]}, ["windows[0].points"]),
                          ({"windows": [{"type": "circle", "on": True}] * 17}, ["at most 16 windows"])):
        e, code, msg = one(params)
        check(e and code == "invalid_argument" and all(w in msg for w in words), f"refused {params}: {msg}")
    e, code, msg = one({"gain-master": 1.5,
                        "qualifier": {"mode": "hsl", "invert": False, "hue": {"on": True, "center": 30, "width": 20, "soft": 5},
                                      "finesse": {"blackClip": 10, "whiteClip": 90}},
                        "windows": [{"type": "circle", "on": True, "size": 40, "pan": 30, "tilt": 70, "soft1": 10},
                                    {"type": "polygon", "on": True, "points": [[-0.5, -0.5], [0.5, -0.5], [0, 0.5]]}]})
    check(not e, f"a qualifier + windows corrector is accepted ({msg})")
    # the Key palette's values and the key side of the graph
    for params, words in (({"key": {"outGain": 5}}, ["key.outGain", "0..4"]), ({"key": {"inBlurHV": -101}}, ["key.inBlurHV", "-100..100"]),
                          ({"key": {"inMask": 1}}, ["key.inMask", "true or false"]), ({"key": {"gain": 1}}, ["unknown field key.gain"]),
                          ({"qualifier": {"finesse": {"morph": "melt"}}}, ["morph", "shrink"])):
        e, code, msg = one(params)
        check(e and code == "invalid_argument" and all(w in msg for w in words), f"refused {params}: {msg}")

    def keys(mixers, klinks, **extra):
        g = {"nodes": [{"id": "n1", "type": "corrector"}, {"id": "n2", "type": "corrector", "params": {"key": {"outGain": 0.5}}},
                       {"id": "l", "type": "lut3d"}], "keyMixers": mixers, "keyLinks": klinks and [dict(zip(("from", "to", "port"), x)) for x in klinks]}
        g.update(extra)
        d, e = call(c, "set_clip_grade", {"clipId": "k1", "grade": g})
        return e, err(d), ((d or {}).get("error") or {}).get("message", "")
    two = [{"id": "km1", "x": 1, "y": 2, "params": {"inputs": [{}, {"mode": "intersect", "invert": True}]}}]
    for mixers, links, words in ((two, [("n2", "n1", 0)], ["cycle"]),              # n1 -> n2 is a picture link
                                 (two, [("n1", "km1", 0), ("km1", "km1", 1)], ["cycle"]),
                                 ([], [("n1", "km1", 0)], ["km1", "not a corrector"]), ([], [("l", "n2", 0)], ["not a corrector"]),
                                 ([], [("n1", "n2", 1)], ["one key input"]),
                                 (two, [("n1", "km1", 0), ("n2", "km1", 0)], ["already has a link"]),
                                 ([{"id": "n1"}], [], ["duplicate node id n1"])):
        e, code, msg = keys(mixers, links)
        check(e and code == "invalid_argument" and all(w in msg for w in words), f"refused key links {links}: {msg}")
    e, code, msg = keys(two, [("n1", "km1", 0), ("n1", "km1", 1), ("km1", "n2", 0)])
    got = call(c, "get_clip", {"clipId": "k1"})[0]["clip"].get("grade") or {}
    e2, _code, msg2 = keys(None, None, links=[{"from": "src", "to": "n1"}, {"from": "n1", "to": "out"}])
    g2 = call(c, "get_clip", {"clipId": "k1"})[0]["clip"].get("grade") or {}
    check(not e2 and "keyMixers" not in g2 and "keyLinks" not in g2, f"keyMixers / keyLinks null = none ({msg2})")
    check(not e and got.get("keyMixers") == two and len(got.get("keyLinks") or []) == 3, f"key mixer + key links are accepted and read back ({msg})")


def main():
    fx_dir = tempfile.mkdtemp(prefix="colx.", dir=RUN_DIR)
    pa, _pb = preview_fixture.make(fx_dir)
    mcp_env.remove_autosaves(fx_dir)
    log(f"GCS_GL_TIMELINE={os.environ.get('GCS_GL_TIMELINE')}")
    A = Instance("A").start().wait_mcp()
    c = McpStdioClient(relay_cmd("--pid", str(A.pid)), env=relay_env(),
                       stderr_path=os.path.join(OUT_DIR, "mcp_colour_A.stderr.log"))
    c.initialize(name="claude-code")
    c2 = McpStdioClient(relay_cmd("--pid", str(A.pid)), env=relay_env(),
                        stderr_path=os.path.join(OUT_DIR, "mcp_colour_A2.stderr.log"))
    c2.initialize(name="claude-code")
    try:
        A.load_project(pa, 3)
        A.settle()
        idle(A)
        section_multi(c, A)
        section_user_move(c, A)
        section_not_a_move(c, A, c2)
        section_no_time(c, A)
        section_status(c, A)
        section_colour_info(c, A, make_tagged(fx_dir))
        section_param_validation(c, A)
    finally:
        c.close()
        c2.close()
        A.quit()
        mcp_env.remove_autosaves(fx_dir)
    log("")
    log(f"=== {PASSES[0]} passed, {len(FAILS)} failed ===")
    for f in FAILS:
        log(f"  FAIL {f}")
    sys.exit(1 if FAILS else 0)


if __name__ == "__main__":
    main()
