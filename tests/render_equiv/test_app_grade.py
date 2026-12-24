#!/usr/bin/env python3
"""In-app check of the colour grade (Colour tab data model): a clip's
{"type":"grade", nodes:[...], links:[...]} entry runs after its effect list
as ONE node-graph element (gccgradegraph in GL mode / gcsgradegraph in CPU
mode, effect id = the grade's id, its "graph" property = the nodes + links),
and every other effect writer keeps the grade untouched. Run through
run_app.sh (own Xephyr display, throwaway config, null audio, silent
synthetic media):

    RE_TEST_SCRIPT=$PWD/tests/render_equiv/test_app_grade.py \\
        [GCS_GL_TIMELINE=0] tests/render_equiv/run_app.sh grade

Checks (one JSON line each, exit 0 only if all pass):
  - the flattened chains are built (list ids, then ONE "grade" entry of type
    gradegraph even when stored first, disabled grade -> inactive, path gpu
    in GL mode / cpu in CPU mode; the graph param carries the nodes, links
    and the LUT path; CPU mode: no GL element in the grade's bin)
  - preview vs export (x264enc) with a BRANCHED grade (c1: two branches into
    a layer mixer) and a serial one with a LUT (c2, old shape without
    links): L1 tap == grab in GL mode, L2 PSNR >= 45 against the preview's
    codec-free 4:2:0 reference, in both modes
  - live updates without a rebuild: node param, grade enable, node enable,
    link change, node add/remove, TimelineEngine.setClipGradeLive() during a
    "drag"; only grade add/remove rebuild; undo/redo
  - node thumbnails (setGradeNodeThumbs): an atlas per node on the path,
    preview pixel-identical with thumbnails on, new atlas on a param change,
    <= 4/s while playing, none after switching off, image://nodethumb serves
    the cells
  - Effect Stack (inspector toggle/move/remove, preset add) and the MCP
    tools (set_clip_effects/add_effect/remove_effect/add_clip copy) keep
    the grade; set_clip_effects validates a grade entry
  - setClipGrade undo; save/load round trip; split keeps the grade on both
    halves
"""
import copy
import json
import os
import re
import shutil
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.append(os.path.join(HERE, "..", "ui"))  # after stdlib: tests/ui has an inspect.py
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, ".."))
from gcs_api import GcsApi  # noqa: E402
import compare  # noqa: E402
import test_app_render as R  # noqa: E402  (grab/render helpers, same env)
import common_project  # noqa: E402

WORK = os.environ["RE_APP_WORK"]
MEDIA = os.environ["RE_MEDIA"]
TAP = os.environ["GCS_RENDER_TAP"]
FRAMES = [int(x) for x in os.environ["GCS_RENDER_TAP_FRAMES"].split(",")]
APP_LOG = os.environ.get("GCS_APP_LOG", "")
W, H, FPS = R.W, R.H, R.FPS
P = R.P
E = R.E
WS = "editingWorkspaceLoader.item"
check = R.check


def write_cube(path, n=9):
    """A warm, slightly crushed 3D LUT (r fastest), DOMAIN 0..1."""
    lines = ["TITLE \"grade test\"", f"LUT_3D_SIZE {n}"]
    for b in range(n):
        for g in range(n):
            for r in range(n):
                x = [r / (n - 1), g / (n - 1), b / (n - 1)]
                y = [min(1.0, x[0] * 1.08 + 0.02), x[1] ** 1.1, x[2] * 0.85]
                lines.append(" ".join(f"{v:.6f}" for v in y))
    with open(path, "w") as f:
        f.write("\n".join(lines) + "\n")


# Matte (qualifier / windows, E1) on two of the graded clips: preview == export covers it too.
MATTE_Q = {"mode": "lum", "invert": False, "finesse": {"blackClip": 0, "whiteClip": 100},
           "lum": {"on": True, "low": 30, "high": 80, "lsoft": 10, "hsoft": 10}}
MATTE_CIRCLE = {"type": "circle", "on": True, "invert": False, "size": 45, "aspect": 50, "pan": 40, "tilt": 55,
                "rotate": 0, "opacity": 100, "soft1": 12}
MATTE_STAR = {"type": "polygon", "on": True, "invert": True, "size": 60, "aspect": 50, "pan": 55, "tilt": 45,
              "rotate": 15, "opacity": 100, "soft1": 4,
              "points": [[0, -0.5], [0.15, -0.1], [0.5, -0.05], [0.2, 0.15], [0.3, 0.5], [0, 0.28], [-0.3, 0.5],
                         [-0.2, 0.15], [-0.5, -0.05], [-0.15, -0.1]]}


def check_matte_effect(api, g, grabs):
    """The mattes on c1 (frame 0) / c2 (frame 1) really change the picture (else preview == export
    would pass on a matte that does nothing), and putting the grade back restores the frame."""
    import numpy as np
    for cid, fr in (("c1", FRAMES[0]), ("c2", FRAMES[1])):
        bare = copy.deepcopy(g[cid])
        for n in bare["nodes"]:
            (n.get("params") or {}).pop("qualifier", None)
            (n.get("params") or {}).pop("windows", None)
        api.eval(f'{E}.setClipGradeLive("{cid}", {json.dumps(json.dumps(bare))})')
        idle(api)
        a = grab(api, fr, f"matte_off_{cid}.rgba").astype(int)
        api.eval(f'{E}.setClipGradeLive("{cid}", {json.dumps(json.dumps(g[cid]))})')
        idle(api)
        b = grab(api, fr, f"matte_on_{cid}.rgba").astype(int)
        ref = read_rgba(grabs[fr]).astype(int)
        changed = float((np.abs(a[..., :3] - ref[..., :3]).max(axis=2) > 8).mean())
        back = int(np.abs(b[..., :3] - ref[..., :3]).max())
        check(f"matte on {cid} changes part of the picture (not all, not none); grade back = same frame",
              0.05 < changed < 0.95 and back <= 1, {"changed_fraction": round(changed, 3), "back_max": back})


def corrector(nid, params, enabled=True):
    return {"id": nid, "type": "corrector", "enabled": enabled, "label": "", "params": params}


def grades(lut):
    return {
        # branched: src -> n1 -> m1 port 0 (bottom), src -> n2 -> m1 port 1
        # (softlight 0.7) -> out
        "c1": {"id": "grade", "type": "grade", "enabled": True, "nodes": [
            # a corrector with its own LUT (params.lut): corrector -> lut3d in the engine graph only
            corrector("n1", {"lift-master": 0.04, "gain-r": 1.15, "saturation": 1.3, "contrast": 1.2,
                             "lut": lut, "lutIntensity": 0.7, "composite-mode": "multiply",
                             # + keyed by n2's key through a Key Mixer (keyLinks below)
                             "key": {"inInvert": True, "inBlurR": 10, "inGain": 0.9, "outOffset": 0.05}}),
            # + a matte (E1): soft luminance qualifier x soft circle window - only that part is corrected,
            # by the node's LUT too
            corrector("n2", {"curve-points": "m:0,0;0.25,0.2;0.75,0.82;1,1|b:0,0.03;1,0.95", "saturation": 0.4,
                             "lut": lut, "lutIntensity": 0.6,
                             "qualifier": dict(MATTE_Q, finesse=dict(MATTE_Q.get("finesse", {}), denoise=40, morph="grow",
                                                             radius=10, blurRadius=8, midtone=90, postFilter=50)),
                             "windows": [MATTE_CIRCLE]}),
            {"id": "m1", "type": "layer", "enabled": True, "label": "", "params": {"mode": "softlight", "opacity": 0.7}}],
            "links": [{"from": "src", "to": "n1", "port": 0}, {"from": "src", "to": "n2", "port": 0},
                      {"from": "n1", "to": "m1", "port": 0}, {"from": "n2", "to": "m1", "port": 1},
                      {"from": "m1", "to": "out", "port": 0}],
            "keyMixers": [{"id": "km1", "x": 90, "y": 200, "params": {"inputs": [{"mode": "add"}, {"mode": "subtract"}]}}],
            "keyLinks": [{"from": "n2", "to": "km1", "port": 0}, {"from": "km1", "to": "n1", "port": 0}]},
        # stored FIRST in the array: must still run after the list
        "c2": {"id": "grade", "type": "grade", "enabled": True, "nodes": [
            # + the Resolve-style adjustment controls (hue, lum mix, color boost, shadows/highlights)
            corrector("n1", {"temperature": 0.6, "gamma-master": 0.2, "hue": 25, "lum-mix": 100,
                             "color-boost": 40, "shadows": 30, "highlights": -30,
                             "mid-detail": 40, "composite-mode": "softlight",
                             # + an inverted soft star (polygon) window: everything but the star
                             "windows": [MATTE_STAR]}),
            {"id": "n2", "type": "lut3d", "enabled": True, "params": {"lut-file": lut, "intensity": 0.8}},
            corrector("n3", {"saturation": 0.0}, enabled=False)]},
        # whole grade off: nodes built inactive
        "c3": {"id": "grade", "type": "grade", "enabled": False, "nodes": [
            corrector("n1", {"saturation": 0.0, "gain-master": 0.5})]},
    }


def list_fx(cid):
    fx = lambda t, p: {"id": f"fx_{t}_{cid}", "type": t, "name": t, "enabled": True, "params": p}
    return {"c1": [fx("gamma", {"gamma": 1.2})],
            "c2": [fx("colorbalance", {"saturation": 1.4})],
            "c3": [],
            "c4": [fx("colorbalance", {"saturation": 1.4, "brightness": 0.05})]}[cid]


def stored_effects(cid, g):
    lst, gr = list_fx(cid), g.get(cid)
    if not gr:
        return lst
    return [gr] + lst if cid == "c2" else lst + [gr]


def flat_ids(cid, g):
    gr = g.get(cid)
    return [e["id"] for e in list_fx(cid)] + (["grade"] if gr and gr["nodes"] else [])


def make_project(d):
    os.makedirs(d, exist_ok=True)
    lut = os.path.join(d, "warm.cube")
    write_cube(lut)
    g = grades(lut)
    for f in os.listdir(d):
        if ".autosave" in f or f.endswith(".bak"):
            os.remove(os.path.join(d, f))

    def clip(cid, name, start):
        return {"clipId": cid, "trackId": "V1", "itemName": name,
                "itemPath": "file://" + os.path.join(MEDIA, name),
                "startTime": start, "durationSeconds": 4.0, "sourceOffset": 0.0,
                "hasVideo": True, "hasAudio": False, "hasTransition": False,
                "transitionDuration": 0, "transitionType": "", "transitionCutOffset": 0,
                "transitionOriginalBId": "", "transitionOriginalStartB": 0,
                "transitionAudioTrimA": 0, "linkGroupId": "", "linkedClipId": "",
                "isLinked": False, "sourceItemId": "item_" + name, "waveformPath": "",
                "effects": json.dumps(stored_effects(cid, g)), "clipKind": "", "titleParams": ""}

    clips = [clip("c1", "pic.mp4", 0.0), clip("c2", "bars.mp4", 4.0),
             clip("c3", "full.mp4", 8.0), clip("c4", "pic.mp4", 12.0)]
    src = [{"audioChannels": 0, "duration": "00:00:04.00", "id": "item_" + n,
            "metadata": {"duration": "00:00:04.00", "hasAudioStream": False, "frameRate": "25.00 fps",
                         "resolution": "640x360", "videoCodec": "H.264"},
            "name": n, "path": "file://" + os.path.join(MEDIA, n), "type": "video"}
           for n in ("pic.mp4", "bars.mp4", "full.mp4")]
    tr = lambda tid, typ: {"trackId": tid, "type": typ, "name": "", "disabled": False, "hidden": False,
                           "muted": False, "volume": 1, "solo": False, "pan": 0, "locked": False}
    proj = {"version": "1.0",
            "projectSettings": {"fileName": "grade.gpucs", "location": d, "name": "grade", "description": "",
                                "profile": {"width": W, "height": H, "fps": "25.00"},
                                "videoTracks": 1, "audioTracks": 1,
                                "thumbnails": {"video": False, "audio": False}, "decoder": "auto",
                                "proxy": {"enabled": False, "targetResolution": "960x540",
                                          "activeResolution": "Original (no proxy)", "format": "h264_intra",
                                          "pauseDuringPlayback": False, "computeDevice": ""},
                                "clipFitting": {"scaling": "fit", "anchorH": "center", "anchorV": "center"},
                                "renderQuality": {}, "currentWorkspace": "Editing"},
            "projectBin": {"sourceFiles": src},
            "editing": {"clips": clips, "tracks": [tr("V1", "video"), tr("A1", "audio")],
                        "pixelsPerSecond": 60, "totalSeconds": 20, "masterVolume": 1,
                        "rippleAllTracks": False},
            "audio": {}, "effects": {}}
    path = os.path.join(d, "grade.gpucs")
    with open(path, "w") as f:
        json.dump(common_project.to_timelines(proj), f, indent=2)
    return path, len(clips), g


def stats(api):
    return api.eval(f"{E}.commitStats()")


def idle(api):
    R.wait_until(lambda: api.eval(f"{E}.commitStats().inFlight === false && !{E}.isSeeking()"), 30, "idle")


def debug(api, cid):
    return api.eval(f"{E}.clipEffectsDebug({json.dumps(cid)})") or []


def pvalue(api, cid, eid, param):
    return api.eval(f"{E}.clipEffectParamDebug({json.dumps(cid)}, {json.dumps(eid)}, {json.dumps(param)}, [])")


def graph(api, cid, gid="grade"):
    """The built grade element's "graph" property, parsed (None if none)."""
    v = pvalue(api, cid, gid, "graph").get("value")
    return json.loads(v) if isinstance(v, str) and v else None


def gnode(api, cid, nid):
    gr = graph(api, cid) or {"nodes": []}
    return next((n for n in gr["nodes"] if n["id"] == nid), None)


def gparam(api, cid, nid, param):
    """Drop-in for the old pvalue(api, cid, "grade/<nid>", param)."""
    n = gnode(api, cid, nid)
    return {"value": (n or {}).get("params", {}).get(param), "found": n is not None}


def grade_entry(api, cid):
    return next((d for d in debug(api, cid) if d["id"] == "grade"), None)


def grade_of(api, cid):
    return api.eval(f"{P}.clipGrade({json.dumps(cid)})")


def raw_effects(api, cid):
    return api.eval(f"{P}.clipEffectsRaw({json.dumps(cid)})")


def set_grade(api, cid, g, label="Edit grade"):
    return api.exec(f"return {P}.setClipGrade({json.dumps(cid)}, {json.dumps(g)}, {json.dumps(label)});")


def read_rgba(path):
    import numpy as np
    return np.fromfile(path, np.uint8).reshape(H, W, 4)


def mean_diff(a, b):
    import numpy as np
    return float(np.abs(a[..., :3].astype(int) - b[..., :3].astype(int)).mean())


def max_diff(a, b):
    import numpy as np
    return int(np.abs(a[..., :3].astype(int) - b[..., :3].astype(int)).max())


def grab(api, fr, name):
    p = os.path.join(WORK, name)
    R.grab(api, fr, p)
    return read_rgba(p)


# ------------------------------------------------------------------ checks

def check_chains(api, g, gl):
    want = "gpu" if gl else "cpu"
    for cid in ("c1", "c2", "c3", "c4"):
        dbg = debug(api, cid)
        # ges_clip_get_top_effects() lists the LAST processed effect first
        ids = [d["id"] for d in reversed(dbg)]
        exp = flat_ids(cid, g)
        ok = ids == exp
        info = {"ids": ids, "expected": exp, "debug": dbg}
        gr = g.get(cid)
        d = grade_entry(api, cid)
        if gr:
            fac = d["factories"] if d else []
            ok = ok and d["active"] is gr["enabled"] and d["type"] == "gradegraph" and d["path"] == want \
                and d["gldownloadCount"] == 0
            if gl:
                ok = ok and "gccgradegraph" in fac and "gcsgradegraph" not in fac
            else:
                gl_els = [f for f in fac if f.startswith("gl") or f.startswith("gcc")]
                ok = ok and "gcsgradegraph" in fac and not gl_els
            built = graph(api, cid)
            info["graph"] = built
            # a corrector with params.lut is flattened to corrector -> lut3d (<id>~lut) in the ENGINE graph only
            exp_nodes, n_lut = [], 0
            for n in gr["nodes"]:
                exp_nodes.append(n["id"])
                if n.get("type") == "corrector" and (n.get("params") or {}).get("lut"):
                    exp_nodes.append(n["id"] + "~lut"); n_lut += 1
            ok = ok and built is not None and sorted(n["id"] for n in built["nodes"]) == sorted(exp_nodes) \
                and ("links" in built) == ("links" in gr)
            if "links" in gr:
                ok = ok and len(built["links"]) == len(gr["links"]) + n_lut
            for n in built["nodes"] if built else []:
                lf = n.get("params", {}).get("lut-file")
                if lf:
                    ok = ok and os.path.isabs(lf) and os.path.exists(lf)
        check(f"chain {cid}: list then one gradegraph entry, path {want}", ok, info)
    if APP_LOG and not gl:
        text = open(APP_LOG, errors="replace").read()
        bad = [l for l in text.splitlines() if re.search(r"gccgrade|gcclut3d|glupload|glcolorconvert", l)
               and "register" not in l]
        check("CPU mode: no GL grade element mentioned in the log", not bad, {"lines": bad[:3]})


def check_render(api, gl):
    grabs = {}
    for fr in FRAMES:
        p = os.path.join(WORK, f"grab_{fr}.rgba")
        R.grab(api, fr, p)
        grabs[fr] = p
    out = os.path.join(WORK, "x264enc.mp4")
    if os.path.exists(out):
        os.remove(out)
    shutil.rmtree(TAP, ignore_errors=True)
    pos = R.log_pos()
    jid = R.start_render(api, out, "x264enc")
    text = R.log_tail_since(pos)
    res = R.job_result(text, jid)
    check("render x264enc", res == "eos" and os.path.exists(out), {"result": res})
    if res != "eos":
        return grabs
    dec = out + ".rgba"
    compare.decode(out, W, H, dec)
    for fr in FRAMES:
        gimg = compare.load(grabs[fr], W, H)
        tapf = os.path.join(TAP, f"render_{fr}.rgba")
        if gl:
            if os.path.exists(tapf):
                s = compare.stats(gimg, compare.load(tapf, W, H))
                check(f"L1 preview == export tap, frame {fr}", s["max"] <= 1 and max(s["mean_abs"]) <= 0.01
                      and s["alpha_min_a"] == 255 and s["alpha_min_b"] == 255, s)
            else:
                check(f"L1 preview == export tap, frame {fr}", False, {"error": "no tap frame"})
    l2 = {}
    for fr in FRAMES:
        b = compare.load(dec, W, H, fr)
        l2[fr] = (compare.stats(R.ref420(grabs[fr]), b), compare.stats(compare.load(grabs[fr], W, H), b))
    for fr in FRAMES:
        r, vp = l2[fr]
        ok = r["psnr"] >= 45 and max(abs(x) for x in r["mean_delta"]) < 0.5
        bar = "psnr>=45, |mean delta|<0.5"
        check(f"L2 preview vs export (x264), frame {fr}", ok,
              {"bar": bar, "vs_ref420_of_preview": r, "vs_preview": vp})
    os.remove(dec)
    return grabs


def check_live(api, g, grabs):
    fr = FRAMES[0]                       # inside c1
    base = read_rgba(grabs[fr])
    s0 = stats(api)

    # node param change -> SetParam of the graph (live-update checks: without the matte, so a node
    # switched off changes the whole picture, not just the selected part)
    g1 = copy.deepcopy(g["c1"])
    for n in g1["nodes"]:
        (n.get("params") or {}).pop("qualifier", None)
        (n.get("params") or {}).pop("windows", None)
    g1["nodes"][0]["params"]["gain-master"] = 1.4
    set_grade(api, "c1", g1)
    idle(api)
    s1 = stats(api)
    v = gparam(api, "c1", "n1", "gain-master")
    check("live: node param, no rebuild", s1["fullRebuilds"] == s0["fullRebuilds"]
          and s1["liveEffectUpdates"] == s0["liveEffectUpdates"] + 1 and abs((v.get("value") or 0) - 1.4) < 1e-9,
          {"before": s0, "after": s1, "param": v})
    img = grab(api, fr, "live_param.rgba")
    check("live: node param changed the picture", mean_diff(img, base) > 1.0, {"mean": mean_diff(img, base)})

    # grade off -> the element inactive, in place
    g2 = copy.deepcopy(g1)
    g2["enabled"] = False
    set_grade(api, "c1", g2)
    idle(api)
    s2 = stats(api)
    dbg = {d["id"]: d["active"] for d in debug(api, "c1")}
    check("live: grade disable, no rebuild", s2["fullRebuilds"] == s1["fullRebuilds"]
          and s2["liveEffectUpdates"] == s1["liveEffectUpdates"] + 1
          and dbg.get("grade") is False and dbg.get("fx_gamma_c1") is True,
          {"stats": s2, "active": dbg})
    off = grab(api, fr, "live_off.rgba")
    check("live: grade disable changed the picture", mean_diff(off, img) > 1.0, {"mean": mean_diff(off, img)})

    # grade back on -> same picture as before the toggle
    set_grade(api, "c1", g1)
    idle(api)
    s3 = stats(api)
    on = grab(api, fr, "live_on.rgba")
    check("live: grade enable round trip", s3["fullRebuilds"] == s2["fullRebuilds"] and max_diff(on, img) <= 1,
          {"stats": s3, "max": max_diff(on, img)})

    # node off -> only that node passes through (graph param)
    g4 = copy.deepcopy(g1)
    g4["nodes"][1]["enabled"] = False
    set_grade(api, "c1", g4)
    idle(api)
    s4 = stats(api)
    n1, n2 = gnode(api, "c1", "n1"), gnode(api, "c1", "n2")
    check("live: node disable, no rebuild", s4["fullRebuilds"] == s3["fullRebuilds"]
          and s4["liveEffectUpdates"] == s3["liveEffectUpdates"] + 1
          and n1 and n1["enabled"] is True and n2 and n2["enabled"] is False
          and (grade_entry(api, "c1") or {}).get("active") is True, {"stats": s4, "n1": n1, "n2": n2})
    img4 = grab(api, fr, "live_node_off.rgba")
    check("live: node disable changed the picture", mean_diff(img4, on) > 0.5, {"mean": mean_diff(img4, on)})

    # link change: out fed straight from n2 (the mixer and n1 drop out)
    g4b = copy.deepcopy(g4)
    g4b["nodes"][1]["enabled"] = True
    g4b["links"][4] = {"from": "n2", "to": "out", "port": 0}
    set_grade(api, "c1", g4b)
    idle(api)
    s4b = stats(api)
    links = (graph(api, "c1") or {}).get("links", [])
    check("live: link change, no rebuild", s4b["fullRebuilds"] == s4["fullRebuilds"]
          and s4b["liveEffectUpdates"] == s4["liveEffectUpdates"] + 1
          and {"from": "n2~lut", "to": "out", "port": 0} in links, {"stats": s4b, "links": links})
    img4b = grab(api, fr, "live_link.rgba")
    check("live: link change changed the picture", mean_diff(img4b, on) > 0.5, {"mean": mean_diff(img4b, on)})
    set_grade(api, "c1", g4)
    idle(api)

    # label / x / y only: no rebuild either (nothing the pipeline uses changed)
    g5 = copy.deepcopy(g4)
    g5["nodes"][0]["label"] = "Primary"
    g5["nodes"][0]["x"] = 10
    set_grade(api, "c1", g5)
    idle(api)
    s5 = stats(api)
    check("live: node label/x change, no rebuild", s5["fullRebuilds"] == s4["fullRebuilds"], {"stats": s5})

    # drag: setClipGradeLive (no model write)
    gd = copy.deepcopy(g5)
    gd["nodes"][0]["params"]["saturation"] = 0.2
    ok = api.eval(f'{E}.setClipGradeLive("c1", {json.dumps(json.dumps(gd))})')
    idle(api)
    s6 = stats(api)
    v = gparam(api, "c1", "n1", "saturation")
    check("drag: setClipGradeLive live, no rebuild, no model write",
          ok is True and abs((v.get("value") or 0) - 0.2) < 1e-9 and s6["fullRebuilds"] == s5["fullRebuilds"]
          and grade_of(api, "c1") == g5, {"ok": ok, "param": v})
    # cancel: the UI pushes the stored grade back live
    api.eval(f'{E}.setClipGradeLive("c1", {json.dumps(json.dumps(g5))})')
    idle(api)
    v = gparam(api, "c1", "n1", "saturation")
    check("drag cancel: stored value back in the element", abs((v.get("value") or 0) - 1.3) < 1e-9, {"param": v})
    set_grade(api, "c1", g5)             # (release of an unchanged value: a no-op)
    idle(api)

    # node add -> still live (the graph param), node in the graph
    g7 = copy.deepcopy(g5)
    g7["nodes"].append(corrector("n3", {"offset-b": 0.05}))
    g7["links"][-1] = {"from": "m1", "to": "n3", "port": 0}
    g7["links"].append({"from": "n3", "to": "out", "port": 0})
    s6 = stats(api)
    set_grade(api, "c1", g7)
    idle(api)
    s7 = stats(api)
    ids = [d["id"] for d in reversed(debug(api, "c1"))]
    check("node add: live, no rebuild, node in the graph", s7["fullRebuilds"] == s6["fullRebuilds"]
          and ids == ["fx_gamma_c1", "grade"] and gnode(api, "c1", "n3") is not None, {"ids": ids, "stats": s7})

    # undo / redo of setClipGrade: model AND element follow
    api.exec(f"{P}.undo(); return true;")
    idle(api)
    check("undo restores the previous grade (model and element)", grade_of(api, "c1") == g5
          and gnode(api, "c1", "n3") is None, {"grade": grade_of(api, "c1")})
    api.exec(f"{P}.redo(); return true;")
    idle(api)
    check("redo brings the node back (model and element)", grade_of(api, "c1") == g7
          and gnode(api, "c1", "n3") is not None, {"grade": grade_of(api, "c1")})

    # grade remove / add: the only rebuilds
    s8 = stats(api)
    set_grade(api, "c1", None, "Remove grade")
    idle(api)
    s9 = stats(api)
    ids = [d["id"] for d in reversed(debug(api, "c1"))]
    check("grade remove rebuilds, element gone", s9["fullRebuilds"] == s8["fullRebuilds"] + 1
          and ids == ["fx_gamma_c1"], {"ids": ids})
    set_grade(api, "c1", g["c1"])
    idle(api)
    s10 = stats(api)
    ids = [d["id"] for d in reversed(debug(api, "c1"))]
    check("grade add rebuilds, element back", s10["fullRebuilds"] == s9["fullRebuilds"] + 1
          and ids == ["fx_gamma_c1", "grade"], {"ids": ids})
    again = grab(api, fr, "live_back.rgba")
    check("back to the project's grade: same picture as at the start", max_diff(again, base) <= 1,
          {"max": max_diff(again, base)})
    return g


def thumbs_info(api, cid):
    return api.eval(f"{E}.gradeNodeThumbsInfo({json.dumps(cid)})") or {}


def check_thumbs(api, g, grabs, gl):
    fr = FRAMES[0]                       # inside c1
    base = read_rgba(grabs[fr])
    t0 = time.time()
    found = api.eval(f'{E}.setGradeNodeThumbs("c1", true)')
    R.wait_until(lambda: thumbs_info(api, "c1").get("rev", 0) > 0, 20, "first node thumbnails")
    first_s = time.time() - t0
    info = thumbs_info(api, "c1")
    check("thumbs: switched on (live, element found), first atlas while paused",
          found is True and info.get("ids") == ["src", "n1", "n1~lut", "n2", "n2~lut", "m1"]
          and info.get("cellW") == 128 and info.get("cellH") == 72,
          {"found": found, "ids": info.get("ids"), "cell": [info.get("cellW"), info.get("cellH")], "seconds": first_s})
    cells = info.get("cells", {})
    check("thumbs: cells hold pictures (src coloured, not black)",
          all(cells.get(k, {}).get("r", 0) + cells.get(k, {}).get("g", 0) > 10 for k in ("src", "n1", "n2", "m1"))
          and cells["src"]["chroma"] > 5, {"cells": cells})
    img = grab(api, fr, "thumbs_on.rgba")
    check("thumbs: preview pixel-identical with thumbnails on", max_diff(img, base) == 0,
          {"max": max_diff(img, base), "mean": mean_diff(img, base)})

    # node param change -> new atlas, n1's cell changes, src's does not
    rev0 = thumbs_info(api, "c1")["rev"]
    before = thumbs_info(api, "c1")["cells"]
    g1 = copy.deepcopy(g["c1"])
    g1["nodes"][0]["params"]["gain-master"] = 0.5
    set_grade(api, "c1", g1)
    idle(api)
    R.wait_until(lambda: thumbs_info(api, "c1").get("rev", 0) > rev0, 20, "thumbnails after a param change")
    time.sleep(0.5)
    after = thumbs_info(api, "c1")["cells"]
    dn1 = abs(after["n1"]["r"] - before["n1"]["r"]) + abs(after["n1"]["g"] - before["n1"]["g"])
    dsrc = abs(after["src"]["r"] - before["src"]["r"]) + abs(after["src"]["g"] - before["src"]["g"])
    check("thumbs: node param change -> new atlas, n1 changed, src not", dn1 > 10 and dsrc < 1.0,
          {"n1": [before["n1"], after["n1"]], "src_delta": dsrc})

    # image provider serves the cells
    sz = api.exec(f"""var it = Qt.createQmlObject('import QtQuick; Image {{ asynchronous: false; cache: false }}', root);
        it.source = "image://nodethumb/c1/n1/" + {E}.gradeNodeThumbsInfo("c1").rev;
        var r = [it.status, it.implicitWidth, it.implicitHeight]; it.destroy(); return r;""")
    check("thumbs: image://nodethumb/<clip>/<node>/<rev> serves the cell", sz == [1, 128, 72], {"image": sz})

    # playback: <= 4 atlases per second
    set_grade(api, "c1", g["c1"])
    idle(api)
    api.exec(f"{E}.seek(200); return true;")
    idle(api)
    time.sleep(0.5)
    r0 = thumbs_info(api, "c1")["rev"]
    api.exec(f"{E}.play(); return true;")
    t0 = time.time()
    time.sleep(2.5)
    api.exec(f"{E}.pause(); return true;")
    secs = time.time() - t0
    idle(api)
    time.sleep(0.5)
    n = thumbs_info(api, "c1")["rev"] - r0
    check("thumbs: <= 4 atlases per second while playing", 1 <= n <= int(4 * secs) + 2,
          {"atlases": n, "seconds": secs})

    # off -> nothing more
    api.exec(f'{E}.setGradeNodeThumbs("c1", false); return true;')
    r1 = (thumbs_info(api, "c1") or {}).get("rev", 0)
    g1["nodes"][0]["params"]["gain-master"] = 1.6
    set_grade(api, "c1", g1)
    idle(api)
    grab(api, FRAMES[0] + 5, "thumbs_off.rgba")
    time.sleep(0.5)
    r2 = (thumbs_info(api, "c1") or {}).get("rev", 0)
    fac = (grade_entry(api, "c1") or {})
    check("thumbs: none after switching off", r2 == r1 and api.eval(f"{E}.gradeNodeThumbsClip()") == "",
          {"rev_before": r1, "rev_after": r2})
    set_grade(api, "c1", g["c1"])
    idle(api)


def check_stack(api, g):
    """Effect Stack inspector + preset drop keep the grade; it never shows it."""
    insp = f"{WS}.effectInspectorPanel"
    api.exec(f'{P}.selectOnly("c2"); return true;')
    R.wait_until(lambda: api.eval(f"{insp}.selectedClipId") == "c2", 10, "inspector selection")
    shown = api.eval(f"{insp}.currentEffects().map(function(e) {{ return e.type }})")
    check("Effect Stack does not show the grade", shown == ["colorbalance"], {"shown": shown})
    want = g["c2"]

    def same(step):
        gr = grade_of(api, "c2")
        lst = api.eval(f'{P}.clipEffects("c2").map(function(e) {{ return e.type }})')
        check(f"grade kept: {step}", gr == want and "grade" not in (lst or []), {"grade_equal": gr == want, "list": lst})
        return lst

    api.exec(f'{P}.applyPresetToClips({{type: "gamma", name: "Gamma", params: {{gamma: 1.1}}, mediaType: "video"}}, ["c2"]); return true;')
    idle(api)
    same("preset add (drop)")
    api.exec(f"{insp}.toggleEnabled(0); return true;")
    idle(api)
    lst = same("inspector toggle")
    en = api.eval(f'{P}.clipEffects("c2")[0].enabled')
    check("inspector toggle hit list index 0", en is False and lst == ["colorbalance", "gamma"], {"enabled": en})
    api.exec(f"{insp}.moveEffect(0, 1); return true;")
    idle(api)
    lst = same("inspector move")
    check("inspector move reordered the list", lst == ["gamma", "colorbalance"], {"list": lst})
    api.exec(f"{insp}.removeEffect(0); return true;")
    idle(api)
    lst = same("inspector remove")
    check("inspector remove removed list index 0", lst == ["colorbalance"], {"list": lst})
    ids = [d["id"] for d in reversed(debug(api, "c2"))]
    check("c2 chain after the stack edits: list then grade", ids == ["fx_colorbalance_c2", "grade"], {"ids": ids})


def check_mcp(api, g):
    want = g["c1"]
    r = api.tool("set_clip_effects", {"clipId": "c1", "effects": [
        {"type": "colorbalance", "params": {"saturation": 0.7}}]})
    check("MCP set_clip_effects keeps the grade", r.get("ok") and grade_of(api, "c1") == want
          and [e["type"] for e in raw_effects(api, "c1")] == ["colorbalance", "grade"], {"result": r})
    bad_grade = {"id": "grade", "type": "grade", "nodes": [{"id": "n1", "type": "blur", "params": {}}]}
    r = api.tool("set_clip_effects", {"clipId": "c1", "effects": [bad_grade]})
    check("MCP set_clip_effects rejects a bad grade node type", r.get("ok") is False, {"result": r})
    bad_grade = {"id": "grade", "type": "grade", "nodes": [corrector("n1", {"gain-r": "x"}), corrector("n1", {})]}
    r = api.tool("set_clip_effects", {"clipId": "c1", "effects": [bad_grade]})
    check("MCP set_clip_effects rejects bad grade params/ids", r.get("ok") is False, {"result": r})
    other = copy.deepcopy(want)
    other["nodes"][0]["params"]["gain-r"] = 0.5
    r = api.tool("set_clip_effects", {"clipId": "c1", "effects": [{"type": "gamma", "params": {"gamma": 1.2}}, other]})
    check("MCP set_clip_effects with a valid grade: accepted, grade untouched, warned",
          r.get("ok") and grade_of(api, "c1") == want and any("grade" in w for w in r.get("warnings", [])),
          {"result": r})
    r = api.tool("add_effect", {"clipIds": ["c1"], "effect": {"type": "colorbalance", "params": {"saturation": 1.1}}})
    check("MCP add_effect keeps the grade", r.get("ok") and grade_of(api, "c1") == want, {"result": r})
    fx = [e for e in raw_effects(api, "c1") if e["type"] != "grade"]
    r = api.tool("remove_effect", {"clipId": "c1", "effectId": fx[0]["id"]})
    check("MCP remove_effect keeps the grade", r.get("ok") and grade_of(api, "c1") == want, {"result": r})
    r = api.tool("remove_effect", {"clipId": "c1", "effectId": "grade"})
    check("MCP remove_effect cannot address the grade", r.get("ok") is False and grade_of(api, "c1") == want,
          {"result": r})
    idle(api)
    # add_clip: copyEffectsFromClipId copies the list only; its schema has no
    # grade fields, so a grade among explicit effects is refused, nothing added
    lst = [e["type"] for e in raw_effects(api, "c1") if e["type"] != "grade"]
    a = {"binItemId": "item_pic.mp4", "trackId": "V1", "start_s": 16.0, "duration_s": 2.0}
    r = api.tool("add_clip", dict(a, copyEffectsFromClipId="c1"))
    new_id = (r.get("created", {}).get("clips") or [None])[0]
    types = [e["type"] for e in raw_effects(api, new_id)] if new_id else None
    check("MCP add_clip copyEffectsFromClipId copies the list, not the grade", r.get("ok") and types == lst,
          {"result": r, "types": types, "list": lst})
    idle(api)
    api.exec(f"{P}.undo(); return true;")
    idle(api)
    g2 = {k: v for k, v in copy.deepcopy(want).items() if k != "id"}
    r = api.tool("add_clip", dict(a, effects=[{"type": "gamma", "params": {"gamma": 1.1}}, g2]))
    check("MCP add_clip refuses a grade entry", r.get("ok") is False, {"result": r})
    check("add_clip undone", api.eval(f"{P}.clipsModel.count") == 4, {})

    # set_clip_grade: graph validation (links), read back through get_clip
    gr = {k: v for k, v in copy.deepcopy(want).items() if k not in ("id", "type")}
    def bad(name, mutate):
        x = copy.deepcopy(gr)
        mutate(x)
        r = api.tool("set_clip_grade", {"clipId": "c1", "grade": x})
        check(f"MCP set_clip_grade rejects {name}", r.get("ok") is False and grade_of(api, "c1") == want,
              {"result": r})
    bad("a cycle", lambda x: x["links"].extend([{"from": "m1", "to": "n2", "port": 0}]) or
        x["links"].__delitem__(1))
    bad("two links into one port", lambda x: x["links"].append({"from": "src", "to": "m1", "port": 1}))
    bad("port 1 of a corrector", lambda x: x["links"].__setitem__(1, {"from": "src", "to": "n2", "port": 1}))
    bad("an unknown link end", lambda x: x["links"].append({"from": "nX", "to": "m1", "port": 2}))
    bad("a link into src", lambda x: x["links"].append({"from": "n1", "to": "src"}))
    bad("an unknown layer mode", lambda x: x["nodes"][2]["params"].__setitem__("mode", "dodge"))
    bad("layer opacity > 1", lambda x: x["nodes"][2]["params"].__setitem__("opacity", 1.5))
    bad("a parallel mixer param", lambda x: x["nodes"].append({"id": "p1", "type": "parallel", "params": {"k": 1}}))
    bad("a node id 'out'", lambda x: x["nodes"].append(corrector("out", {})))
    bad("hue out of range", lambda x: x["nodes"][0]["params"].__setitem__("hue", 200))
    bad("shadows out of range", lambda x: x["nodes"][1]["params"].__setitem__("shadows", -101))
    x = copy.deepcopy(gr)
    x["nodes"].append({"id": "p1", "type": "parallel", "enabled": True, "x": 300, "y": 40, "params": {}})
    x["links"] = [l for l in x["links"] if l["to"] != "out"] + [
        {"from": "m1", "to": "p1", "port": 0}, {"from": "src", "to": "p1", "port": 1}, {"from": "p1", "to": "out"}]
    r = api.tool("set_clip_grade", {"clipId": "c1", "grade": x})
    idle(api)
    gc = api.tool("get_clip", {"clipId": "c1"})
    cg = (gc.get("clip") or gc).get("grade") or {}
    built = graph(api, "c1") or {}
    check("MCP set_clip_grade accepts a graph (parallel mixer, x/y), get_clip shows the links",
          r.get("ok") is True and len(cg.get("links", [])) == 7 and any(n.get("x") == 300 for n in cg.get("nodes", []))
          and len(built.get("links", [])) == 9, {"result": r, "get_clip_grade": cg})
    tl = api.tool("get_timeline", {"include": ["effects"]})
    gl_ = (tl.get("grades") or {}).get("c1") or {}
    check("MCP get_timeline grades carry the links", ["p1", "out", 0] in gl_.get("links", []), {"grade": gl_})
    api.exec(f"{P}.undo(); return true;")
    idle(api)
    check("set_clip_grade undone", grade_of(api, "c1") == want, {})


def check_save_load(api, g, path, n):
    ok = api.exec("return root.saveProject();")
    with open(path) as f:
        proj = json.load(f)
    saved = {c["clipId"]: json.loads(c["effects"] or "[]") for c in common_project.active_state(proj)["clips"]}
    sg = {cid: next((e for e in saved[cid] if e.get("type") == "grade"), None) for cid in saved}
    check("saved file holds the grades", ok is True and sg["c1"] == g["c1"] and sg["c2"] == g["c2"]
          and sg["c3"] == g["c3"] and sg["c4"] is None, {"saved": sg})
    R.load(api, path, n)
    lg = {cid: grade_of(api, cid) for cid in ("c1", "c2", "c3", "c4")}
    check("reloaded project has the grades", lg["c1"] == g["c1"] and lg["c2"] == g["c2"] and lg["c3"] == g["c3"]
          and lg["c4"] is None, {"loaded": lg})
    ids = [d["id"] for d in reversed(debug(api, "c1"))]
    built = graph(api, "c1") or {}
    check("reloaded c1 chain (graph with links)", ids[-1:] == ["grade"] and len(built.get("links", [])) == 7,
          {"ids": ids, "graph": built})


def check_split(api, g):
    api.exec(f'{P}.selectOnly("c1"); {E}.seek(2000); return true;')
    idle(api)
    R.wait_until(lambda: abs(api.eval(f"{E}.position") - 2000) < 50, 10, "seek 2 s")
    api.exec(f"{P}.splitAtPlayhead(); return true;")
    idle(api)
    clips = api.eval(f"{P}.clipsModel.count")
    rows = api.exec(f"""var out = []; var m = {P}.clipsModel;
        for (var i = 0; i < m.count; i++) {{ var c = m.get(i); if (c.startTime < 4.0) out.push(c.clipId); }}
        return out;""")
    gs = [grade_of(api, cid) for cid in rows]
    check("split: both halves keep the grade", clips == 5 and len(rows) == 2 and all(x == g["c1"] for x in gs),
          {"rows": rows, "count": clips})
    for cid in rows:
        ids = [d["id"] for d in reversed(debug(api, cid))]
        check(f"split half {cid} chain", ids[-1:] == ["grade"] and len((graph(api, cid) or {}).get("links", [])) == 7,
              {"ids": ids})


def main(argv):
    api = GcsApi(timeout=90)
    path, n, g = make_project(os.path.join(WORK, "proj"))
    R.load(api, path, n)
    gl = api.eval(f"{E}.glMode")
    print(json.dumps({"glMode": gl}), flush=True)
    if "--old-app" in argv:
        # An app build WITHOUT grade support (e.g. GCS_BUILD_DIR of main):
        # it must skip the unknown "grade" entry and build the list only.
        for cid in ("c1", "c2", "c3", "c4"):
            ids = [d["id"] for d in reversed(debug(api, cid))]
            check(f"old app: {cid} builds the list only", ids == [e["id"] for e in list_fx(cid)], {"ids": ids})
        R.grab(api, FRAMES[0], os.path.join(WORK, "old_grab.rgba"))
        text = open(APP_LOG, errors="replace").read() if APP_LOG else ""
        check("old app: grade skipped as unknown type", 'unknown effect type: "grade"' in text, {})
        check("app alive", api.eval("1+1") == 2, {})
        print("PASS" if not R.fails else "FAIL: " + ", ".join(R.fails), flush=True)
        return 0 if not R.fails else 1
    check_chains(api, g, gl)
    grabs = check_render(api, gl)
    # c3's grade is off: its frame must equal the list-only result, which is
    # identity here (no list effects) - i.e. not desaturated/darkened.
    c3 = read_rgba(grabs[FRAMES[2]])
    import numpy as np
    chroma = float(np.abs(c3[..., 0].astype(int) - c3[..., 1].astype(int)).mean())
    check("disabled grade does nothing (c3 still coloured)", chroma > 10, {"mean_abs_r_minus_g": chroma})
    check_matte_effect(api, g, grabs)
    check_live(api, g, grabs)
    check_thumbs(api, g, grabs, gl)
    check_stack(api, g)
    check_mcp(api, g)
    check_save_load(api, g, path, n)
    check_split(api, g)

    time.sleep(1)
    if APP_LOG and os.path.exists(APP_LOG):
        text = open(APP_LOG, errors="replace").read()
        bad = [l for l in text.splitlines() if re.search(
            r"not-negotiated|CRITICAL|GL error|failed to compile|ges_effect_new failed|GPU chain unavailable|"
            r"unknown effect type|could not register gcc|could not register gcs|gccgradegraph:|gcsgradegraph:", l)]
        check("no GL/GStreamer errors in app log", not bad, {"lines": bad[:6]})
    check("app alive", api.eval("1+1") == 2, {})
    print("PASS" if not R.fails else "FAIL: " + ", ".join(R.fails), flush=True)
    return 0 if not R.fails else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
