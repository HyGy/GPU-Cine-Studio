#!/usr/bin/env python3
"""Effects tab: no effect edit may show a black monitor picture, not even for
one frame. Run through run_app.sh (own display, throwaway config, null audio),
GL and CPU timeline mode:

    RE_FX_MEDIA=DIR RE_TEST_SCRIPT=$PWD/tests/render_equiv/test_app_effects_noflash.py \
        [GCS_GL_TIMELINE=0] tests/render_equiv/run_app.sh noflash

RE_FX_MEDIA holds dji.mp4, autel.mp4 (1280x720) and sd_untagged.mp4 (720x576),
as for test_app_overlay.py.

Every edit goes through TimelinePanel.setClipEffects() inside an undoable
edit, exactly like the Effect Stack inspector. While it is applied,
TimelineEngine.setFrameWatch() records every frame handed to the preview sink,
a sink "cleared" event and the engine's hold / release of the last picture
over a rebuild (frameHeld: ProjectMonitor shows the held picture over the
video item). Outside a hold every frame must be non-black (some sampled pixel
above 16) and the playhead's frame (same pts as before the edit); a held
picture must be non-black and released. Checks per edit: that, the final
picture is right
(transform: placement bounding box; others: the picture changed / came back),
and how it was applied (live update or rebuild, from commitStats()). The
whole set runs twice: without and with a dissolve in the timeline (a rebuild
with a transition present quiesces the pipeline to READY).
Prints one JSON line per check, EDIT lines and a RESULT line; exit 0 only if
all pass.
"""
import json
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, ".."))
import test_app_overlay as T  # noqa: E402
import common_project  # noqa: E402
import test_app_preview_scale as PS  # noqa: E402
from gcs_api import settle as ui_settle  # noqa: E402

E, P, WORK, MEDIA, W, H = T.E, T.P, T.WORK, T.MEDIA, T.W, T.H
BLACK = 16
SUMMARY = []


def write_cube(path, tint):
    """2x2x2 .cube LUT: identity scaled per channel by `tint`."""
    lines = ["LUT_3D_SIZE 2"]
    for b in (0, 1):
        for g in (0, 1):
            for r in (0, 1):
                lines.append(f"{r * tint[0]:.4f} {g * tint[1]:.4f} {b * tint[2]:.4f}")
    with open(path, "w") as f:
        f.write("\n".join(lines) + "\n")


D = os.path.join(WORK, "proj")
PNG_A, PNG_B = os.path.join(D, "ov_a.png"), os.path.join(D, "ov_b.png")
LUT_A, LUT_B = os.path.join(D, "a.cube"), os.path.join(D, "b.cube")
T_FX = {"id": "fx_t", "type": "transform", "name": "Position and Zoom", "enabled": True,
        "params": {"fposx": W * 0.4, "fposy": -H * 0.1, "fwidth": W * 0.5, "fheight": H * 0.5}}
B_FX = {"id": "fx_b", "type": "brightness", "name": "Brightness", "enabled": True,
        "params": {"brightness": 0.55}}
C_FX = {"id": "fx_c", "type": "curves", "name": "Curves", "enabled": True,
        "params": {"curve-points": "m:0,0;1,1|r:0,0;1,1|g:0,0;1,1|b:0,0;1,1"}}
F_FX = {"id": "fx_f", "type": "fade", "name": "Fade from/to Black", "enabled": True,
        "params": {"in": 0.4, "out": 0.4}}
O_FX = {"id": "fx_o", "type": "imageoverlay", "name": "Image Overlay", "enabled": True,
        "params": {"location": PNG_A, "offset-x": 40, "offset-y": 30}}
L_FX = {"id": "fx_l", "type": "lut3d", "name": "3D LUT", "enabled": True,
        "params": {"lut-file": LUT_A, "intensity": 1.0}}
G_FX = {"id": "fx_g", "type": "gamma", "name": "Gamma", "enabled": True, "params": {"gamma": 1.6}}


def make_projects():
    os.makedirs(D, exist_ok=True)
    T.write_png(PNG_A, 400, 240, True)
    T.write_png(PNG_B, 160, 300, False)
    write_cube(LUT_A, (1.0, 0.6, 0.6))
    write_cube(LUT_B, (0.6, 0.6, 1.0))
    path, _ = T.make_project(D, {"a": PNG_A, "b": PNG_A, "c": PNG_A})
    proj = json.load(open(path))
    st = common_project.active_state(proj)
    s0 = proj["projectBin"]["sourceFiles"][0]
    proj["projectBin"]["sourceFiles"] = [dict(s0, id="item_" + n, name=n, type="video",
                                              path="file://" + os.path.join(MEDIA, n))
                                         for n in ("dji.mp4", "autel.mp4", "sd_untagged.mp4")]
    tr = lambda b, cut: dict(hasTransition=True, transitionDuration=1.6, transitionType="crossfade",
                             transitionCutOffset=0.8, transitionOriginalBId=b, transitionOriginalStartB=cut)
    out = []
    for dissolve in (False, True):
        # c1 | c2 (| dissolve) c3 ... c4: an SD clip (fit: letterboxed), no effects
        st["clips"] = [
            PS.clip("c1", "dji.mp4", 0.0, 4.0, effects=[T_FX, B_FX, C_FX, F_FX]),
            PS.clip("c2", "autel.mp4", 4.0, 4.0, effects=[O_FX, L_FX], **(tr("c3", 7.2) if dissolve else {})),
            PS.clip("c3", "dji.mp4", 6.4 if dissolve else 8.0, 4.0, 1.0, effects=[]),
            PS.clip("c4", "sd_untagged.mp4", 12.0, 4.0, effects=[]),
        ] + ([PS.clip("c5", "autel.mp4", 17.0, 2.0)] if dissolve else [])   # (another clip count: load waits for it)
        p = path.replace(".gpucs", "_d.gpucs" if dissolve else "_n.gpucs")
        json.dump(proj, open(p, "w"), indent=1)
        out.append((p, dissolve))
    return out


def run(api, path, dissolve):
    import numpy as np
    tag = "d" if dissolve else "n"
    T.load(api, path, 5 if dissolve else 4)
    gl = api.eval(f"{E}.glMode")
    want_gl = os.environ.get("GCS_GL_TIMELINE", "1") != "0"
    T.check(f"[{tag}] timeline mode", gl == want_gl, {"glMode": gl})
    gdir = os.path.join(WORK, "grabs")
    os.makedirs(gdir, exist_ok=True)

    def effects(cid):
        return api.eval(f"{P}.clipEffects({json.dumps(cid)})")

    def picture(name):
        p = os.path.join(gdir, name + ".rgba")
        j = json.loads(api.eval(f"{E}.grabCanvasFrame({json.dumps(p)})"))
        return np.fromfile(p, np.uint8).reshape(j["height"], j["width"], 4)[..., :3].astype(int)

    def bbox(a):
        ys, xs = np.where(a.max(2) > 24)
        return [int(xs.min()), int(ys.min()), int(xs.max()), int(ys.max())] if len(xs) else None

    def write(cid, fx, label):
        """The edit, plus the held-picture Image's state right after it (same
        GUI-thread call: a rebuild starts its hold synchronously)."""
        return api.exec(
            f"{P}.beginUndoableEdit(); {P}.setClipEffects({json.dumps(cid)}, {json.dumps(fx)}, true);"
            f" {P}.commitUndoableEdit({json.dumps(label)});"
            " function find(o, n) { if (o.objectName === n) return o;"
            "   for (var i = 0; i < o.children.length; i++) { var r = find(o.children[i], n); if (r) return r; }"
            "   return null; }"
            " var img = find(editingWorkspaceLoader.item, 'heldFrameImage');"
            f" return {{held: {E}.frameHeld, visible: !!img && img.visible, status: img ? img.status : -1,"
            " w: img ? img.sourceSize.width : 0, h: img ? img.sourceSize.height : 0};")

    def live_param(cid, eid, param, value):
        api.exec(f"{E}.setClipEffectParam({json.dumps(cid)}, {json.dumps(eid)}, {json.dumps(param)},"
                 f" {json.dumps(value)}); return true;")

    def positioner(cid):
        return {k: api.eval(f"{E}.clipEffectParamDebug({json.dumps(cid)}, 'transform', '{k}', [])").get("value")
                for k in ("fposx", "fposy", "fwidth", "fheight")}

    def edit(name, cid, frame, fx_new, expect=None, pre=None, settle=1.5):
        """Applies fx_new to cid parked on `frame`, watching every frame shown."""
        name = f"[{tag}] {name}"
        T.grab(api, frame, os.path.join(gdir, "before.rgba"))
        T.idle(api)
        before = picture("b")
        pts0 = api.eval(f"{E}.lastCanvasPtsNs()")
        s0 = api.eval(f"{E}.commitStats()")
        if not api.eval(f"{E}.setFrameWatch(true)"):
            T.check(f"{name}: frame watch armed", False)
            return None
        t0 = time.time()
        if pre:
            pre()
        img = write(cid, fx_new, name)
        time.sleep(settle)
        T.idle(api)
        time.sleep(0.3)
        log = api.eval(f"{E}.frameWatchLog()") or []
        api.eval(f"{E}.setFrameWatch(false)")
        s1 = api.eval(f"{E}.commitStats()")
        after = picture("a")
        # What the monitor shows: every sink frame / clear, except while the
        # engine holds the previous picture over a rebuild (frameHeld: the
        # held image covers the video item). A shown frame must be non-black
        # and still the playhead's frame (same pts as before the edit).
        black, held, holds, hidden = [], False, [], 0
        for e in log:
            if "hold" in e:
                held = e["hold"]
                if held:
                    holds.append({"ms": e["ms"], "max": e.get("max"), "copyUs": e.get("copyUs")})
                elif holds:
                    holds[-1]["held_ms"] = e["ms"] - holds[-1]["ms"]
                    holds[-1]["why"] = e.get("why")
                continue
            if held:
                hidden += 1
                continue
            if e.get("cleared") or (0 <= e.get("max", 0) < BLACK) or e.get("pts") != pts0:
                black.append(e)
        black += [h for h in holds if (h.get("max") or 0) < BLACK]
        if held:
            black.append({"hold_not_released": True})
        # what stays on the monitor after the release: the sink's last frame
        frames = [e for e in log if "hold" not in e]
        if frames and (frames[-1].get("cleared") or frames[-1].get("pts") != pts0
                       or frames[-1].get("max", 0) < BLACK):
            black.append({"last_frame": frames[-1]})
        # a hold must really cover the video item with the held picture
        if holds and not (img.get("held") and img.get("visible") and img.get("status") == 1
                          and img.get("w") == W and img.get("h") == H):
            black.append({"held_image": img})
        how = ("live" if s1["liveEffectUpdates"] > s0["liveEffectUpdates"] else
               "rebuild" if s1["fullRebuilds"] > s0["fullRebuilds"] else
               "fastpath" if s1["fastPathUpdates"] > s0["fastPathUpdates"] else "none")
        info = {"how": how, "frames": len(log), "nbad": len(black), "hidden": hidden, "holds": holds,
                "held_image": img, "bad": black[:4],
                "pts0_ms": round(pts0 / 1e6), "secs": round(time.time() - t0, 2),
                "log": [[e.get("ms"), "CLEARED" if e.get("cleared") else
                         ("HOLD" if e.get("hold") else "RELEASE") if "hold" in e else round(e.get("pts", -1) / 1e6),
                         e.get("max"), e.get("bbox")] for e in log]}
        T.check(f"{name}: no black / wrong frame on the monitor", not black, info)
        T.check(f"{name}: picture not empty after", after.max() >= BLACK and after.std() > 5,
                {"max": int(after.max())})
        res = {"name": name, "how": how, "frames": len(log), "nbad": len(black), "hidden": hidden,
               "held_ms": [h.get("held_ms") for h in holds]}
        if expect:
            ok, extra = expect(before, after)
            T.check(f"{name}: final picture right", ok, extra)
            res["picture_ok"] = ok
        SUMMARY.append(res)
        print("EDIT", json.dumps(res), flush=True)
        return before, after

    def changed(min_diff=1.5):
        def f(b, a):
            m = float(np.abs(b - a).mean())
            return m >= min_diff, {"mean_diff": round(m, 2)}
        return f

    def same(max_diff=2.0):
        def f(b, a):
            m = float(np.abs(b - a).mean())
            return m <= max_diff, {"mean_diff": round(m, 2)}
        return f

    def placed(x0, y0, x1, y1, tol=10):
        """Picture bounding box ~ (x0,y0)-(x1,y1) in canvas pixels."""
        def f(b, a):
            bb = bbox(a)
            ok = bb is not None and all(abs(u - v) <= tol for u, v in zip(bb, (x0, y0, x1, y1)))
            return ok, {"bbox": bb, "want": [x0, y0, x1, y1]}
        return f

    def with_fx(cid, eid, **kw):
        out = []
        for e in effects(cid):
            if e["id"] == eid:
                e = dict(e)
                params = dict(e.get("params", {}), **kw.pop("params", {}))
                e.update(kw)
                e["params"] = params
            out.append(e)
        return out

    def tparams(px):
        return {"fposx": px, "fposy": -H * 0.1, "fwidth": W * 0.5, "fheight": H * 0.5}

    # placement of the 0.5-sized picture at fposx=px, fposy=-0.1H (top cut off)
    def tbox(px, tol=10):
        return placed(int(px), 0, int(px + W * 0.5) - 1, int(H * 0.4) - 1, tol)

    full = placed(0, 0, W - 1, H - 1)
    F1, F2, FX, F4 = 50, 150, 175, 350   # c1, c2 middle, inside the c2/c3 dissolve, c4 (SD)

    # --- Position and Zoom (transform) ---
    edit("transform posx", "c1", F1, with_fx("c1", "fx_t", params=tparams(0.0)), tbox(0.0))

    def drag():
        for v in (W * 0.05, W * 0.1, W * 0.15, W * 0.2):
            live_param("c1", "fx_t", "fposx", v)
            time.sleep(0.05)
    edit("transform slider drag", "c1", F1, with_fx("c1", "fx_t", params=tparams(W * 0.2)), tbox(W * 0.2),
         pre=drag)
    edit("transform off", "c1", F1, with_fx("c1", "fx_t", enabled=False), full)
    edit("transform on", "c1", F1, with_fx("c1", "fx_t", enabled=True), tbox(W * 0.2))
    # keyframed: x 0 -> 0.4 W over the clip's 4 s; frame 50 = 2.02 s (+-16 px)
    kf = {"kf": [{"t": 0.0, "v": 0.0}, {"t": 4.0, "v": W * 0.4}]}
    edit("transform keyframed", "c1", F1, with_fx("c1", "fx_t", params={"fposx": kf}), tbox(W * 0.2, 16))
    edit("transform keyframed off", "c1", F1, with_fx("c1", "fx_t", enabled=False), full)
    edit("transform keyframed on", "c1", F1, with_fx("c1", "fx_t", enabled=True), tbox(W * 0.2, 16))
    edit("transform back to static", "c1", F1, with_fx("c1", "fx_t", params=tparams(W * 0.1)), tbox(W * 0.1))
    # an SD clip: Position and Zoom off must give the fresh clip's fit (letterbox)
    fresh = positioner("c4")
    T.grab(api, F4, os.path.join(gdir, "sd.rgba"))
    T.idle(api)
    sd_fresh = picture("sd_fresh")
    edit("SD: transform added", "c4", F4, [dict(T_FX, id="fx_t4")], tbox(W * 0.4))
    edit("SD: transform off", "c4", F4, with_fx("c4", "fx_t4", enabled=False),
         lambda b, a: (float(np.abs(a - sd_fresh).mean()) < 1.0,
                       {"diff_to_fresh": round(float(np.abs(a - sd_fresh).mean()), 3)}))
    off = positioner("c4")
    T.check(f"[{tag}] SD: positioner after transform off == fresh clip", off == fresh, {"off": off, "fresh": fresh})
    edit("SD: transform on", "c4", F4, with_fx("c4", "fx_t4", enabled=True), tbox(W * 0.4))

    # --- other effect types on c1 ---
    edit("brightness param", "c1", F1, with_fx("c1", "fx_b", params={"brightness": 0.7}), changed())
    edit("brightness off", "c1", F1, with_fx("c1", "fx_b", enabled=False), changed())
    edit("brightness on", "c1", F1, with_fx("c1", "fx_b", enabled=True), changed())
    edit("curves points", "c1", F1,
         with_fx("c1", "fx_c", params={"curve-points": "m:0,0;0.5,0.8;1,1|r:0,0;1,1|g:0,0;1,1|b:0,0;1,1"}),
         changed())
    edit("curves off", "c1", F1, with_fx("c1", "fx_c", enabled=False), changed())
    edit("curves on", "c1", F1, with_fx("c1", "fx_c", enabled=True), changed())
    edit("fade param", "c1", F1, with_fx("c1", "fx_f", params={"in": 0.8}), same())
    edit("fade off", "c1", F1, with_fx("c1", "fx_f", enabled=False), same())
    edit("fade on", "c1", F1, with_fx("c1", "fx_f", enabled=True), same())
    # parked inside the fade-in ramp: the picture must follow the new length
    edit("fade param in ramp", "c1", 5, with_fx("c1", "fx_f", params={"in": 2.0}), changed())
    edit("fade off in ramp", "c1", 5, with_fx("c1", "fx_f", enabled=False), changed())
    edit("fade on in ramp", "c1", 5, with_fx("c1", "fx_f", enabled=True), changed())
    edit("add effect", "c1", F1, effects("c1") + [G_FX], changed())
    fx = effects("c1")
    edit("reorder effects", "c1", F1, [fx[-1]] + fx[:-1], None)
    edit("remove effect", "c1", F1, [e for e in effects("c1") if e["id"] != "fx_g"], changed())

    # --- c2: path params ---
    edit("overlay location", "c2", F2, with_fx("c2", "fx_o", params={"location": PNG_B}), changed(0.5))
    edit("overlay off", "c2", F2, with_fx("c2", "fx_o", enabled=False), changed(0.5))
    edit("overlay on", "c2", F2, with_fx("c2", "fx_o", enabled=True), changed(0.5))
    edit("lut file", "c2", F2, with_fx("c2", "fx_l", params={"lut-file": LUT_B}), changed())
    if not dissolve:
        return
    # --- inside a dissolve (a rebuild there quiesces the pipeline) ---
    edit("add effect in dissolve", "c3", FX, [dict(G_FX, id="fx_g3")], changed(1.0))
    edit("transform added in dissolve", "c3", FX, effects("c3") + [dict(T_FX, id="fx_t3")], changed(1.0))
    edit("transform posx in dissolve", "c3", FX, with_fx("c3", "fx_t3", params=tparams(0.0)), changed(1.0))
    edit("transform off in dissolve", "c3", FX, with_fx("c3", "fx_t3", enabled=False), changed(1.0))


def check_inspector_ui(api):
    """Effect Stack panel: header at the top with nothing selected; a parameter's value field and
    step buttons write the value (one undo step each); Reset Position and Zoom = the default fit."""
    import subprocess
    insp = "editingWorkspaceLoader.item.effectInspectorPanel"
    find = (" function find(o, n) { if (o.objectName === n) return o;"
            "   for (var i = 0; i < o.children.length; i++) { var r = find(o.children[i], n); if (r) return r; }"
            "   return null; }")
    api.exec('root.currentWorkspace = "Effects"; return true;')
    api.exec(f"{P}.clearSelection ? {P}.clearSelection() : {P}.selectOnly(''); return true;"); ui_settle()
    hdr = api.exec(f"var p={insp};{find} var f=find(p,'effectStackFiller'); var c=p.children[p.children.length-1];"
                   " var h=c.children[0]; var q=h.mapToItem(p,0,0); return {sel: p.selectedClipId, filler: !!f && f.visible && f.height, y: q.y};")
    T.check("Effect Stack: header at the top with no clip selected", hdr["sel"] == "" and hdr["filler"] and hdr["y"] < 12, hdr)
    api.exec(f'{P}.selectOnly("c1"); return true;')
    T.wait_until(lambda: api.eval(f"{insp}.selectedClipId") == "c1", 10, "inspector selection")
    ui_settle()
    pos = lambda: api.eval(f"{insp}.currentEffects().filter(function(e){{return e.type==='transform'}})[0].params.fposx")
    u0 = api.eval(f"{P}.undoCount")
    ok = api.eval(f"(function(){{var p={insp};{find} var f=find(p,'paramValue_fposx'), t=f.text, r=['1.5','1,5','-2.5','x'].map(function(v){{f.text=v; return f.acceptableInput}}); f.text=t; return r}})()")
    T.check("a typed value may have a point or a comma", ok == [True, True, True, False], {"ok": ok})
    api.exec(f"var p={insp};{find} var f=find(p,'paramValue_fposx'); f.forceActiveFocus(); f.text='123'; f.editingFinished(); return true;")
    ui_settle()
    typed = pos()
    T.check("Position and Zoom: a typed value is applied (one undo step)", typed == 123 and api.eval(f"{P}.undoCount") == u0 + 1,
            {"fposx": typed, "undo": [u0, api.eval(f"{P}.undoCount")]})
    b = api.exec(f"var p={insp};{find} var o=find(p,'paramStep_fposx_up'); var g=o.mapToGlobal(o.width/2,o.height/2); return [g.x,g.y];")
    disp = os.environ.get("DISPLAY", "")
    subprocess.run(["xdotool", "mousemove", str(int(b[0])), str(int(b[1])), "click", "1"], env=dict(os.environ, DISPLAY=disp))
    ui_settle()
    T.check("Position and Zoom: the step-up button adds one pixel", pos() == 124, {"fposx": pos()})
    # Fit to frame: no Apply button, a pick applies at once (one undo step)
    u1 = api.eval(f"{P}.undoCount")
    api.exec(f"var p={insp};{find} var f=find(p,'fitControls'); f.scaling='fill'; f.anchorH='left'; f.edited(); return true;")
    ui_settle()
    fx1 = api.eval(f"{insp}.currentEffects().filter(function(e){{return e.type==='transform'}})[0].params")
    d1 = api.eval(f"(function(){{var cv={P}.projectCanvasSize(), s={P}.clipSourceSize('c1');"
                  f" return {P}.computeFitRect(s.w,s.h,cv.w,cv.h,'fill','left','center')}})()")
    noapply = api.exec(f"var p={insp};{find} return !find(p,'fitApplyBtn');")
    T.check("Fit to frame: applied at once on a pick, no Apply button",
            noapply is True and all(abs(fx1[k] - d1[k]) < 0.01 for k in ("fposx", "fposy", "fwidth", "fheight"))
            and api.eval(f"{P}.undoCount") == u1 + 1, {"params": fx1, "fit": d1})
    rb = api.exec(f"var p={insp};{find} var o=find(p,'transformResetBtn'); var u=find(p,'transformResetBtn').parent;"
                  " return [String(o.icon.source), o.display];")
    T.check("Reset Position and Zoom is an icon button in the effect header", rb[0].endswith("edit-reset.svg") and rb[1] == 0, {"btn": rb})
    api.exec(f"var p={insp};{find} var o=find(p,'transformResetBtn'); o.clicked(); return true;")
    ui_settle()
    fx = api.eval(f"{insp}.currentEffects().filter(function(e){{return e.type==='transform'}})[0].params")
    d = api.eval(f"(function(){{var d={P}.fitDefaults(), cv={P}.projectCanvasSize(), s={P}.clipSourceSize('c1');"
                 f" return {P}.computeFitRect(s.w,s.h,cv.w,cv.h,d.scaling,d.ah,d.av)}})()")
    T.check("Reset Position and Zoom: the project's default fit", all(abs(fx[k] - d[k]) < 0.01 for k in ("fposx", "fposy", "fwidth", "fheight")),
            {"params": fx, "fit": d})
    # --- mouse wheel and double-click on the slider (real X events) ---
    def slider_centre(name):
        return api.exec(f"var p={insp};{find} var o=find(p,'{name}'); var g=o.mapToGlobal(o.width/2,o.height/2); return [g.x,g.y];")
    def xd(*args):
        subprocess.run(["xdotool"] + [str(a) for a in args], env=dict(os.environ, DISPLAY=disp))
    def live_value():
        return api.eval(f"{insp}.currentEffects().filter(function(e){{return e.type==='transform'}})[0].params.fposx")
    c = slider_centre("paramSlider_fposx")
    v0, u0 = live_value(), api.eval(f"{P}.undoCount")
    xd("mousemove", int(c[0]), int(c[1])); ui_settle()
    xd("click", "--repeat", 3, "--delay", 40, 4)       # wheel up x3
    ui_settle()
    v1, u1 = live_value(), api.eval(f"{P}.undoCount")
    T.check("wheel over a slider: 3 notches up = +3 units, ONE undo step", abs(v1 - (v0 + 3)) < 0.01 and u1 == u0 + 1, {"before": v0, "after": v1, "undo": [u0, u1]})
    xd("click", "--repeat", 2, "--delay", 40, 5)       # wheel down x2
    ui_settle()
    v2, u2 = live_value(), api.eval(f"{P}.undoCount")
    T.check("wheel over a slider: 2 notches down = -2 units, ONE more undo step", abs(v2 - (v1 - 2)) < 0.01 and u2 == u1 + 1, {"after": v2, "undo": [u1, u2]})
    ls = api.eval(f"(function(){{var p={insp};{find} var o=find(p,'paramSlider_fposx'); return o.value}})()")
    T.check("the slider handle shows the wheel value", abs(ls - v2) < 0.01, {"slider": ls, "value": v2})
    # double click = the default (Position and Zoom: the project's default fit), one undo step
    api.exec(f"var p={insp};{find} var f=find(p,'paramValue_fposx'); f.forceActiveFocus(); f.text='321'; f.editingFinished(); return true;")
    ui_settle()
    u3 = api.eval(f"{P}.undoCount")
    c = slider_centre("paramSlider_fposx")
    xd("mousemove", int(c[0]), int(c[1]), "click", "--repeat", 2, "--delay", 60, 1)
    ui_settle()
    d = api.eval(f"(function(){{var d={P}.fitDefaults(), cv={P}.projectCanvasSize(), s={P}.clipSourceSize('c1');"
                 f" return {P}.computeFitRect(s.w,s.h,cv.w,cv.h,d.scaling,d.ah,d.av)}})()")
    v4, u4 = live_value(), api.eval(f"{P}.undoCount")
    T.check("double-click on the slider: the param's default (the project's default fit), ONE undo step",
            abs(v4 - d["fposx"]) < 0.01 and u4 == u3 + 1, {"value": v4, "fit": d["fposx"], "undo": [u3, u4]})
    api.exec(f"{P}.undo(); return true;"); ui_settle()
    T.check("undo of the double-click reset restores the previous value", abs(live_value() - 321) < 0.01, {"value": live_value()})
    api.exec('root.currentWorkspace = "Editing"; return true;')


def main():
    projects = make_projects()
    sock = os.environ.get("GCS_TEST_API_SOCKET", "")
    if sock:   # the app may need longer than run_ui_test.sh's 4 s to listen
        T.wait_until(lambda: os.path.exists(sock), 60, "API socket")
    api = T.GcsApi(timeout=90)
    for path, dissolve in projects:
        run(api, path, dissolve)
    check_inspector_ui(api)
    print("SUMMARY", json.dumps(SUMMARY), flush=True)
    print("RESULT", "PASS" if not T.fails else "FAIL", json.dumps(T.fails), flush=True)
    return 0 if not T.fails else 1


if __name__ == "__main__":
    sys.exit(main())
