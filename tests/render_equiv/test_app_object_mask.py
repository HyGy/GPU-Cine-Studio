#!/usr/bin/env python3
"""The Object Mask palette of the Colour tab, in the running app (its SAMPLE data:
no model behind it yet): clicks on the picture, tracking, the finished mask's
settings; the models are managed in Settings.

Run through tests/render_equiv/run_app.sh (RE_TEST_SCRIPT).
"""
import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from clip_common import GcsApi, R, T, snap  # noqa: E402
from test_app_grade_keyframes import CL, MID, click, inside, point, ready, seek  # noqa: E402
from test_app_tracker import grade  # noqa: E402
from clip_common import xdo  # noqa: E402

check, wait_until, P = R.check, R.wait_until, R.P
S, OV = CL + ".maskSample", CL + ".maskOverlay"


def main():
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
    check("no model yet: says so, the picture takes no clicks", "Download a model first" in note() and api.eval(f"{OV}.enabled") is False
          and "not downloaded" in api.eval(inside(MID, "maskModel") + ".displayText"), {"note": note()})
    snap("mask_no_model.png")
    click(api, inside(MID, "maskModels"))
    api.wait_for("settingsWindow.visible", 10); ready(api)
    check("Models... opens the model manager on the Object Mask tab, with both models", settings("aiGroups", "o.titles[o.current]") == "Object Mask"
          and settings("aiModel_sam21-tiny", "o.visible") is True and settings("aiModel_sam3", "o.visible") is True, {"tab": settings("aiGroups", "o.titles[o.current]")})
    snap("mask_models_page.png")
    api.exec("settingsWindow.close(); return true;"); ready(api)
    api.exec(f"{S}.choose('sam3'); {S}.pretend = true; return true;"); ready(api)
    check("the chosen model", api.eval(inside(MID, "maskModel") + ".displayText") == "SAM 3" and api.eval("Backend.getSetting('colour/maskModel', '')") == "sam3", {})
    check("the palette asks for a click, nothing to track yet", note().startswith("Click the object") and enabled("maskForward") is False, {"note": note()})
    snap("mask_empty.png")

    pic = inside(OV, "maskOverlayMouse")
    click(api, pic, 1, 0.45, 0.45); click(api, pic, 1, 0.52, 0.55)
    check("two clicks: two points on this frame, a mask at once", len(mask()["points"]) == 2 and all(p["add"] for p in mask()["points"])
          and api.eval(inside(OV, "maskOverlayCanvas") + ".visible") is True and enabled("maskForward") is True, mask())
    click(api, inside(MID, "maskSubtract")); click(api, pic, 1, 0.6, 0.6)
    check("the minus tool takes away", [p["add"] for p in mask()["points"]] == [True, True, False], mask())
    snap("mask_points.png")
    click(api, pic, 3, 0.6, 0.6)
    check("a right click on a point removes it", len(mask()["points"]) == 2, mask())
    click(api, inside(MID, "maskAdd"))
    seek(api, 9.0)
    check("no mask on another frame before tracking", "No mask on this frame" in note() and api.eval(inside(OV, "maskOverlayCanvas") + ".visible") is False, {"note": note()})
    seek(api, 8.2)
    x, y = point(api, inside(MID, "maskBoth")); xdo("mousemove", "--sync", x, y); xdo("click", 1)
    wait_until(lambda: api.eval(f"{S}.running && {S}.progress > 0.6") is True, 20, "tracking")
    snap("mask_tracking.png")
    wait_until(lambda: api.eval(f"{S}.running") is False, 30, "tracked")
    media = api.eval(f"{MID}.maskPanel.media")
    check("tracked over the whole clip", abs(mask()["from"] - media["from"]) < 0.01 and abs(mask()["to"] - media["to"]) < 0.01, mask())
    seek(api, 9.0)
    check("and there is a mask on the other frame", api.eval(inside(OV, "maskOverlayCanvas") + ".visible") is True, {"note": note()})
    click(api, inside(MID, "maskInvert"))
    check("invert", mask()["invert"] is True, mask())
    click(api, inside(MID, "maskInvert"))

    click(api, inside(MID, "maskClear"))
    check("clear", mask()["points"] == [], mask())

    print("PASS" if not R.fails else "FAIL: " + ", ".join(R.fails), flush=True)
    return 0 if not R.fails else 1


if __name__ == "__main__":
    sys.exit(main())
