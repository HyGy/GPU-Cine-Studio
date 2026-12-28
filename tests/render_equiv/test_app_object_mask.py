#!/usr/bin/env python3
"""The Object Mask palette of the Colour tab, in the running app (its SAMPLE data:
no model behind it yet): clicks on the picture, tracking, the finished mask's
settings, a model that has to be downloaded.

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

    api.exec(f"{S}.choose('sam3'); return true;"); ready(api)
    check("a model that is not here offers its download, the picture takes no clicks", api.eval(inside(MID, "maskDownload") + ".visible") is True
          and api.eval(f"{OV}.enabled") is False and enabled("maskForward") is False, {"text": api.eval(inside(MID, "maskAskText") + ".text")})
    snap("mask_download.png")
    click(api, inside(MID, "maskDownload"))
    wait_until(lambda: api.eval(inside(MID, "maskConvert") + ".visible") is True, 20, "downloaded")
    snap("mask_convert.png")
    click(api, inside(MID, "maskConvert"))
    check("downloaded, with its faster version", api.eval(f"{S}.model.ready && {S}.model.small && {S}.version === 'small'") is True and enabled("maskForward") is True, {})
    click(api, inside(MID, "maskClear"))
    check("clear", mask()["points"] == [], mask())

    print("PASS" if not R.fails else "FAIL: " + ", ".join(R.fails), flush=True)
    return 0 if not R.fails else 1


if __name__ == "__main__":
    sys.exit(main())
