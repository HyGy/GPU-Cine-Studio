#!/usr/bin/env python3
"""The Stabilisation tab of the Logging workspace (its looks: nothing is computed yet) and the
left side with Media Browser and Project Bin that collapses as one.
Run through tests/render_equiv/run_app.sh (RE_TEST_SCRIPT).
"""
import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from clip_common import GcsApi, R, T, settle, snap  # noqa: E402
from test_app_grade_keyframes import click, inside, xdo  # noqa: E402
from test_app_mask_track import FPS, MOVIE, N, edit, movie  # noqa: E402

check, wait_until, P, J = R.check, R.wait_until, R.P, json.dumps
LW = "loggingWorkspaceLoader.item"
PN = inside(LW, "loggingStabilisePanel")


def main():
    movie()
    api = GcsApi(timeout=90)
    wait_until(lambda: api.eval(f"!!(editingWorkspaceLoader.item && {P})") is True, 60, "workspace")
    T.load_fixture(api, "stabilise", edit)
    api.exec(f"Backend.projectBinModel.addFile({J(MOVIE)}); return true;")
    wait_until(lambda: api.eval(f"Backend.projectBinModel.itemIdForPath({J(MOVIE)})") != "", 30, "import")
    item = api.eval(f"Backend.projectBinModel.itemIdForPath({J(MOVIE)})")
    wait_until(lambda: "25" in str(api.eval(f"Backend.projectBinModel.getItemMetadata({J(item)}).frameRate")), 60, "metadata")
    api.exec('root.currentWorkspace = "Logging"; return true;')
    wait_until(lambda: api.eval(f"!!{LW}") is True, 30, "Logging")
    settle()
    p = lambda n, what: api.eval(f"{inside(PN, n)}.{what}")  # noqa: E731
    side = lambda what: api.eval(f"{inside(LW, 'loggingSide')}.{what}")  # noqa: E731

    # -- the tab
    click(api, inside(LW, "infoTab_3"))
    check("the fourth tab opens Stabilisation and is remembered", api.eval(f"{PN}.visible") is True and int(api.eval("Backend.getSetting('logging/infoTab', 0)")) == 3
          and p("stabWhy", "visible") is True, {"why": p("stabWhy", "text")})
    api.exec(f"{LW}.openItem({J(item)}, 3, 0); return true;")
    wait_until(lambda: api.eval(f"{PN}.file") == MOVIE and api.eval(f"{PN}.seconds") > 0, 30, "the clip in the monitor")
    settle()
    check("it says that nothing is computed yet, and cannot be started", "nothing is stabilised yet" in p("stabNote", "text") and p("stabStart", "enabled") is False, {})
    check("whole clip: its length", f"{N} frames" in p("stabLength", "text"), {"text": p("stabLength", "text"), "n": N})
    snap("stabilise_tab.png")

    # -- values: typed ones are kept within their range, an extra can be switched off
    api.exec(f"var f={inside(PN, 'stabValue_zoom')}; f.forceActiveFocus(); f.selectAll(); return true;")
    xdo("type", "1.25"); xdo("key", "Return"); settle()
    zoom = api.eval(f"{PN}.values.zoom"), p("stabSlider_zoom", "value")
    api.exec(f"var f={inside(PN, 'stabValue_zoom')}; f.forceActiveFocus(); f.selectAll(); return true;")
    xdo("type", "9"); xdo("key", "Return"); settle()
    check("a typed value moves the slider, a too big one stops at the end", abs(zoom[0] - 1.25) < 1e-6 and abs(zoom[1] - 1.25) < 1e-6 and api.eval(f"{PN}.values.zoom") == 2 and p("stabValue_zoom", "text").startswith("2"), {"zoom": zoom})
    api.exec(f"var f={inside(PN, 'stabScroll')}; f.contentY = Math.max(0, f.contentHeight - f.height); return true;")
    settle()
    click(api, inside(PN, "stabOn_sky"))
    check("an extra switched off: its slider rests", p("stabSlider_sky", "enabled") is False and p("stabSlider_near", "enabled") is True, {})
    snap("stabilise_extras.png")

    # -- In to Out
    api.exec(f"{PN}.inOut = true; return true;")
    none = p("stabLength", "text")
    api.exec(f"Backend.setBinMarks({J(item)}, 10, 29); return true;")
    settle(timeout=0.5)
    check("In-Out: says when none is set, then counts the part", "No In or Out" in none and "20 frames" in p("stabLength", "text") and f"{20 / FPS:.1f} s" in p("stabLength", "text"), {"none": none, "set": p("stabLength", "text")})

    # -- the left side
    monitor = lambda: api.eval(f"{inside(LW, 'loggingMonitorSurround')}.width")  # noqa: E731
    before, wide = side("width"), monitor()
    click(api, inside(LW, "loggingSideCollapseToggle"))
    settle(timeout=0.5)
    check("collapsed: only the thin bar stays, the monitor and the tabs get the place", side("width") <= 12 and monitor() > wide + before - 30 and api.eval("String(Backend.getSetting('logging/sideCollapsed', false))") == "true",
          {"before": before, "now": side("width"), "monitor": [wide, monitor()]})
    snap("stabilise_collapsed.png")
    click(api, inside(LW, "loggingSideCollapseToggle"))
    settle(timeout=0.5)
    check("opened again: as wide as it was", abs(side("width") - before) < 2 and abs(monitor() - wide) < 2, {"before": before, "now": side("width")})

    # -- its models
    api.exec(f"{inside(PN, 'stabScroll')}.contentY = 0; return true;")
    settle()
    click(api, inside(PN, "stabModels"))
    settle(timeout=0.5)
    import test_app_clip_monitor as C
    tab = C.find(api, "settingsWindow.contentItem", "aiGroups", "o.titles[o.current]")
    check("Models... opens the model manager on its own tab", tab == "Stabilisation", {"tab": tab})
    snap("stabilise_models.png")
    print("\nRESULT:", "PASS" if not R.fails else "FAIL " + ", ".join(R.fails))
    return 1 if R.fails else 0


if __name__ == "__main__":
    sys.exit(main())
