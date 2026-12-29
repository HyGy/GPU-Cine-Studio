#!/usr/bin/env python3
"""The Object Mask palette of the Colour tab, in the running app, with the real
ONNX Runtime and small networks made here (their object is always a disc in the
middle): the list of models, clicks on the picture -> a mask, its settings.

The runtimes come from external_libs/onnxruntime (scripts/fetch-onnxruntime.sh);
without them the test is skipped. With the real SAM: check_object_mask_real.py.
Run through tests/render_equiv/run_app.sh (RE_TEST_SCRIPT).
"""
import json
import os
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import clip_common  # noqa: E402
from clip_common import GcsApi, R, T, snap  # noqa: E402
from test_app_grade_keyframes import CL, MID, click, inside, point, ready, seek  # noqa: E402
from test_app_tracker import grade  # noqa: E402
import ai_fixture as F  # noqa: E402

check, wait_until, P = R.check, R.wait_until, R.P
LIBS = os.path.join(F.ROOT, "external_libs", "onnxruntime")
S, OV = CL + ".maskTask", CL + ".maskOverlay"


def main():
    need = [f["name"] for r in json.load(open(os.path.join(F.ROOT, "src/core/ml/models.json")))["runtimes"] for f in r["files"]]
    if any(not os.path.exists(os.path.join(LIBS, n)) for n in need):
        print("SKIP: ONNX Runtime is missing in external_libs/onnxruntime, run scripts/fetch-onnxruntime.sh", flush=True)
        return 3
    api = GcsApi(timeout=90)
    wait_until(lambda: api.eval(f"!!(editingWorkspaceLoader.item && {P})") is True, 60, "workspace")
    T.load_fixture(api, "object_mask")
    ready(api)
    api.exec(f"{P}.selectOnly('c3'); root.currentWorkspace = 'Colour'; return true;")
    ready(api)
    seek(api, 8.2)
    g = grade(45); g["nodes"][0]["params"] = {}
    api.exec(f"{P}.setClipGrade('c3', {json.dumps(g)}, 'setup'); return true;"); ready(api)
    api.exec(f"{CL}.nodeEditor.select('n1'); return true;"); ready(api)
    click(api, inside(CL + ".paletteBar", "paletteTab_mask"))
    note = lambda: api.eval(inside(MID, "maskNote") + ".text")  # noqa: E731
    enabled = lambda n: api.eval(inside(MID, n) + ".enabled")  # noqa: E731
    mask = lambda: api.eval(f"{S}.mask('c3', 'n1')")  # noqa: E731
    settings = lambda n, js: api.eval("(function(){var o=" + inside("settingsWindow.contentItem", n) + "; return o ? " + js + " : null})()")  # noqa: E731
    box = lambda js: api.eval("(function(){var o=" + inside(MID, "maskModel") + "; return " + js + "})()")  # noqa: E731
    check("no model: the list is empty and says so, the picture takes no clicks", "Download a model first" in note() and api.eval(f"{OV}.enabled") is False
          and box("o.count") == 0 and box("o.displayText") == "No model is downloaded", {"note": note(), "box": box("o.displayText")})
    snap("mask_no_model.png")
    click(api, inside(MID, "maskModels"))
    api.wait_for("settingsWindow.visible", 10); ready(api)
    check("Models... opens the model manager on the Object Mask tab, with both models", settings("aiGroups", "o.titles[o.current]") == "Object Mask"
          and settings("aiModel_sam21-tiny", "o.visible") is True and settings("aiModel_sam3", "o.visible") is True, {"tab": settings("aiGroups", "o.titles[o.current]")})
    snap("mask_models_page.png")
    api.exec("settingsWindow.close(); return true;"); ready(api)

    srv = F.Files()
    runtimes = F.real_runtimes(srv, LIBS)
    ids = [r["id"] for r in runtimes]
    F.set_list(api, runtimes, [F.sam_model(srv, "sam21-tiny", ids, halves=["vision_encoder.onnx"]), F.sam_model(srv, "sam3", ids)])
    check("two models in the manager, none here: the list is still empty", box("o.count") == 0, {})
    api.exec("AiModels.download('sam21-tiny'); return true;")
    check("downloaded, with a part of a bigger file", F.wait_state(api, "sam21-tiny", "ready", "failed") == "ready", {"error": F.item(api, "sam21-tiny", "error")})
    ready(api)
    # as an older version of the program left it: without the table it did not know
    folder = os.path.join(F.DATA, "models", "sam21-tiny", "1.0")
    old = json.load(open(folder + "/installed.json"))
    old["files"] = [f for f in old["files"] if f["name"] != "memory.bin"]
    json.dump(old, open(folder + "/installed.json", "w")); os.remove(folder + "/memory.bin")
    api.exec("AiModels.refresh(); return true;")
    check("a file that is new in the list: only that one is to be fetched", F.item(api, "sam21-tiny", "state") == "absent"
          and F.item(api, "sam21-tiny", "downloadSize") == "4.9 kB", {"size": F.item(api, "sam21-tiny", "downloadSize")})
    srv.asked.clear()
    api.exec("AiModels.download('sam21-tiny'); return true;")
    check("and it is", F.wait_state(api, "sam21-tiny", "ready", "failed") == "ready" and [a[0] for a in srv.asked] == ["weights.bin"], {"asked": [a[0] for a in srv.asked]})
    ready(api)
    check("only the downloaded model is in the list, and it is chosen", box("o.count") == 1 and box("o.displayText") == "Sam21-tiny model", {"box": box("o.displayText")})
    check("the palette asks for a click", note().startswith("Click the object in the picture") and enabled("maskClear") is False, {"note": note()})
    snap("mask_empty.png")
    # the open palette has the model ready before the first click, and gives it back when it is closed
    pid = lambda: api.eval("AiWorker.waiting === 0 ? AiWorker.pid : 0")  # noqa: E731
    wait_until(lambda: pid() > 0, 60, "the model to be loaded")
    api.exec("AiWorker.setForTests(600, {}); return true;")
    click(api, inside(CL + ".paletteBar", "paletteTab_curves")); click(api, inside(CL + ".paletteBar", "paletteTab_mask"))
    wait_until(lambda: pid() > 0, 60, "the model to be loaded again"); was = pid()
    time.sleep(1.5)            # (longer than an unused model may stay)
    check("the palette is open: the model is loaded without a click and stays", pid() == was, {"pid": was, "now": pid()})
    click(api, inside(CL + ".paletteBar", "paletteTab_curves"))
    wait_until(lambda: api.eval("AiWorker.pid") == 0, 20, "the model to go")
    check("another palette: its memory is given back", True, {})
    api.exec("AiWorker.setForTests(60000, {}); return true;")
    click(api, inside(CL + ".paletteBar", "paletteTab_mask"))

    pic = inside(OV, "maskOverlayMouse")
    shown = lambda: api.eval(inside(OV, "maskOverlayImage") + ".visible")  # noqa: E731
    source = lambda: str(api.eval("String(" + inside(OV, "maskOverlayImage") + ".source)"))  # noqa: E731
    idle = lambda: wait_until(lambda: api.eval("ObjectMask.asked.length") == 0 and all(s["error"] or api.eval("ObjectMask.has(" + json.dumps(s["file"]) + ")") for s in mask()["shots"]), 60, "the model") or ready(api)  # noqa: E731
    click(api, inside(MID, "maskSubtract")); click(api, pic, 1, 0.5, 0.5)
    check("nothing to take away from yet: says so", mask()["points"] == [] and "First click the object" in note(), {"note": note()})
    click(api, inside(MID, "maskAdd"))
    # (three clicks at once, before there is an answer: the same place again, then another one)
    second = api.eval(f"(function(){{ var a = {S}.addPoint('c3', 'n1', {OV}.clipPosition, 0.5, 0.5, true); var n = {inside(OV, 'maskNoticeText')}; "
                      f"return [a, {inside(OV, 'maskNotice')}.visible, n.text, {S}.addPoint('c3', 'n1', {OV}.clipPosition, 0.503, 0.5, true), {S}.addPoint('c3', 'n1', {OV}.clipPosition, 0.52, 0.52, true), {inside(OV, 'maskBusyRing')} !== null] }})()")
    time.sleep(0.4)            # (only for the picture)
    subprocess.run(["import", "-window", "root", os.path.join(os.environ.get("GCS_SCREENSHOT_DIR", R.WORK), "mask_working.png")],
                   env=dict(os.environ, DISPLAY=clip_common.DISP), check=False)     # (snap() would wait for the end)
    check("the picture says at once that the model works; the same place again is no new point, another one is", second[0] == "" and second[1] is True
          and second[2] == "Finding the object..." and "already working" in second[3] and second[4] == "", {"answer": second})
    wait_until(lambda: api.eval(inside(OV, "maskNoticeText") + ".text") == "Object found", 60, "Object found")
    check("and when it is done", True, {})
    idle()
    wait_until(lambda: api.eval(inside(OV, "maskNotice") + ".visible") is False, 10, "the notice to go")
    m = mask()
    check("a click: a mask on this frame", len(m["points"]) == 2 and len(m["shots"]) == 1 and m["shots"][0]["error"] == "" and shown() is True, m)
    check("it ran where the program runs", m["shots"][0]["note"] == "", m)
    snap("mask_one_click.png")
    api.eval(f"{S}.removePoint('c3', 'n1', 1)"); idle()
    first = source()
    click(api, pic, 1, 0.52, 0.55); idle()
    check("a second click: a new mask in its place", len(mask()["points"]) == 2 and len(mask()["shots"]) == 1 and source() not in ("", first), mask())
    click(api, inside(MID, "maskSubtract")); click(api, pic, 1, 0.8, 0.8); idle()
    check("the minus tool", [p["add"] for p in mask()["points"]] == [True, True, False], mask())
    snap("mask_points.png")
    click(api, pic, 3, 0.8, 0.8); idle()
    check("a right click on a point removes it", len(mask()["points"]) == 2, mask())
    before = source()
    click(api, pic, 1, 0.52, 0.55); idle()
    check("the minus tool on a + point: the point is gone, not turned", [(p["x"], p["add"]) for p in mask()["points"]] == [(mask()["points"][0]["x"], True)]
          and abs(mask()["points"][0]["x"] - 0.5) < 0.01 and source() not in ("", before), mask())
    click(api, inside(MID, "maskAdd"))
    kept = source()
    seek(api, 9.0)
    check("another frame has no mask", "No mask on this frame" in note() and shown() is False, {"note": note()})
    click(api, pic, 1, 0.5, 0.5); idle()
    check("until it is clicked too", len(mask()["shots"]) == 2 and shown() is True and source() != kept, mask())
    seek(api, 8.2)
    check("the first one is still there", source() == kept and shown() is True, {"source": source()})
    click(api, inside(MID, "maskInvert"))
    api.exec(f"{MID}.maskPanel.set('grow', 20, true); {MID}.maskPanel.set('soft', 30, true); return true;"); time.sleep(0.6); ready(api)
    check("invert, grow and softness change what is shown", source().endswith("/20/30/1"), {"source": source()})
    snap("mask_invert.png")
    click(api, inside(MID, "maskShow"))
    check("the eye hides it", shown() is False, {})
    click(api, inside(MID, "maskShow"))
    click(api, inside(MID, "maskClear"))
    check("clear", mask()["points"] == [] and mask()["shots"] == [] and shown() is False, mask())
    # every click is a step of the undo history (below); here a part is taken away as a whole
    step = lambda w: (api.exec(f"{P}.{w}(); return true;"), idle())  # noqa: E731
    pts = lambda: [(round(p["t"], 1), round(p["x"], 2), p["add"]) for p in mask()["points"]]  # noqa: E731
    step("undo")
    m = mask()
    check("undo brings the cleared mask back, with its settings", len(m["points"]) == 2 and len(m["shots"]) == 2 and shown() is True
          and (m["grow"], m["soft"], m["invert"]) == (20, 30, True), m)
    step("undo"); step("undo")                                      # (the two sliders are one step, Invert is another)
    m = mask()
    check("the settings are steps of their own", (m["grow"], m["soft"], m["invert"]) == (0, 0, False) and len(m["points"]) == 2, m)
    all_ = pts()
    seen = []
    while len(seen) < 12 and "mask point" in api.eval(f"{P}.undoHistory.undoLabel"):
        step("undo"); seen.append(len(pts()))
    check("undo takes the clicks back one by one, removed ones come back", seen == [1, 2, 3, 2, 1, 2, 1, 0] and shown() is False, {"points": seen})
    for _ in seen:
        step("redo")
    check("redo: all of them again", pts() == all_ and len(mask()["shots"]) == 2 and shown() is True, {"points": pts(), "before": all_})
    # the x tool
    click(api, inside(MID, "maskDelete"))
    n = len(pts())
    click(api, pic, 1, 0.9, 0.1)
    check("the x tool beside the points: no new one, says what it does", len(pts()) == n and "to delete it" in note(), {"note": note()})
    click(api, pic, 1, 0.5, 0.5); idle()
    check("the x tool on a point deletes it", len(pts()) == n - 1, {"points": pts()})
    api.exec(f"{S}.clear('c3', 'n1'); return true;"); ready(api)
    # a part of the object taken away: the network's own answer leaves it in, so it is cut off
    api.exec("""var p = Qt.createQmlObject('import QtQuick; Item { id: pr; property bool saved: false; property alias img: im; width: 320; height: 180; '
        + 'Image { id: im; anchors.fill: parent; cache: false } }', root.contentItem); p.objectName = "maskProbe"; return true;""")
    probe = inside("root.contentItem", "maskProbe")

    def covered(*where):
        png = os.path.join(R.WORK, "probe.png")
        api.exec(f"var p = {probe}; p.saved = false; p.img.source = {json.dumps(source().rsplit('/', 3)[0])} + '/0/0/0'; "
                 f"p.img.grabToImage(function(g) {{ g.saveToFile({json.dumps(png)}); p.saved = true }}, Qt.size(320, 180)); return true;")
        wait_until(lambda: api.eval(probe + ".saved") is True, 20, "the mask picture")
        raw = subprocess.run(["convert", png, "-alpha", "extract", "-depth", "8", "gray:-"], capture_output=True, check=True).stdout
        return [raw[int(y * 180) * 320 + int(x * 320)] > 40 for x, y in where]
    click(api, inside(MID, "maskAdd")); click(api, pic, 1, 0.62, 0.5); idle()
    there = covered((0.62, 0.5), (0.5, 0.5), (0.9, 0.5))
    click(api, inside(MID, "maskSubtract")); click(api, pic, 1, 0.5, 0.5); idle()
    then = covered((0.62, 0.5), (0.5, 0.5), (0.9, 0.5))
    check("minus on a part: that part goes, the rest stays", there == [True, True, False] and then == [True, False, False], {"before": there, "after": then})
    api.exec(f"{S}.clear('c3', 'n1'); return true;"); ready(api)
    # the faster version of the same model: both can be chosen here
    gpu = not api.eval("AiModels.cpuMode")
    api.exec("AiModels.makeHalf('sam21-tiny'); return true;")
    wait_until(lambda: F.item(api, "sam21-tiny", "half")["made"] and F.item(api, "sam21-tiny", "state") == "ready", 60, "the faster version"); ready(api)
    names = lambda: api.eval(f"{S}.versions.map(function(v) {{ return v.name }})")  # noqa: E731
    used = lambda: api.eval("AiModels.filePath('sam21-tiny', 'vision_encoder.onnx')")  # noqa: E731
    if gpu:
        check("a model with a faster version is in the list twice, the faster one is chosen", len(names()) == 2 and names()[0].endswith("(faster version)")
              and names()[1].endswith("(original)") and box("o.displayText") == names()[0] and "/half/" in used(), {"names": names(), "shown": box("o.displayText")})
        click(api, inside(MID, "maskAdd")); click(api, pic, 1, 0.5, 0.5); idle()
        for i, half in ((1, False), (0, True)):
            old = mask()["shots"][0]["file"]
            api.exec("var o = " + inside(MID, "maskModel") + f"; o.activated({i}); return true;")
            wait_until(lambda: mask()["shots"] and mask()["shots"][0]["file"] != old, 60, "the mask of the other version"); idle()
            check(f"chosen: {names()[i]}", box("o.displayText") == names()[i] and ("/half/" in used()) is half and not mask()["shots"][0]["error"],
                  {"shown": box("o.displayText"), "path": used()})
        api.exec(f"{S}.clear('c3', 'n1'); return true;"); ready(api)
    else:
        check("on the CPU only the original is there", len(names()) == 1 and "/half/" not in used(), {"names": names()})
    api.exec("AiModels.remove('sam21-tiny'); return true;"); ready(api)
    check("the model is deleted: out of the list", box("o.count") == 0 and "Download a model first" in note(), {"note": note()})

    print("PASS" if not R.fails else "FAIL: " + ", ".join(R.fails), flush=True)
    return 0 if not R.fails else 1


if __name__ == "__main__":
    sys.exit(main())
