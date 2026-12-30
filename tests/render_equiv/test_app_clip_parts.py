#!/usr/bin/env python3
"""The parts of a file in the clip monitors (ClipParts.qml).

  1  one used part: drawn under the bar, "Play In to Out" plays it and stops on its last frame
  2  own In / Out come first; previous / next In; more used parts: counted, a click leads to
     the file in "Virtual", which shows their number and the times of each
  3  the file's row in "Virtual" shows the whole file, a clip's row its part (with a speed: of the file)
  4  the monitor's menu: Show in Project Bin / Show in Virtual
  5  the workspace tabs follow when a button leads to Logging; the same parts there
  6  Show in Logging / Show in Editing: the same row in the other workspace's bin, its file
     in the monitor there, paused; a file, a row of "Virtual", a clip's part, a folder

Run through run_app.sh, see tests/manifest.py ("clip-parts").
"""
import json
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from clip_common import connect, load  # noqa: E402
import test_app_clip_monitor as C  # noqa: E402
from test_app_clip_monitor import CE, P, R, SM, T, check, find, idle, rect, settle, snap, wait_until, xd  # noqa: E402

J = json.dumps
W = "editingWorkspaceLoader.item"
L = "loggingWorkspaceLoader.item"
M = "Backend.projectBinModel"
F25 = 1 / 25


def main():
    api = connect()
    c = T.clip
    load(api, "cp", [c("a", "V1", "bars.mp4", 0.0, 1.0, off=1.0), c("b", "V1", "full.mp4", 5.0, 1.0, off=0.4),
                     c("d", "V1", "full.mp4", 7.0, 1.0, off=2.0), c("e", "V2", "full.mp4", 9.0, 1.0, off=2.4), c("f", "V2", "full.mp4", 11.0, 1.0, off=2.0)])
    settle()

    def press(name, root=W, button=1):
        x, y, w, h, vis = rect(api, root, name)
        assert vis, name + " is not visible"
        xd("mousemove", "--sync", int(x + w / 2), int(y + h / 2)); xd("click", button); settle()
    pos = lambda: api.eval(f"{CE}.position") / 1000  # noqa: E731
    near = lambda a, b, tol=0.03: abs(a - b) <= tol  # noqa: E731

    def item(name):
        return next(i for i in api.eval(f"{M}.fileItemsForCheck().map(function(f){{return [f.itemId,f.path]}})") if i[1].endswith(name))[0]

    def show(id_):
        api.exec(f"{W}.revealInBin({J(id_)}); {SM}.showItem({J(id_)}); return true;")
        wait_until(lambda: api.eval(f"{CE}.isBusy()") is False and api.eval(f"{CE}.duration") > 0, 20, "load"); settle()

    # (from the part's start to its last frame: it can only have been played)
    def until_stop():
        wait_until(lambda: api.eval(f"{SM}.parts.playing === null && !{CE}.playing"), 10, "stops by itself"); idle(api); settle()

    show(item("bars.mp4"))
    def lanes(root=W):
        """the green rows as drawn: [[from, to], ...] of each, in seconds of the 4 s file"""
        return find(api, root, "seekBarLanes", "(function(){var out=[];for(var i=0;i<o.children.length;i++){var l=o.children[i],r=[];if(l.modelData===undefined)continue;"
                    "for(var k=0;k<l.children.length;k++){var b=l.children[k];if(b.modelData!==undefined)r.push([b.x/l.width*4,(b.x+b.width)/l.width*4])}out.push(r)}return out})()")

    def drawn(want, root=W):
        got = lanes(root)
        return [len(x) for x in got] == [len(x) for x in want] and all(near(a, b, 0.05) for g, w in zip(got, want) for p, q in zip(g, w) for a, b in zip(p, q))
    check("one used part: drawn at its place", drawn([[(1, 2)]]) and find(api, W, "seekBarParts", "o.text") == "used", {"lanes": lanes()})
    press("playInOutButton"); until_stop()
    check("without marks: the used part, up to its last frame", near(pos(), 2.0 - F25, 0.021), {"pos": pos()})
    press("prevInButton"); idle(api); settle()
    check("previous In", near(pos(), 1.0, 0.021), {"pos": pos()})

    show(item("full.mp4"))
    check("more parts, one of them twice: counted once each; the overlapping one has a row of its own", find(api, W, "seekBarParts", "o.text") == "3 parts" and drawn([[(0.4, 1.4), (2, 3)], [(2.4, 3.4)]]), {"lanes": lanes()})
    snap("clip_parts.png")
    got = []
    for _ in range(3):
        press("nextInButton"); idle(api); settle(); got.append(pos())
    check("next In, one after the other", all(near(a, b, 0.021) for a, b in zip(got, (0.4, 2.0, 2.4))), {"got": got})
    press("prevInButton"); idle(api); settle()
    press("playInOutButton"); until_stop()
    check("the part that starts here, though another one is over it", near(pos(), 3.0 - F25, 0.021), {"pos": pos()})
    api.exec(f"Backend.setBinMarks({J(item('full.mp4'))}, 10, 29); return true;"); settle()
    xd("key", "alt+i"); until_stop()
    check("Alt+I: the marked part comes first", near(pos(), 29 * F25, 0.021), {"pos": pos()})
    api.exec(f"{SM}.parts.play(); return true;"); wait_until(lambda: api.eval(f"{CE}.playing") is True, 6, "plays")
    api.exec(f"{CE}.pause(); return true;"); settle()
    api.exec(f"{SM}.goTo(1.0); return true;"); idle(api); settle()
    api.exec(f"{SM}.play(); return true;"); time.sleep(1.2)
    check("stopped by hand: Play plays on after Out", api.eval(f"{CE}.playing") is True and pos() > 30 * F25 + 0.2, {"pos": pos()})
    api.exec(f"{CE}.pause(); return true;"); settle()

    press("seekBarParts"); settle()
    row = api.eval("Backend.selectedProjectBinItemId")
    ref = api.eval(f"{M}.virtualClip({J(row)})")
    check("a click on the number: the file in Virtual", find(api, W, "binTabs", "o.section") == "virtual" and ref.get("wholeFile") is True and ref.get("parts") == 3, {"row": row, "ref": ref})
    kids = lambda: api.eval(f"(function(){{var m={M},i=m.indexFromItemId({J(row)}),o=[];for(var r=0;r<m.rowCount(i);r++)o.push([m.data(m.index(r,0,i),ProjectBinModel.IdRole),m.virtualClip(m.data(m.index(r,0,i),ProjectBinModel.IdRole)).span]);return o}})()")  # noqa: E731
    spans = [k[1] for k in kids()]
    check("each clip's times in the file", spans[0] == "00:00:00.40 \u2013 00:00:01.40" and len(spans) == 4, {"spans": spans})
    snap("clip_parts_virtual.png")
    clip_row = kids()[1][0]
    api.exec(f"{SM}.openClip({J(clip_row)}); return true;"); idle(api); settle()
    part = api.eval(f"{SM}.range !== null")
    seen = lambda: [find(api, W, "clipMonitorDuration", "o.text"), api.eval(f"{SM}.sourcePart()"), len(lanes())]  # noqa: E731
    only = seen()
    press("seekBarWhole"); idle(api); settle()
    whole = seen()
    check("Whole file: all of it with this part alone drawn; Insert still takes the part", only[0] == "/ 00:00:01:00" and whole[0] == "/ 00:00:04:00" and drawn([[(2, 3)]])
          and only[1] == whole[1] == {"offset": 2, "duration": 1} and only[2] == 0 and near(pos(), 2.0, 0.021), {"only": only, "whole": whole, "lanes": lanes(), "pos": pos()})
    snap("clip_parts_whole.png")
    press("playInOutButton"); until_stop()
    check("... and In to Out plays it", near(pos(), 3.0 - F25, 0.021), {"pos": pos()})
    api.exec(f"{SM}.openClip({J(kids()[2][0])}); return true;"); idle(api); settle()
    check("the choice stays for the next clip", drawn([[(2, 3)]]) or drawn([[(2.4, 3.4)]]), {"lanes": lanes()})
    press("seekBarWhole"); idle(api); settle()
    check("only the part again", seen()[0] == "/ 00:00:01:00", {"seen": seen()})
    x, y, w, h = api.eval("(function(){function G(o){if(!o)return null;if(o.itemId===" + J(row) + "&&o.itemName!==undefined&&o.visible)return o;var c=o.children||[];"
                          "for(var i=0;i<c.length;i++){var r=G(c[i]);if(r)return r}return null}" + f"var o=G({W}),p=o.mapToGlobal(0,0);return [p.x,p.y,o.width,o.height]}})()")
    xd("mousemove", "--sync", int(x + w * 0.6), int(y + h / 2)); xd("click", 1); settle(); idle(api)
    check("a click on the file there: the whole file", part is True and api.eval(f"{SM}.range === null && {SM}.loadedItemId") == item("full.mp4") and api.eval(f"{SM}.chosenItem") == item("full.mp4"), {"part": part})
    api.exec(f"{P}.setClipSpeed && {P}.setClipSpeed('a', 0.5); return true;"); settle()

    # ---- the menu
    def menu(name):
        return api.eval(f"(function(){{var m={SM}.menu; for(var i=0;i<m.count;i++) if(m.itemAt(i).objectName==='{name}') return m.itemAt(i).enabled; return null}})()")
    press("clipMonitorPictureDrag", button=3)
    check("the picture's menu; not to where it is", api.eval(f"{SM}.menu.visible") is True and [menu("monitorShowInBin"), menu("monitorShowInVirtual")] == [True, False],
          {"bin": menu("monitorShowInBin"), "virtual": menu("monitorShowInVirtual")})
    snap("clip_parts_menu.png")
    xd("key", "Down"); xd("key", "Return"); settle()
    check("Show in Project Bin", find(api, W, "binTabs", "o.section") == "files" and api.eval("Backend.selectedProjectBinItemId") == item("full.mp4"), {})
    press("clipMonitorPictureDrag", button=3)
    check("... and back", menu("monitorShowInVirtual") is True and menu("monitorShowInBin") is False, {})
    xd("key", "Escape"); settle()

    # ---- the bin rows' menus
    def bin_row(id_, button, root=W):
        x, y, w, h = api.eval("(function(){function G(o){if(!o)return null;if(o.itemId===" + J(id_) + "&&o.itemName!==undefined&&o.visible)return o;var c=o.children||[];"
                              "for(var i=0;i<c.length;i++){var r=G(c[i]);if(r)return r}return null}" + f"var o=G({root}),p=o.mapToGlobal(0,0);return [p.x,p.y,o.width,o.height]}})()")
        xd("mousemove", "--sync", int(x + w * 0.6), int(y + h / 2)); xd("click", button); settle()
    bin_row(item("full.mp4"), 3); snap("clip_parts_binmenu.png")
    xd("key", "Down"); xd("key", "Return"); settle()
    check("a file's menu: Show in Virtual", find(api, W, "binTabs", "o.section") == "virtual" and api.eval("Backend.selectedProjectBinItemId") == row, {})
    bin_row(row, 3)
    xd("key", "Down"); xd("key", "Return"); settle()
    check("the menu of a file in Virtual: Show in Project Bin", find(api, W, "binTabs", "o.section") == "files" and api.eval("Backend.selectedProjectBinItemId") == item("full.mp4"), {})

    # ---- Logging
    tab = lambda name: api.eval("(function(){function G(o){if(!o)return null;if(o.Accessible&&o.Accessible.name==='Workspace " + name + "')return o;var c=o.children||[];"  # noqa: E731
                                "for(var i=0;i<c.length;i++){var r=G(c[i]);if(r)return r}return null}var o=G(root.contentItem);var p=o?o.mapToGlobal(o.width/2,o.height/2):null;return o?[String(o.color),p.x,p.y]:null})()")
    for name in ("Logging", "Editing"):
        _, x, y = tab(name)
        xd("mousemove", "--sync", int(x), int(y)); xd("click", 1); settle()
    api.exec(f"root.openInLogging({J(item('full.mp4'))}, 0, -1); return true;"); settle()
    xd("mousemove", "--sync", 700, 600); settle()
    check("a button leads to Logging: its tab is the lit one", tab("Logging")[0] == "#3daee9" and tab("Editing")[0] != "#3daee9", {"l": tab("Logging"), "e": tab("Editing")})
    LE = f"{L}.player"
    wait_until(lambda: api.eval(f"{LE}.duration") > 0 and api.eval(f"{LE}.isBusy()") is False, 20, "load"); settle()
    check("the marks and the number are in Logging too", find(api, L, "seekBarRange", "o.visible") is True and find(api, L, "seekBarParts", "o.text") == "3 parts" and drawn([[(0.4, 1.4), (2, 3)], [(2.4, 3.4)]], L), {})
    press("playInOutButton", L)
    wait_until(lambda: api.eval(f"{LE}.playing") is False and near(api.eval(f"{LE}.position") / 1000, 29 * F25, 0.05), 10, "stops at Out"); settle()
    at = api.eval(f"{LE}.position") / 1000
    check("In to Out plays there", near(at, 29 * F25, 0.021), {"pos": at})
    snap("clip_parts_logging.png")
    press("seekBarParts", L)
    check("the number leads to Virtual there", find(api, L, "loggingBinTabs", "o.section") == "virtual" and api.eval("Backend.loggingSelectedBinItemId") == row, {})

    # ---- a row of one bin in the other one
    place = lambda: api.eval("[root.currentWorkspace, Backend.selectedProjectBinItemId, Backend.loggingSelectedBinItemId]")  # noqa: E731
    lfile = lambda: str(api.eval(f"{L}.player.currentFile"))  # noqa: E731

    def other(id_, name, root):
        """right click on the row, then a click on the entry of its menu"""
        bin_row(id_, 3, root)
        x, y = api.eval("(function(){var s=[],o=root.Overlay.overlay;function G(o){if(!o)return null;if(o.objectName===" + J(name) + "&&o.visible)return o;var c=o.children||[];"
                        "for(var i=0;i<c.length;i++){var r=G(c[i]);if(r)return r}return null}var i=G(o),p=i.mapToGlobal(i.width/2,i.height/2);return [p.x,p.y]})()")
        snap(f"clip_parts_{name}.png")
        xd("mousemove", "--sync", int(x), int(y)); xd("click", 1); settle()
    bars, full = item("bars.mp4"), item("full.mp4")
    api.exec(f"{L}.showRow({J(bars)}); return true;"); settle(); settle()
    other(bars, "loggingShowInEditing", L)
    wait_until(lambda: api.eval(f"{SM}.loadedItemId") == bars and api.eval(f"{CE}.isBusy()") is False, 20, "load"); settle()
    check("Show in Editing: there, selected, in the monitor, paused", place()[:2] == ["Editing", bars] and find(api, W, "binTabs", "o.section") == "files" and api.eval(f"{CE}.playing") is False, {"at": place()})
    api.exec(f"{W}.revealInBin({J(full)}); return true;"); settle(); settle()
    other(full, "binShowInLogging", W)
    wait_until(lambda: lfile().endswith("full.mp4") and api.eval(f"{L}.player.isBusy()") is False, 20, "load"); settle()
    check("Show in Logging: the same there", [place()[0], place()[2]] == ["Logging", full] and find(api, L, "loggingBinTabs", "o.section") == "files" and api.eval(f"{L}.player.playing") is False, {"at": place(), "file": lfile()})

    clip = api.eval(f"{M}.virtualClipItemId({W}.timelineStore.activeId, 'a')")
    api.exec(f"{W}.revealInBin({J(clip)}); return true;"); settle(); settle()
    off = api.eval(f"{M}.virtualClip({J(clip)}).off")
    other(clip, "binVirtualShowInLogging", W)
    wait_until(lambda: lfile().endswith("bars.mp4") and near(api.eval(f"{L}.player.position") / 1000, off, 0.05), 20, "at the clip's start")
    check("a clip's row: selected in Virtual there, its file at its first picture", [place()[0], place()[2]] == ["Logging", clip] and find(api, L, "loggingBinTabs", "o.section") == "virtual", {"at": place()})
    other(clip, "loggingVirtualShowInEditing", L)
    wait_until(lambda: api.eval(f"{SM}.clip !== null && {SM}.clip.rowId") == clip, 20, "the part")
    check("... and back: the clip's part in the Clip Monitor", place()[:2] == ["Editing", clip], {"at": place()})

    folder = api.eval(f"{M}.addFolder('Day 1', '')"); settle()
    api.exec(f"{W}.revealInBin({J(folder)}); return true;"); settle(); settle()
    was = lfile()
    other(folder, "binFolderShowInLogging", W)
    check("a folder: selected there, the monitor stays", [place()[0], place()[2]] == ["Logging", folder] and lfile() == was, {"at": place()})
    print("\nRESULT:", "PASS" if not R.fails else "FAIL " + ", ".join(R.fails))
    return 1 if R.fails else 0


if __name__ == "__main__":
    sys.exit(main())
