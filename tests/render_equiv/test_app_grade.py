#!/usr/bin/env python3
"""In-app check of the colour grade (Colour tab data model, milestone M1):
a clip's {"type":"grade", nodes:[...]} entry runs after its effect list, its
"corrector" nodes are gccgrade (GL mode) / gcsgrade (CPU mode), and every
other effect writer keeps the grade untouched. Run through run_app.sh (own
Xephyr display, throwaway config, null audio, silent synthetic media):

    RE_TEST_SCRIPT=$PWD/tests/render_equiv/test_app_grade.py \\
        [GCS_GL_TIMELINE=0] tests/render_equiv/run_app.sh grade

Checks (one JSON line each, exit 0 only if all pass):
  - the flattened chains are built (ids "<gradeId>/<nodeId>", grade after the
    list even when stored first, disabled grade/node -> inactive, path gpu in
    GL mode / cpu in CPU mode for corrector nodes)
  - preview vs export (x264enc): L1 tap == grab in GL mode, L2 PSNR >= 45
    against the preview's codec-free 4:2:0 reference, in both modes
  - live updates without a rebuild: node param, grade enable, node enable,
    setClipEffectParam("grade/n1") during a "drag"; node add -> rebuild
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
from gcs_api import GcsApi  # noqa: E402
import compare  # noqa: E402
import test_app_render as R  # noqa: E402  (grab/render helpers, same env)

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


def corrector(nid, params, enabled=True):
    return {"id": nid, "type": "corrector", "enabled": enabled, "label": "", "params": params}


def grades(lut):
    return {
        "c1": {"id": "grade", "type": "grade", "enabled": True, "nodes": [
            corrector("n1", {"lift-master": 0.04, "gain-r": 1.15, "saturation": 1.3, "contrast": 1.2}),
            corrector("n2", {"curve-points": "m:0,0;0.25,0.2;0.75,0.82;1,1|b:0,0.03;1,0.95"})]},
        # stored FIRST in the array: must still run after the list
        "c2": {"id": "grade", "type": "grade", "enabled": True, "nodes": [
            corrector("n1", {"temperature": 0.6, "gamma-master": 0.2}),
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
    return [e["id"] for e in list_fx(cid)] + ([f"grade/{n['id']}" for n in gr["nodes"]] if gr else [])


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
        json.dump(proj, f, indent=2)
    return path, len(clips), g


def stats(api):
    return api.eval(f"{E}.commitStats()")


def idle(api):
    R.wait_until(lambda: api.eval(f"{E}.commitStats().inFlight === false && !{E}.isSeeking()"), 30, "idle")


def debug(api, cid):
    return api.eval(f"{E}.clipEffectsDebug({json.dumps(cid)})") or []


def pvalue(api, cid, eid, param):
    return api.eval(f"{E}.clipEffectParamDebug({json.dumps(cid)}, {json.dumps(eid)}, {json.dumps(param)}, [])")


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
        for d in dbg:
            if d["id"].startswith("grade/"):
                node = next(n for n in g[cid]["nodes"] if "grade/" + n["id"] == d["id"])
                active = g[cid]["enabled"] and node["enabled"]
                ok = ok and d["active"] is active and d["type"] == node["type"]
                if node["type"] == "corrector":
                    ok = ok and d["path"] == want and d["gldownloadCount"] == 0
        check(f"chain {cid}: list then grade nodes, path {want}", ok, {"ids": ids, "expected": exp, "debug": dbg})
    if APP_LOG and not gl:
        text = open(APP_LOG, errors="replace").read()
        bad = [l for l in text.splitlines() if "gccgrade" in l and "register" not in l]
        check("CPU mode: gccgrade never used", not bad, {"lines": bad[:3]})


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
    control = l2[FRAMES[3]][0]["psnr"]          # c4: no grade (colorbalance only)
    for fr in FRAMES:
        r, vp = l2[fr]
        if gl:
            ok = r["psnr"] >= 45 and max(abs(x) for x in r["mean_delta"]) < 0.5
            bar = "psnr>=45, |mean delta|<0.5"
        else:
            # CPU timeline mode: preview and export already differ by ~42-45 dB
            # (mean delta up to ~3 in B) WITHOUT any grade - test_app_render.py
            # equiv fails the same bar the same way in CPU mode (pre-existing,
            # measured 2026-12-18 on the pre-grade build too). The grade runs the
            # same gcsgrade chain in both, so it must not make that worse than
            # the ungraded control clip c4 by more than its own contrast/
            # saturation boost can amplify (3 dB).
            ok = r["psnr"] >= min(45.0, control - 3.0) and r["psnr"] >= 39.0
            bar = f"CPU mode: psnr>=min(45, control c4 {control} - 3) and >=39"
        check(f"L2 preview vs export (x264), frame {fr}", ok,
              {"bar": bar, "vs_ref420_of_preview": r, "vs_preview": vp})
    os.remove(dec)
    return grabs


def check_live(api, g, grabs):
    fr = FRAMES[0]                       # inside c1
    base = read_rgba(grabs[fr])
    s0 = stats(api)

    # node param change -> SetParam on grade/n1
    g1 = copy.deepcopy(g["c1"])
    g1["nodes"][0]["params"]["gain-master"] = 1.4
    set_grade(api, "c1", g1)
    idle(api)
    s1 = stats(api)
    v = pvalue(api, "c1", "grade/n1", "gain-master")
    check("live: node param, no rebuild", s1["fullRebuilds"] == s0["fullRebuilds"]
          and s1["liveEffectUpdates"] == s0["liveEffectUpdates"] + 1 and abs((v.get("value") or 0) - 1.4) < 1e-9,
          {"before": s0, "after": s1, "param": v})
    img = grab(api, fr, "live_param.rgba")
    check("live: node param changed the picture", mean_diff(img, base) > 1.0, {"mean": mean_diff(img, base)})

    # grade off -> both nodes inactive, in place
    g2 = copy.deepcopy(g1)
    g2["enabled"] = False
    set_grade(api, "c1", g2)
    idle(api)
    s2 = stats(api)
    dbg = {d["id"]: d["active"] for d in debug(api, "c1")}
    check("live: grade disable, no rebuild", s2["fullRebuilds"] == s1["fullRebuilds"]
          and s2["liveEffectUpdates"] == s1["liveEffectUpdates"] + 1
          and dbg.get("grade/n1") is False and dbg.get("grade/n2") is False and dbg.get("fx_gamma_c1") is True,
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

    # node off -> only that node inactive
    g4 = copy.deepcopy(g1)
    g4["nodes"][1]["enabled"] = False
    set_grade(api, "c1", g4)
    idle(api)
    s4 = stats(api)
    dbg = {d["id"]: d["active"] for d in debug(api, "c1")}
    check("live: node disable, no rebuild", s4["fullRebuilds"] == s3["fullRebuilds"]
          and s4["liveEffectUpdates"] == s3["liveEffectUpdates"] + 1
          and dbg.get("grade/n1") is True and dbg.get("grade/n2") is False, {"stats": s4, "active": dbg})

    # label / x / y only: no rebuild either (nothing the pipeline uses changed)
    g5 = copy.deepcopy(g4)
    g5["nodes"][0]["label"] = "Primary"
    g5["nodes"][0]["x"] = 10
    set_grade(api, "c1", g5)
    idle(api)
    s5 = stats(api)
    check("live: node label/x change, no rebuild", s5["fullRebuilds"] == s4["fullRebuilds"], {"stats": s5})

    # drag: setClipEffectParam on "grade/n1" (no model write)
    ok = api.eval(f'{E}.setClipEffectParam("c1", "grade/n1", "saturation", 0.2)')
    idle(api)
    s6 = stats(api)
    v = pvalue(api, "c1", "grade/n1", "saturation")
    check("drag: setClipEffectParam(grade/n1) live", ok is True and abs((v.get("value") or 0) - 0.2) < 1e-9
          and s6["fullRebuilds"] == s5["fullRebuilds"], {"ok": ok, "param": v})
    set_grade(api, "c1", g5)             # "release": commit through the model
    idle(api)

    # node add -> rebuild, new node built
    g7 = copy.deepcopy(g5)
    g7["nodes"].append(corrector("n3", {"offset-b": 0.05}))
    set_grade(api, "c1", g7)
    idle(api)
    s7 = stats(api)
    ids = [d["id"] for d in reversed(debug(api, "c1"))]
    check("node add rebuilds and builds the node", s7["fullRebuilds"] == s6["fullRebuilds"] + 1
          and ids == ["fx_gamma_c1", "grade/n1", "grade/n2", "grade/n3"], {"ids": ids, "stats": s7})

    # undo of setClipGrade
    api.exec(f"{P}.undo(); return true;")
    idle(api)
    check("undo restores the previous grade", grade_of(api, "c1") == g5, {"grade": grade_of(api, "c1")})

    # back to the project's grade for the later checks
    set_grade(api, "c1", g["c1"])
    idle(api)
    return g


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
    check("c2 chain after the stack edits: list then grade", ids == ["fx_colorbalance_c2"] +
          [f"grade/{n['id']}" for n in want["nodes"]], {"ids": ids})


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


def check_save_load(api, g, path, n):
    ok = api.exec("return root.saveProject();")
    with open(path) as f:
        proj = json.load(f)
    saved = {c["clipId"]: json.loads(c["effects"] or "[]") for c in proj["editing"]["clips"]}
    sg = {cid: next((e for e in saved[cid] if e.get("type") == "grade"), None) for cid in saved}
    check("saved file holds the grades", ok is True and sg["c1"] == g["c1"] and sg["c2"] == g["c2"]
          and sg["c3"] == g["c3"] and sg["c4"] is None, {"saved": sg})
    R.load(api, path, n)
    lg = {cid: grade_of(api, cid) for cid in ("c1", "c2", "c3", "c4")}
    check("reloaded project has the grades", lg["c1"] == g["c1"] and lg["c2"] == g["c2"] and lg["c3"] == g["c3"]
          and lg["c4"] is None, {"loaded": lg})
    ids = [d["id"] for d in reversed(debug(api, "c1"))]
    check("reloaded c1 chain", ids[-2:] == ["grade/n1", "grade/n2"], {"ids": ids})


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
        check(f"split half {cid} chain", ids[-2:] == ["grade/n1", "grade/n2"], {"ids": ids})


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
    check_live(api, g, grabs)
    check_stack(api, g)
    check_mcp(api, g)
    check_save_load(api, g, path, n)
    check_split(api, g)

    time.sleep(1)
    if APP_LOG and os.path.exists(APP_LOG):
        text = open(APP_LOG, errors="replace").read()
        bad = [l for l in text.splitlines() if re.search(
            r"not-negotiated|CRITICAL|GL error|failed to compile|ges_effect_new failed|GPU chain unavailable|"
            r"unknown effect type|could not register gccgrade|could not register gcsgrade", l)]
        check("no GL/GStreamer errors in app log", not bad, {"lines": bad[:6]})
    check("app alive", api.eval("1+1") == 2, {})
    print("PASS" if not R.fails else "FAIL: " + ", ".join(R.fails), flush=True)
    return 0 if not R.fails else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
