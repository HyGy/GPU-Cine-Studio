#!/usr/bin/env python3
"""The Stabilisation tab of the Logging workspace (its looks; what it makes: test_app_stabiliser.py) and the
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
    check("no model: it says so and cannot be started", "Download a model" in p("stabNote", "text") and p("stabStart", "enabled") is False, {"note": p("stabNote", "text")})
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
    ready_ = p("stabSlider_bounce", "enabled")
    click(api, inside(PN, "stabOn_bounce"))
    check("an extra switched off: its slider rests; what does nothing yet cannot be moved", ready_ is True and p("stabSlider_bounce", "enabled") is False and p("stabSlider_near", "enabled") is False, {})
    snap("stabilise_extras.png")

    # -- the camera: found by typing, kept for the next time
    size = api.eval(f"[{PN}.pictureWidth, {PN}.pictureHeight]")
    fit = api.eval(f"Cameras.find('', {size[0]}, {size[1]}).length"), api.eval("Cameras.find('dji osmo_action 1', 4000, 3000)")
    check("the list: many of this shape; names are found in any writing, the same size first", fit[0] > 1000 and len(fit[1]) > 3 and "4000" in fit[1][0]["about"] and all("Action" in c["name"] for c in fit[1]), {"n": fit[0], "first": fit[1][:2]})
    api.exec(f"{inside(PN, 'stabScroll')}.contentY = 0; return true;"); settle()
    click(api, inside(PN, "stabCamera"))
    settle(timeout=0.5)
    xdo("type", "gopro hero7"); settle(timeout=0.6)
    snap("stabilise_camera.png")
    xdo("key", "Return"); settle()
    cam = api.eval(f"{PN}.camera")
    key = api.eval(f"{PN}.cameraKey")
    check("chosen with the keyboard and remembered", "HERO7" in api.eval(f"Cameras.camera({J(cam)}).name").upper().replace(" ", "") and api.eval(f"Backend.getSetting({J(key)}, '')") == cam
          and "GoPro" in p("stabCamera", "text"), {"camera": cam, "key": key, "text": p("stabCamera", "text")})

    # ... by itself, from what the file says
    made = os.path.join(os.environ["RE_OUT"] if os.environ.get("RE_OUT") else os.path.dirname(MOVIE), "osmo.mp4")
    with open(made, "wb") as f:         # only its header: the picture is another's
        udta = b"\xa9mdl" + b"DJI Osmo Action\0"
        udta = (len(udta) + 4).to_bytes(4, "big") + udta
        udta = (len(udta) + 8).to_bytes(4, "big") + b"udta" + udta
        f.write((len(udta) + 8).to_bytes(4, "big") + b"moov" + udta)
    api.exec(f"Cameras.modelOf({J(made)}); return true;")
    wait_until(lambda: api.eval(f"Cameras.modelOf({J(made)})") == "DJI Osmo Action", 10, "the file's header")
    hit = api.eval("(function(){var c=Cameras.match('DJI Osmo Action', 4000, 3000, 30000/1001); return [c.name, c.width, c.height]})()")
    check("the camera is recognised from the file", "Osmo Action" in hit[0] and hit[1:] == [4000, 3000], {"hit": hit})
    api.exec(f"Backend.setSetting({J(key)}, ''); {PN}.cameraNotes++; return true;")
    check("without one chosen by hand: what the file says, here nothing", api.eval(f"{PN}.camera") == "" and "not known" in p("stabCamera", "text"), {"text": p("stabCamera", "text")})

    # -- the sliders: of one width, two beside each other
    at = [api.eval(f"(function(){{var s={inside(PN, 'stabSlider_' + i)}, q=s.mapToItem({PN},0,0); return [q.x,q.y,s.width]}})()") for i in ("smoothing", "zoom")]
    check("the sliders are short, two in a row", abs(at[0][1] - at[1][1]) < 1 and at[1][0] > at[0][0] and 100 < at[0][2] < 200, {"at": at})

    api.exec(f"{PN}.anchors.rightMargin = {PN}.width - 420; return true;"); settle()
    narrow = [api.eval(f"(function(){{var s={inside(PN, 'stabSlider_' + i)}, q=s.mapToItem({PN},0,0); return [q.x,q.y,s.width]}})()") for i in ("smoothing", "zoom")]
    wide = api.eval(f"(function(){{var f={inside(PN, 'stabScroll')}; return [f.contentWidth, f.width, {inside(PN, 'stabSideways')}.visible]}})()")
    check("no room for two: still two in a row, and the field scrolls sideways", abs(narrow[0][1] - narrow[1][1]) < 1 and wide[0] > wide[1] + 50 and wide[2], {"at": narrow, "scroll": wide})
    snap("stabilise_narrow.png")
    api.exec(f"{PN}.anchors.rightMargin = 8; return true;"); settle()
    check("the list: no entry for an In-Out that is not kept", p("stabRange", "names") == ["Whole clip"], {"names": p("stabRange", "names")})

    # -- marking in Logging, by button and key; a kept part
    bin_ = "Backend.projectBinModel"
    marks = lambda: [int(x) for x in api.eval(f"Backend.binMarks({J(item)})")]  # noqa: E731
    parts = lambda: api.eval(f"{bin_}.keptParts({J(item)})")  # noqa: E731
    bar = inside(LW, "loggingSeekBar")

    def go(frame):
        api.exec(f"{bar}.seekTo({(frame + 0.5) * 1000 / FPS}); return true;")
        wait_until(lambda: api.eval(f"{bar}.busy") is False and abs(api.eval(f"{bar}.engine.position") - frame * 1000 / FPS) < 1000 / FPS, 20, "the jump")
    click(api, inside(LW, "loggingClearMarks"))
    check("Clear In and Out", marks() == [-1, -1] and api.eval(f"{inside(LW, 'loggingKeepPart')}.enabled") is False, {"marks": marks()})
    go(5)
    click(api, inside(LW, "loggingMarkIn"))
    go(24)
    api.exec("Backend.shortcuts.releaseTextFocus(); return true;")
    xdo("key", "o"); settle()
    check("In by its button, Out by its key", marks() == [5, 24], {"marks": marks()})
    grey = api.eval(f"[{inside(LW, 'seekBarStripes')}.visible, {inside(LW, 'seekBarStripes')}.works]")
    click(api, inside(LW, "seekBarStripes")); settle()
    check("the switch of the stripes is there, grey, while nothing is kept", grey == [True, False] and api.eval(f"{inside(LW, 'loggingSeekBar')}.timelinesOnly") is False, {"grey": grey})
    click(api, inside(LW, "loggingKeepPart")); settle()
    click(api, inside(LW, "loggingKeepPart")); settle()
    kept = parts()
    row = "vtc:part:" + kept[0]["id"]
    check("kept once as a virtual clip, selected in Virtual", len(kept) == 1 and abs(kept[0]["off"] - 5 / FPS) < 1e-6 and abs(kept[0]["len"] - 20 / FPS) < 1e-6
          and api.eval("Backend.loggingSelectedBinItemId") == row and api.eval(f"{bin_}.sectionOf({J(row)})") == "virtual", {"parts": kept})
    way = api.eval(f"{bin_}.ancestorIds({J(row)}).map(function(i){{return {bin_}.data({bin_}.indexFromItemId(i), ProjectBinModel.NameRole)}})")
    check("... under the file's own name in the timeline's folder, no folder of its own", way[-1] == os.path.basename(MOVIE) and way[-3:-1] == ["Timeline clips", "Timeline 1"], {"way": way})
    lanes = api.eval(f"{inside(LW, 'loggingSeekBar')}.lanes")
    check("the monitor's bar shows the part at its place", len(lanes) == 1 and len(lanes[0]) == 1 and lanes[0][0]["name"] == "Part 1" and abs(lanes[0][0]["off"] - 5 / FPS) < 1e-6, {"lanes": lanes})
    snap("stabilise_kept_part.png")
    stripes = lambda: [len(x) for x in api.eval(f"{inside(LW, 'loggingSeekBar')}.lanes")]  # noqa: E731
    click(api, inside(LW, "seekBarStripes")); settle()
    only = stripes(), api.eval(f"{inside(LW, 'seekBarStripes')}.visible"), api.eval("String(Backend.getSetting('monitor/stripesOfTimelines', false))")
    click(api, inside(LW, "seekBarStripes")); settle()
    check("the switch: only the stripes of the timelines, and all again", only == ([], True, "true") and stripes() == [1], {"only": only, "all": stripes()})
    click(api, inside(PN, "stabRange"))
    settle(timeout=0.5)
    snap("stabilise_range_list.png")
    import test_app_clip_monitor as C
    x, y = api.eval(f"(function(){{var q={inside(PN, 'stabRange')}.popup.contentItem.mapToGlobal(60, 1 * 26 + 13); return [q.x, q.y]}})()")
    C.click(api, x, y); settle()
    check("the part is in the list under Whole clip and can be chosen", api.eval(f"{PN}.range") == kept[0]["id"] and "20 frames" in p("stabLength", "text"), {"names": p("stabRange", "names"), "length": p("stabLength", "text")})
    click(api, inside(LW, "loggingClearMarks"))
    api.exec(f"{LW}.playPart({J(row)}); return true;")
    wait_until(lambda: marks() == [5, 24] and api.eval(f"{bar}.engine.playing") is True, 20, "the part plays")
    wait_until(lambda: api.eval(f"{bar}.engine.playing") is False, 20, "it stops at Out")
    settle()
    at = api.eval(f"{bar}.engine.position") * FPS / 1000
    check("the part is played and stops at its Out", 23 <= at <= 25, {"frame": at})
    api.exec(f"{bin_}.renameItem({J(row)}, 'Hairpin'); return true;")
    saved = json.loads(api.eval(f"{bin_}.toJson()"))
    found = [x for x in saved if x["id"] == item][0]["parts"]
    check("renamed and saved with the file; the file does not count as used", found[0]["name"] == "Hairpin" and api.eval(f"{bin_}.partsOf({J(item)}).length") == 0, {"saved": found})
    text = J(json.dumps(saved))
    api.exec(f"{bin_}.loadFromJson({text}); return true;")
    settle(timeout=0.5)
    check("there again after loading", [x["name"] for x in parts()] == ["Hairpin"] and api.eval(f"{bin_}.virtualClip({J(row)}).sourcePath") == MOVIE, {"parts": parts()})
    api.exec(f"{bin_}.removeItem({J(row)}); return true;")
    settle(timeout=0.5)
    check("deleted: only the part goes, the list falls back to the whole clip", parts() == [] and api.eval(f"{bin_}.itemIdForPath({J(MOVIE)})") == item and f"{N} frames" in p("stabLength", "text"), {"length": p("stabLength", "text")})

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
    tab = C.find(api, "settingsWindow.contentItem", "aiGroups", "o.titles[o.current]")
    check("Models... opens the model manager on its own tab", tab == "Stabilisation", {"tab": tab})
    snap("stabilise_models.png")
    print("\nRESULT:", "PASS" if not R.fails else "FAIL " + ", ".join(R.fails))
    return 1 if R.fails else 0


if __name__ == "__main__":
    sys.exit(main())
