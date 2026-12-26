#!/usr/bin/env python3
"""Colour tab: the A button's AI modes and the Gallery's LUTs page.

The real ONNX Runtime with made-up models: "AutoLUT" swaps red and blue,
"DeepLPF" squares the values. A LUT goes on a node of its own before the
selected one (used again the next time), its file into <project>/luts; it is
dragged onto nodes, brought in, exported, renamed, deleted, saved.

The runtimes come from external_libs/onnxruntime (scripts/fetch-onnxruntime.sh);
without them the test is skipped. Run through tests/render_equiv/run_app.sh.
"""
import glob
import json
import os
import re
import shutil
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ai_fixture as F  # noqa: E402
from clip_common import GcsApi, R, T, settle, snap, xdo  # noqa: E402
from test_app_gallery import CL, GP, click, grab, grade, named, point, ready, seek  # noqa: E402

check, wait_until, P, E, J = R.check, R.wait_until, R.P, R.E, json.dumps
LIBS = os.path.join(F.ROOT, "external_libs", "onnxruntime")
NE, NI = CL + ".nodeEditor", CL + ".nodeInspector"


def luts(api):
    return api.eval("Luts.luts")


def menu_item(menu, name):
    """An item of a Menu, wherever the Menu is declared."""
    return ("(function(){function f(o,d){ if(!o||d>40) return null; var l=[].concat(Array.from(o.resources||[]),Array.from(o.children||[]),"
            "o.contentItem&&o.contentItem!==o?[o.contentItem]:[]); for (var i=0;i<l.length;i++){ if (l[i].objectName===%s) return l[i]; var r=f(l[i],d+1); if (r) return r } return null }"
            "var m=f(%s,0); for (var k=0;k<m.count;k++) if (m.itemAt(k).objectName===%s) return m.itemAt(k)})()") % (J(menu), CL, J(name))


def main():
    if not all(glob.glob(os.path.join(LIBS, p)) for p in ("onnxruntime-linux-*.tgz", "onnxruntime_ep_webgpu-*.whl")):
        print("SKIP: scripts/fetch-onnxruntime.sh was not run", flush=True)
        return 77
    api = GcsApi(timeout=90)
    wait_until(lambda: api.eval(f"!!(editingWorkspaceLoader.item && {P})") is True, 60, "workspace")
    srv = F.Files()
    runtimes = F.real_runtimes(srv, LIBS)
    ids = [r["id"] for r in runtimes]
    a, d = F.model(srv, "autolut-v4-base", F.swap_model(), ids), F.model(srv, "deeplpf", F.square_model(), ids)
    a["attribution"] = "AI Color Correction by Nobody"
    F.set_list(api, runtimes, [a, d])

    path, _, _ = T.load_fixture(api, "auto_lut/one")
    home = os.path.dirname(path)
    ready(api)
    ids = {c["itemName"]: c["clipId"] for c in api.eval(f"{P}.clipsArray()") if c["hasVideo"]}
    cid, other = ids["pic.mp4"], ids["pic_a.mp4"]
    check("a project without LUTs says nothing about them", api.eval("JSON.parse(root.getCompleteProjectJSON()).luts === undefined") is True, {})
    api.exec("root.currentWorkspace = 'Colour'; Backend.setSetting('colour/autoMode', 'auto'); return true;"); ready(api)
    api.exec(f"if (!{GP}.visible) {CL}.toggleGallery(); return true;"); settle()
    seek(api, 1.0)
    api.exec(f"{P}.selectOnly({J(cid)}); {P}.setClipGrade({J(cid)}, {{id:'grade',type:'grade',enabled:true,nodes:[{{id:'n1',type:'corrector',enabled:true,params:{{}}}}]}}, 'one node'); return true;")
    ready(api)
    api.exec(f"{NE}.select('n1'); return true;"); ready(api)
    plain = grab(api)

    # --- not downloaded: the menu says so and leads to the settings
    click(api, named("autoModeButton"))
    texts = [api.eval(menu_item("autoModeMenu", "autoMode_" + m) + ".text") for m in ("auto", "autolut", "deeplpf")]
    check("the modes, with Download...", texts[0] == "Auto balance" and all(t.endswith("Download...") for t in texts[1:]), {"texts": texts})
    snap("auto_menu_download.png")
    click(api, menu_item("autoModeMenu", "autoMode_autolut"))
    check("a mode without its model opens Settings > AI > Models", api.eval("settingsWindow.visible") is True, {})
    api.exec("settingsWindow.close(); AiModels.download('autolut-v4-base'); AiModels.download('deeplpf'); return true;")
    for id in ("autolut-v4-base", "deeplpf"):
        F.wait_state(api, id, "ready", "failed")
    settle()

    def press(want=None):
        n = len(luts(api))
        click(api, named("autoBalanceButton"))
        wait_until(lambda: api.eval(f"!AutoColour.busy && {NI}.pointTool === ''") is True, 90, "the model's answer")
        ready(api)
        check(f"{want}: one more LUT", len(luts(api)) == n + 1, {"notice": api.eval(f"{NI}.autoNotice"), "luts": luts(api)})
        return luts(api)[-1]

    check("the chosen mode is remembered, its credit is in sight", api.eval("Backend.getSetting('colour/autoMode','')") == "autolut"
          and api.eval(f"{named('autoText')}.visible && {named('autoText')}.text") == "AI Color Correction by Nobody", {})

    # --- AutoLUT
    u = api.eval(f"{P}.undoCount")
    lut = press("AutoLUT")
    g = grade(api, cid)
    n = {x["id"]: x for x in g["nodes"]}
    links = {(x["from"], x["to"]) for x in g["links"]}
    check("the LUT is on a node of its own before the selected one, one undo step", set(n) == {"n1", "n2"} and n["n2"]["params"] == {"lut": lut["file"], "lutIntensity": 1}
          and n["n2"]["label"] == "AutoLUT" and links == {("src", "n2"), ("n2", "n1"), ("n1", "out")} and api.eval(f"{P}.undoCount") == u + 1
          and api.eval(f"{NE}.selectedNodeId") == "n1", {"grade": g})
    check("its name; the file's name has the date and the time", lut["name"] == "pic AutoLUT" and lut["credit"] == "AI Color Correction by Nobody"
          and re.fullmatch(r"luts/000/pic_AutoLUT_\d{8}-\d{6}\.cube", lut["file"]) is not None and os.path.exists(os.path.join(home, lut["file"])), {"lut": lut})
    now = grab(api)
    check("the picture: red and blue changed places", np.abs(now - plain[:, :, ::-1]).mean() < 1.5 and np.abs(now - plain).mean() > 5, {"off": float(np.abs(now - plain[:, :, ::-1]).mean())})

    # --- the LUT palette: an icon of its own, nothing of the LUT in Primaries
    ci = lambda name: named(name).replace("F(root.contentItem)", f"F({CL}.curvesInspector)")
    api.exec(f"{NE}.select('n2'); return true;"); ready(api)
    click(api, named("paletteTab_lut")); ready(api)
    check("the LUT icon: a dot, its panel has the LUT and the credit", api.eval(f"{named('paletteDot_lut')}.visible && {ci('paletteTitle')}.text === 'LUT'") is True
          and api.eval(f"{ci('nodeLutText')}.text") == lut["name"] and api.eval(f"{named('paletteDot_primaries')}.visible") is False, {})
    wait_until(lambda: api.eval(f"{ci('lutPicture')}.visible && {ci('lutPicture')}.children[0].status") == 1, 5, "the LUT's picture")
    snap("lut_palette.png")
    u = api.eval(f"{P}.undoCount")
    x, y = point(api, ci("slider_lutIntensity"), 0.9, 0.8); x2 = point(api, ci("slider_lutIntensity"), 0.5, 0.8)[0]
    xdo("mousemove", "--sync", x, y); xdo("mousedown", 1)
    for k in (0.3, 0.7, 1): xdo("mousemove", "--sync", round(x + (x2 - x) * k), y); settle()
    xdo("mouseup", 1); ready(api)
    v = [x for x in grade(api, cid)["nodes"] if x["id"] == "n2"][0]["params"]["lutIntensity"]
    check("half the intensity: one undo step, half the change in the picture", 0.35 < v < 0.65 and api.eval(f"{P}.undoCount") == u + 1
          and np.abs(grab(api) - (plain + (plain[:, :, ::-1] - plain) * v)).mean() < 2, {"v": v, "off": float(np.abs(grab(api) - (plain + (plain[:, :, ::-1] - plain) * v)).mean())})
    click(api, ci("lutRemoveButton")); ready(api)
    check("Remove", "lut" not in [x for x in grade(api, cid)["nodes"] if x["id"] == "n2"][0]["params"] and api.eval(f"{named('paletteDot_lut')}.visible") is False, {})
    T.steps(api, "undo", 2); ready(api)
    api.exec(f"{NE}.select('n1'); {CL}.showMiddle('curves'); return true;"); ready(api)

    # --- DeepLPF: the same node gets the other LUT, made from the same input
    click(api, named("autoModeButton")); click(api, menu_item("autoModeMenu", "autoMode_deeplpf"))
    lut2 = press("DeepLPF")
    g = grade(api, cid)
    n = {x["id"]: x for x in g["nodes"]}
    now, want = grab(api), (plain / 255.0) ** 2 * 255
    check("the automatic node is used again", set(n) == {"n1", "n2"} and n["n2"]["params"]["lut"] == lut2["file"] and n["n2"]["label"] == "DeepLPF", {"grade": g})
    check("the picture: squared", np.abs(now - want).mean() < 3, {"off": float(np.abs(now - want).mean())})
    check("no credit asked for, none shown", api.eval(f"{named('autoText')}.visible") is False, {})
    T.steps(api, "undo", 2); ready(api)
    check("two steps back: as it was; the LUTs stay in the list", len(grade(api, cid)["nodes"]) == 1 and len(luts(api)) == 2 and np.abs(grab(api) - plain).mean() < 0.5, {})

    # --- the same for an AI: any clip, any tab
    def ask(**o):
        r = json.loads(api.eval(f"root.studioCommand({J(json.dumps({'do': 'autoColour', **o}))})"))
        if "error" in r:
            return r
        out = {}
        def got():
            out["r"] = json.loads(api.eval("root.studioCommand(JSON.stringify({do: 'autoColourResult'}))"))
            return "working" not in out["r"]
        wait_until(got, 90, "the AI tool")
        ready(api)
        return out["r"]
    api.exec(f"root.currentWorkspace = 'Editing'; {P}.setClipGrade({J(other)}, null, 'none'); return true;"); ready(api)
    u, head, was = api.eval(f"{P}.undoCount"), api.eval(f"{E}.position"), api.eval(f"{P}.serializeTimelineState()")
    r = ask(clipId=other, method="autolut")
    g = grade(api, other)
    check("AI: a clip without a grade gets one node with the LUT, one undo step", r.get("nodeId") == "n1" and [x["params"] for x in g["nodes"]] == [{"lut": r["file"], "lutIntensity": 1}]
          and api.eval(f"{P}.undoCount") == u + 1 and len(luts(api)) == 3, {"r": r, "grade": g})
    check("the playhead is back", abs(api.eval(f"{E}.position") - head) <= 1, {"now": api.eval(f"{E}.position"), "was": head})
    t = api.eval(f"{P}.clipTiming({J(other)})")
    seek(api, t["startTime"] + 0.5)
    now = grab(api)
    T.steps(api, "undo", 1); ready(api)
    check("the picture: red and blue changed places; undo: all as it was", np.abs(now - grab(api)[:, :, ::-1]).mean() < 1.5 and api.eval(f"{P}.serializeTimelineState()") == was, {})
    seek(api, 1.0)
    r = ask(clipId=cid, method="deeplpf", nodeId="n1", time_s=1.0)
    n = {x["id"]: x for x in grade(api, cid)["nodes"]}
    check("AI: before the node of an existing grade", set(n) == {"n1", "n2"} and r["nodeId"] == "n2" and np.abs(grab(api) - want).mean() < 3, {"r": r, "off": float(np.abs(grab(api) - want).mean())})
    r = ask(clipId=cid, method="autolut")
    n = {x["id"]: x for x in grade(api, cid)["nodes"]}
    check("again: the same node", set(n) == {"n1", "n2"} and n["n2"]["params"]["lut"] == r["file"] and np.abs(grab(api) - plain[:, :, ::-1]).mean() < 1.5, {"r": r})
    check("refused: no such node, a time outside the clip", [ask(clipId=cid, method="autolut", **x).get("error", {}).get("code") for x in ({"nodeId": "n9"}, {"time_s": 999})] == ["invalid_argument"] * 2, {})
    T.steps(api, "undo", 3)
    api.exec("Luts.luts.slice(2).forEach(function(l){ Luts.remove(l.id) }); root.currentWorkspace = 'Colour'; return true;"); ready(api)
    api.exec(f"{P}.selectOnly({J(cid)}); return true;"); ready(api)
    api.exec(f"{NE}.select('n1'); return true;"); ready(api)

    # --- the LUTs page
    click(api, named("galleryPage_luts"))
    wait_until(lambda: api.eval(f"{named('lutGrid')}.count") == 2, 10, "list")
    click(api, named("lut_" + lut["id"]), fy=0.4)
    check("a click only chooses", len(grade(api, cid)["nodes"]) == 1 and "lut" not in grade(api, cid)["nodes"][0]["params"] and api.eval(f"{named('applyLutButton')}.enabled") is True, {})
    click(api, named("applyLutButton")); ready(api)
    check("Apply: on the selected node", grade(api, cid)["nodes"][0]["params"].get("lut") == lut["file"], {"grade": grade(api, cid)})
    snap("luts_page.png")
    T.steps(api, "undo", 1); ready(api)

    def drag(name, to):
        x, y = point(api, named(name), 0.5, 0.4)
        xdo("mousemove", "--sync", x, y); xdo("mousedown", 1)
        for k in (0.1, 0.5, 0.95, 1):
            xdo("mousemove", "--sync", round(x + (to[0] - x) * k), round(y + (to[1] - y) * k))
            settle()
        shown = api.eval(f"{named('lutDrop')}.over")
        snap("luts_drag.png")
        xdo("mouseup", 1); ready(api)
        return shown

    api.exec(f"{NE}.select(''); {NE}.fit(); return true;"); settle()
    over = drag("lut_" + lut2["id"], [round(v) for v in api.eval(f"(function(){{var p={NE}.nodeScreenCenter('n1'); return [p.x,p.y]}})()")])
    check("dragged onto a node", over == "n1" and grade(api, cid)["nodes"][0]["params"].get("lut") == lut2["file"], {"over": over, "grade": grade(api, cid)})
    view = point(api, named("lutDrop"), 0.5, 0.95)
    over = drag("lut_" + lut["id"], view)
    g = grade(api, cid)
    check("dropped beside the nodes: a new node at the end", over == "" and len(g["nodes"]) == 2 and g["nodes"][1]["params"].get("lut") == lut["file"]
          and any(x["from"] == g["nodes"][1]["id"] and x["to"] == "out" for x in g["links"]), {"over": over, "grade": g})

    # --- rename, export, import, delete
    click(api, named("lut_" + lut["id"]), button=3, fy=0.4); click(api, menu_item("lutMenu", "lutRenameItem"))
    xdo("type", "Swap"); xdo("key", "Return"); settle()
    check("renamed, also in the node's palette", luts(api)[0]["name"] == "Swap", {"luts": luts(api)})
    out = os.path.join(R.WORK, "exported.cube")
    r = api.eval(f"Luts.exportFile({J(lut['id'])}, {J(out)})")
    check("exported", r["ok"] and open(out, "rb").read() == open(os.path.join(home, lut["file"]), "rb").read(), r)
    api.exec(f"{GP}.lutList.bringIn({J(out)}); return true;"); settle()
    third = luts(api)[-1]
    check("brought in", third["name"] == "exported" and third["method"] == "" and os.path.exists(os.path.join(home, third["file"])), {"lut": third})
    bad = os.path.join(R.WORK, "bad.cube")
    open(bad, "w").write("LUT_1D_SIZE 2\n0 0 0\n1 1 1\n")
    api.exec(f"{GP}.lutList.bringIn({J(bad)}); return true;"); settle()
    check("a 1D LUT is refused with the reason", len(luts(api)) == 3 and "1D" in api.eval(f"{GP}.notice"), {"notice": api.eval(f"{GP}.notice")})
    api.exec(f"{named('lutGrid')}.positionViewAtBeginning(); return true;"); settle()
    click(api, named("lut_" + lut["id"]), button=3, fy=0.4); click(api, menu_item("lutMenu", "lutDeleteItem"))
    check("a LUT in use is not deleted", len(luts(api)) == 3 and "uses this LUT" in api.eval(f"{GP}.notice"), {"notice": api.eval(f"{GP}.notice")})

    # --- a locked track, another clip selected meanwhile
    n = len(luts(api))
    api.exec(f"{NE}.select('n1'); return true;"); ready(api)
    # the moment the model starts, the other clip is selected
    api.exec(f"function f() {{ if (AutoColour.busy) {{ AutoColour.busyChanged.disconnect(f); {P}.selectOnly({J(other)}) }} }} AutoColour.busyChanged.connect(f); return true;")
    click(api, named("autoBalanceButton"))
    wait_until(lambda: len(luts(api)) == n + 1, 60, "answer"); ready(api)
    check("another clip was selected: it is left alone, the LUT is kept", grade(api, other) is None or "lut" not in json.dumps(grade(api, other)), {"g": grade(api, other)})
    check("and the user is told", len(luts(api)) == n + 1 and "Gallery" in api.eval(f"{NI}.autoNotice"), {"notice": api.eval(f"{NI}.autoNotice")})

    # --- saved, opened, saved as
    api.exec("root.saveProject(); return true;"); settle()
    api.exec(f"root.loadProject({J(path)}); return true;")
    wait_until(lambda: api.eval("root.isProjectOpen && !loadingDialog.visible") is True, 60, "opened"); ready(api)
    check("opened again: the same LUTs", [x["name"] for x in luts(api)][:3] == ["Swap", "pic DeepLPF", "exported"] and not any(x["missing"] for x in luts(api)), {"luts": luts(api)})
    seek(api, 1.0)
    before = grab(api)
    r = api.eval(f"root.saveProjectAs({J(os.path.join(R.WORK, 'auto_lut'))}, 'copy', 'copy')")
    copy = os.path.join(R.WORK, "auto_lut", "copy")
    shutil.move(os.path.join(home, "luts"), os.path.join(home, "luts_away"))       # the copy needs nothing of the first
    api.exec(f"root.loadProject({J(os.path.join(copy, 'copy.gpucs'))}); return true;")
    wait_until(lambda: api.eval("root.isProjectOpen && !loadingDialog.visible") is True, 60, "opened"); ready(api)
    seek(api, 1.0)
    check("Save As takes the LUTs along", r == "" and not any(x["missing"] for x in luts(api)) and np.abs(grab(api) - before).max() <= 1 and np.abs(before - plain).mean() > 3, {"r": r})

    # --- deleted: the file goes with the save
    file = os.path.join(copy, third["file"])
    api.exec(f"root.currentWorkspace = 'Colour'; Luts.remove({J(third['id'])}); return true;"); settle()
    kept = os.path.exists(file)
    api.exec("root.saveProject(); root.saveProject(); return true;"); settle()
    check("deleted: its file and picture only go after saving", kept and not os.path.exists(file) and not os.path.exists(file[:-5] + ".png")
          and os.path.exists(os.path.join(copy, lut["file"])), {})

    print("PASS" if not R.fails else "FAIL: " + ", ".join(R.fails), flush=True)
    return 0 if not R.fails else 1


if __name__ == "__main__":
    sys.exit(main())
