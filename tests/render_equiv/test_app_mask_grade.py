#!/usr/bin/env python3
"""A node of a clip's grade that changes only an object of the recording, in the running app, with mask files made here (no
model): a bright ball moves over a dark ground, the masks are where the ball is, the node
turns what they select black.

  - the ball is gone on every frame, the ground is as it was (the mask is that of the frame
    that is shown), also for a clip that begins between two frames of its media, or is faster
  - the export is the preview, frame by frame, with grow, softness, invert, a window
  - saved and opened again; split; undo; pasted on other media; another project folder
  - the list of what the program made; a missing file; the Highlight; a locked track

Run through tests/render_equiv/run_app.sh (RE_TEST_SCRIPT).
"""
import json
import os
import shutil
import sys
import time

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
sys.path.append(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "gpu_equiv"))
from clip_common import GcsApi, R, T, notice, settle, snap  # noqa: E402
from test_app_grade_keyframes import CL, MID, STORE, click, inside, ready, seek, undo_count  # noqa: E402
import test_app_nested as N  # noqa: E402
import test_app_mask_track as B  # noqa: E402
import maskfile as M  # noqa: E402

check, wait_until, P, E, J = R.check, R.wait_until, R.P, R.E, json.dumps
W, H, FPS, START, OFF = B.W, B.H, B.FPS, B.START, B.OFF
FRAMES = tuple(range(175, 250, 7)) + (176, 249)              # of the timeline: 7 s .. 10 s
FILE = "masks/000/ball_test.gcsmask"
SIDE = 160                                                   # of the square around the ball, picture pixels


def track(path, radius, last=84):
    """The masks of the ball's frames 0..last, SIDE x SIDE at half size."""
    n, out = 80, []
    yy, xx = np.mgrid[0:n, 0:n] + 0.5
    for f in range(last + 1):
        cx, cy = B.centre(f / FPS)
        x, y = round(cx - SIDE / 2), round(cy - SIDE / 2)
        d = np.hypot(xx * SIDE / n + x - cx - 0.5, yy * SIDE / n + y - cy - 0.5)
        raw = (np.clip((radius - d) / 2 + 0.5, 0, 1) * 255 + 0.5).astype(np.uint8).tobytes()
        out.append((round(f * 1e6 / FPS), (x, y, SIDE, SIDE), n, n, raw, True))
    os.makedirs(os.path.dirname(path), exist_ok=True)
    return M.write(path, (W, H), out, name="ball.mp4")


def known(api, *objects):
    """The recording's objects, as the project file would have them. objects: (id, name, [mask files])"""
    api.exec(f"root.objects.open({J([{'id': i, 'name': n, 'colour': '#28c8ff', 'media': B.MOVIE, 'points': [], 'layers': [{'file': f} for f in files], 'fine': False, 'model': ''} for i, n, files in objects])}); return true;")
    ready(api)


def grade(om, **params):
    return {"type": "grade", "id": "g", "enabled": True,
            "nodes": [{"id": "n1", "type": "corrector", "enabled": True, "params": dict(params or {"gain-master": 0}, objectMask=om)}]}


def om(**k):
    return dict({"object": "oball", "grow": 0, "soft": 0, "invert": False, "fine": True}, **k)


def picture(raw):
    return raw.reshape(R.H, R.W, 4)[:, :, :3].astype(int)


def main():
    B.movie()
    api = GcsApi(timeout=90)
    wait_until(lambda: api.eval(f"!!(editingWorkspaceLoader.item && {P})") is True, 60, "workspace")
    project = T.load_fixture(api, "mask_grade", B.edit)[0]
    home = os.path.dirname(project)
    ready(api)
    track(os.path.join(home, FILE), B.RADIUS + 3)
    track(os.path.join(R.WORK, FILE), B.RADIUS + 3)              # (N.render()'s project folder)

    api.exec(f"Backend.projectBinModel.addFile({J(B.MOVIE)}); return true;")
    known(api, ("oball", "Ball", [FILE]), ("otwo", "Two parts", [FILE, "masks/000/ball_part.gcsmask"]))

    def rows(**changes):
        """the clip list with the ball alone, changed"""
        out = [dict(c) for c in api.eval(f"{P}.clipsArray()") if c["clipId"] == "c3"]
        out[0].update(durationSeconds=3.0, **changes)
        return out

    def gone(tag, offset, speed=1.0, frames=FRAMES):
        """the ball is black, the ground untouched. offset: media time at the clip's start"""
        plain = N.preview(api, frames, "plain")
        api_rows = api_state["rows"]
        x0, y0 = (lambda a: np.nonzero(a.max(2) > 150)[1].mean()), (lambda a: np.nonzero(a.max(2) > 150)[0].mean())
        N.put(api, [dict(c, effects=J([grade(om())])) for c in api_rows])
        masked = N.preview(api, frames, "masked")
        left, ground = {}, 0
        for f in frames:
            a, b = picture(plain[f]), picture(masked[f])
            left[f] = int(b.max())
            yy, xx = np.mgrid[0:H, 0:W]
            ground = max(ground, int(np.abs(a - b)[(a.max(2) < 75) & (np.hypot(xx - x0(a), yy - y0(a)) > B.RADIUS + 6)].max()))
        balls = [int(picture(plain[f]).max()) for f in frames]
        check(f"{tag}: the ball is gone on every frame, the ground is as it was", min(balls) > 200 and max(left.values()) < 110 and ground < 25,
              {"brightest left": left, "ground": ground})
        clips = [dict(c, effects=J([grade(om())])) for c in api_rows]
        r, _ = N.render(api, clips, 10.0, "u" + str(len(api_state)))
        where = [f for f in frames if f in r]
        far = {f: int(picture(r[f]).max()) for f in where}
        api_state[tag] = 1
        check(f"{tag}: gone in the export too", len(where) == len(frames) and max(far.values()) < 110, {"brightest left": far})

    api_state = {}
    for tag, change in (("a clip", {}), ("it begins a third of a frame later", {"sourceOffset": OFF + 0.0133}), ("two thirds", {"sourceOffset": OFF + 0.0266}),
                        ("1.5 times as fast", {"speed": 1.5, "sourceOffset": 0.0})):
        # (two thirds later the last one, 249, is already the picture after the ball has gone)
        frames = tuple(f for f in FRAMES if f <= (225 if "speed" in change else 248 if tag == "two thirds" else 249))
        api_state["rows"] = rows(effects="", **change)
        N.put(api, api_state["rows"])
        gone(tag, change.get("sourceOffset", OFF), frames=frames)

    # ---- tracked in two parts: where they meet, each frame has its own mask
    empty = M.read(os.path.join(home, FILE))["frames"][45:47]
    empty = [e[:4] + (bytes(len(e[4])), True) for e in empty]
    for d in (home, R.WORK):
        M.write(os.path.join(d, "masks/000/ball_part.gcsmask"), (W, H), empty, name="ball.mp4")
    two = om(object="otwo")
    frames = tuple(range(175 + 45 - 10 - 3, 175 + 45 - 10 + 5))
    for tag, more in (("", 0.0), (", a third of a frame later", 0.0133)):
        c = [dict(x, effects=J([grade(two)])) for x in rows(sourceOffset=OFF + more)]
        N.put(api, c)
        a = N.preview(api, frames, "two")
        seen = [f for f in frames if picture(a[f]).max() > 200]
        check("two parts: the later one counts for its own frames only" + tag, seen == [210, 211], {"ball seen": seen})
        if not more:
            r, _ = N.render(api, c, 10.0, "two")
            N.same("two parts: render == preview", a, r)
    for d in (home, R.WORK):
        os.remove(os.path.join(d, "masks/000/ball_part.gcsmask"))

    known(api, ("oball", "Ball", [FILE]))

    # ---- the export
    base = rows(effects="")
    looks = {"plain": om(), "grown, inverted": om(grow=30, invert=True), "shrunk, soft": om(grow=-15, soft=60)}
    window = {"type": "circle", "on": True, "size": 90, "aspect": 50, "pan": 50, "tilt": 50, "rotate": 0, "opacity": 100, "soft1": 20}
    shots = {}
    for i, (name, o) in enumerate(list(looks.items()) + [("with a window and a keyframe", om(soft=20))]):
        g = grade(o) if i < 3 else grade(o, **{"gain-master": {"kf": [{"t": 0.4, "v": 0}, {"t": 3.4, "v": 3}]}, "windows": [window]})
        c = [dict(x, effects=J([g])) for x in base]
        N.put(api, c)
        a = shots[name] = N.preview(api, FRAMES, "m")
        r, _ = N.render(api, c, 10.0, f"mask{i}")
        N.same(f"render == preview: {name}", a, r)
    area = lambda name: float(np.mean([(np.abs(picture(shots[name][f]) - picture(shots["plain"][f])).max(2) > 12).mean() for f in FRAMES]))  # noqa: E731
    check("grow, softness and invert do something", all(area(n) > 0.001 for n in shots if n != "plain"), {n: area(n) for n in shots})

    # ---- in the timeline: the palette shows it, Highlight, undo, split, other media, saved
    api.exec(f"{E}.setClips({P}.clipsArray()); {P}.selectOnly('c3'); root.currentWorkspace = 'Colour'; return true;"); ready(api)
    api.exec(f"{P}.setClipGrade('c3', {J(grade(om()))}, 'mask'); return true;"); ready(api)
    api.exec(f"{CL}.nodeEditor.select('n1'); return true;"); ready(api)
    seek(api, START + 1.2)
    click(api, inside(CL + ".paletteBar", "paletteTab_mask"))
    painted = lambda: api.eval(inside(CL + ".maskOverlay", "maskOverlayImage") + ".painted")  # noqa: E731
    wait_until(lambda: "ball_test" in painted(), 20, "the mask over the picture")
    check("the palette knows the parts that have a mask, the node its icon", api.eval(f"{MID}.maskPanel.ranges.length") == 1
          and api.eval(inside(CL + ".nodeEditor", "nodeMaskIcon_n1") + ".visible") is True, {"ranges": api.eval(f"{MID}.maskPanel.ranges")})
    snap("mask_effect.png")
    cx, cy = B.centre(OFF + 1.2)
    api.exec(f"{CL}.highlightMode = 'bw'; return true;")
    wait_until(lambda: api.eval("Matte.keyNode") == "n1", 20, "the node's key")
    ready(api); time.sleep(0.5)
    snap("mask_highlight.png")

    def lit():
        """the picture behind Highlight, on both sides of the ball's edge"""
        return [round(api.eval(f"Matte.sample({(cx + dx) / W}, {cy / H}, 0).r"), 2) for dx in (4 - B.RADIUS, B.RADIUS - 4, -B.RADIUS - 5, B.RADIUS + 5)]
    a = lit()
    check("Highlight and the node's key are of the frame that is shown, not of one made ahead", api.eval("Matte.usingProbe()") is True
          and min(a[:2]) > 0.6 and max(a[2:]) < 0.4, {"sides": a})
    api.exec(f"{CL}.highlightMode = ''; return true;"); ready(api)

    u = undo_count(api)
    for v in (5, 12, 20):
        api.exec(f"{MID}.maskPanel.set('grow', {v}, true); return true;")
    time.sleep(0.7); ready(api)
    check("a slider: one undo step, in the grade", undo_count(api) == u + 1 and api.eval(f"{P}.clipGrade('c3').nodes[0].params.objectMask.grow") == 20, {"undo": [u, undo_count(api)]})
    T.steps(api, "undo", 1); ready(api)
    check("undone", api.eval(f"{P}.clipGrade('c3').nodes[0].params.objectMask.grow") == 0, {})

    before = N.preview(api, FRAMES, "one")
    api.tool("split_clips", {"clipIds": ["c3"], "at_s": 8.52}, source="ai", client="claude"); ready(api)
    N.same("a split changes no picture", N.preview(api, FRAMES, "two"), before)
    T.steps(api, "undo", 1); ready(api)

    api.exec(f"{CL}.gradeOps.copyGradeOf('c3'); return true;")
    other = api.eval(f"{P}.clipsArray().filter(function(c){{ return c.hasVideo && c.itemPath && c.itemPath.indexOf('ball') < 0 }})[0].clipId")
    api.exec(f"{CL}.gradeOps.pasteGrade([{J(other)}]); return true;"); ready(api)
    node = api.eval(f"{P}.clipGrade({J(other)}).nodes[0].params")
    check("pasted on a clip of other media: the grade without the mask, and that is said", node == {"gain-master": 0} and "belongs to another recording" in (notice(api) or ""),
          {"node": node, "notice": notice(api)})
    T.steps(api, "undo", 1); ready(api)

    # ---- the palette: which object
    name = lambda: api.eval(inside(MID, "maskObject") + ".displayText")  # noqa: E731
    note = lambda: api.eval(inside(MID, "maskNote") + ".text")  # noqa: E731
    pick = lambda i: (api.exec("var o = " + inside(MID, "maskObject") + f"; o.activated({i}); return true;"), ready(api))  # noqa: E731
    params = lambda: api.eval(f"{P}.clipGrade('c3').nodes[0].params")  # noqa: E731
    api.exec(f"{P}.selectOnly('c3'); {CL}.nodeEditor.select('n1'); return true;"); ready(api)
    check("the palette names the object and says where it has no mask", name() == "Ball" and note().startswith("Not tracked in this clip: "), {"name": name(), "note": note()})
    empty = N.preview(api, FRAMES, "p0")
    u = undo_count(api)
    pick(0)
    check("no object: one step, the node changes the whole picture", undo_count(api) == u + 1 and "objectMask" not in params() and "Choose an object" in note()
          and max(int(picture(v).max()) for v in N.preview(api, FRAMES, "p1").values()) < 40, {"params": params(), "note": note()})
    pick(1)
    check("chosen: only its name is in the grade", params()["objectMask"] == {"object": "oball", "grow": 0, "soft": 0, "invert": False, "fine": True}, params())
    N.same("and the picture is as before", N.preview(api, FRAMES, "p2"), empty)
    snap("mask_palette.png")
    # corrected in Logging: the node shows it at once, and its undo there too
    wide = "masks/000/ball_wide.gcsmask"
    track(os.path.join(home, wide), B.RADIUS + 30)
    api.exec(f"root.objects.stage({J(B.MOVIE)}, 'oball', {{objectMask: {{points: [], layers: [{{file: {J(wide)}}}], fine: false}}}}, 'Tracking'); return true;"); ready(api)
    w = N.preview(api, FRAMES, "p3")
    more = {f: int((np.abs(picture(w[f]) - picture(empty[f])).max(2) > 12).sum()) for f in FRAMES if f < 200}
    check("the object is corrected: the node uses the new one at once", min(more.values()) > 3000 and params()["objectMask"]["object"] == "oball", more)
    api.exec(f"root.objects.undo({J(B.MOVIE)}); return true;"); ready(api)
    N.same("undone there: the old one", N.preview(api, FRAMES, "p4"), empty)
    os.remove(os.path.join(home, wide))
    users = api.eval("root.objects.usersOf('oball')")
    check("who uses it", len(users) == 1 and '"ball.mp4" on ' in users[0], {"users": users})
    seek(api, START + 1.2)
    click(api, inside(MID, "maskEdit"))
    LW = "loggingWorkspaceLoader.item"
    wait_until(lambda: api.eval(f"!!({LW} && {LW}.objectsPanel.file === {J(B.MOVIE)} && {LW}.objectsPanel.seconds > 7)") is True, 30, "Logging")
    wait_until(lambda: abs(api.eval(f"{LW}.objectsPanel.position") - OFF - 1.2) < 0.05, 20, "the same picture")
    check("Edit in Logging: that object, on the same picture", api.eval("root.currentWorkspace") == "Logging" and api.eval(f"{LW}.infoTab") == 2 and api.eval(f"{LW}.objectsPanel.objectId") == "oball",
          {"tab": api.eval(f"{LW}.infoTab"), "object": api.eval(f"{LW}.objectsPanel.objectId")})
    snap("mask_edit_in_logging.png")
    api.exec("root.currentWorkspace = 'Colour'; return true;"); ready(api)

    # ---- what the program made
    use = lambda: api.eval("ObjectMask.usage(JSON.stringify(root.timelineStoreRef.getTimelinesJSONObject()) + root.objects.usedText())")  # noqa: E731
    shutil.copy(os.path.join(home, FILE), os.path.join(home, "masks/000/old_test.gcsmask"))
    api.exec("root.saveProject(); return true;"); settle()
    r = use()
    size = os.path.getsize(os.path.join(home, FILE))
    own = os.path.getsize(os.path.join(home, "masks/objects.json"))
    check("the list of what the program made: by media, what nothing uses, the objects", r["path"] == home + "/masks" and r["bytes"] == 2 * size + own
          and [(c["key"], c["files"], c.get("deletable", True)) for c in r["children"]] == [("of:ball.mp4", 1, True), ("unused", 1, True), ("objects", 1, False)], r)
    api.exec("ObjectMask.forget('unused', JSON.stringify(root.timelineStoreRef.getTimelinesJSONObject()) + root.objects.usedText()); return true;")
    check("the unused ones can go", sorted(os.listdir(home + "/masks/000")) == ["ball_test.gcsmask"], {})

    # ---- opened again, and moved somewhere else with its folder
    away = home + "_away"
    shutil.rmtree(away, ignore_errors=True)
    api.exec(f"root.loadProject({J(project)}); return true;")
    opened = lambda: api.eval(f"!!({P} && !loadingDialog.visible && {P}.clipGrade('c3'))") is True  # noqa: E731
    wait_until(opened, 60, "opened again"); ready(api)
    N.same("saved and opened again", N.preview(api, FRAMES, "again"), before)
    shutil.copytree(home, away)
    api.exec(f"root.loadProject({J(os.path.join(away, os.path.basename(project)))}); return true;")
    wait_until(lambda: opened() and api.eval("Backend.getSetting('project/location', '')") == away, 60, "the copy"); ready(api)
    N.same("the folder of the project copied: its own masks", N.preview(api, FRAMES, "away"), before)
    os.remove(os.path.join(away, FILE))
    api.exec(f"{P}.setClipGrade('c3', null, 'none'); return true;"); ready(api)
    plain = N.preview(api, FRAMES, "none")
    api.exec(f"{P}.setClipGrade('c3', {J(grade(om(invert=True)))}, 'mask'); return true;"); ready(api)
    N.same("the file is missing: the node does nothing", N.preview(api, FRAMES, "missing"), plain)

    print("PASS" if not R.fails else "FAIL: " + ", ".join(R.fails), flush=True)
    return 0 if not R.fails else 1


if __name__ == "__main__":
    sys.exit(main())
