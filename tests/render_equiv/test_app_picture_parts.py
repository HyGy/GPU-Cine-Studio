#!/usr/bin/env python3
"""Stabilisation tab of Logging: the parts of the picture (sky, road, water...): only those found are listed.

Made-up models with the ports of the real ones (ai_fixture.py), run by the real ONNX Runtime; without
it the test is skipped. With the real models: check_picture_parts_real.py.
"""
import glob
import json
import os
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ai_fixture as F  # noqa: E402
from clip_common import GcsApi, R, T, settle, snap  # noqa: E402
from test_app_grade_keyframes import click, inside, ready  # noqa: E402
from test_app_mask_track import FPS, MOVIE, edit, movie  # noqa: E402

check, wait_until, P, J = R.check, R.wait_until, R.P, json.dumps
LIBS = os.path.join(F.ROOT, "external_libs", "onnxruntime")
LW = "loggingWorkspaceLoader.item"
PN, MON = inside(LW, "loggingStabilisePanel"), inside(LW, "loggingStabiliseMonitor")


def main():
    need = [f["name"] for r in json.load(open(os.path.join(F.ROOT, "src/core/ml/models.json")))["runtimes"] for f in r["files"]]
    if any(not os.path.exists(os.path.join(LIBS, n)) for n in need):
        print("SKIP: ONNX Runtime is missing in external_libs/onnxruntime, run scripts/fetch-onnxruntime.sh", flush=True)
        return 3
    movie()
    api = GcsApi(timeout=90)
    wait_until(lambda: api.eval(f"!!(editingWorkspaceLoader.item && {P})") is True, 60, "workspace")
    T.load_fixture(api, "picture_parts", edit)
    api.exec(f"Backend.projectBinModel.addFile({J(MOVIE)}); return true;")
    wait_until(lambda: api.eval(f"Backend.projectBinModel.itemIdForPath({J(MOVIE)})") != "", 30, "import")
    item = api.eval(f"Backend.projectBinModel.itemIdForPath({J(MOVIE)})")
    wait_until(lambda: str(int(FPS)) in str(api.eval(f"Backend.projectBinModel.getItemMetadata({J(item)}).frameRate")), 60, "metadata")
    api.exec('root.currentWorkspace = "Logging"; return true;')
    wait_until(lambda: api.eval(f"!!{LW}") is True, 30, "Logging")
    settle()
    api.exec(f"{LW}.openItem({J(item)}, 3, 0); return true;")
    wait_until(lambda: api.eval(f"{PN}.file") == MOVIE and api.eval(f"{PN}.seconds") > 0, 30, "the clip in the monitor")
    p = lambda what: api.eval(f"{PN}.{what}")  # noqa: E731
    painted = lambda: api.eval(f"{MON}.painted").replace("%2F", "/").replace("%3D", "=").replace("%7C", "|")  # noqa: E731
    bar = inside(LW, "loggingSeekBar")

    def go(frame):
        api.exec(f"{bar}.seekTo({(frame + 0.5) * 1000 / FPS}); return true;")
        wait_until(lambda: abs(p("position") - frame / FPS) < 0.5 / FPS, 20, "the jump")

    def picture():
        """the drawn parts themselves, as [r, g, b, a] at a place of 0..1"""
        name = os.path.join(R.WORK, "parts.png")
        src = api.eval(f"{MON}.painted")
        api.exec(f"var i = Qt.createQmlObject('import QtQuick; Image {{ cache: false }}', root.contentItem); i.source = {J(src)}; i.grabToImage(function(r) {{ r.saveToFile({J(name)}); i.destroy() }}); return true;")
        wait_until(lambda: os.path.exists(name) and os.path.getsize(name) > 0, 10, "the drawn picture")
        settle()

        out = subprocess.run(["ffmpeg", "-v", "error", "-i", name, "-vf", "scale=40:40:flags=neighbor", "-f", "rawvideo", "-pix_fmt", "rgba", "-"], capture_output=True).stdout
        os.remove(name)
        return lambda x, y: list(out[(int(y * 40) * 40 + int(x * 40)) * 4:][:4])

    go(5)
    check("no model: it says so, the picture takes no clicks", "Download a model" in p("partsNote") and p("partsId") == "" and painted() == "", {"note": p("partsNote")})
    click(api, MON, 1, 0.5, 0.5); settle()
    check("... a click makes nothing", p("store.partsOf(" + J(MOVIE) + ").length") == 0, {})

    srv = F.Files()
    runtimes = F.real_runtimes(srv, LIBS)
    ids = [r["id"] for r in runtimes]
    F.set_list(api, runtimes, [F.parts_model(srv, "quick", ids), F.parts_model(srv, "good", ids), F.depth_model(srv, "far", ids), F.sam_model(srv, "sam21-tiny", ids)])

    def load(id):
        api.exec(f"AiModels.download({J(id)}); return true;")
        check("downloaded: " + id, F.wait_state(api, id, "ready", "failed") == "ready", {"error": F.item(api, id, "error")})

    # -- found, drawn
    load("quick")
    wait_until(lambda: p("found.id") or p("found.error"), 90, "the parts")
    wait_until(lambda: "/1023/" in painted(), 10, "drawn")
    at = picture()
    sky, road, car = at(0.5, 0.2), at(0.2, 0.9), at(0.8, 0.9)
    check("sky blue above, road yellow, vehicle red below", [round(s, 2) for s in p("found.share")] == [0.5, 0.25, 0.25] + [0] * 7
          and sky[2] > sky[0] and road[0] > road[2] and car[0] > car[2] and road[1] > car[1], {"share": p("found.share"), "sky": sky, "road": road, "car": car})
    check("without a distance model it says what is missing", "distance model" in p("partsNote") and p("found.depth") is False, {"note": p("partsNote")})
    chips = lambda: [k["part"] for k in p("allKinds") if api.eval(f"{inside(PN, 'stabPart_' + str(k['part']))}.visible")]  # noqa: E731
    check("only what is in the picture is listed", chips() == [0, 1, 2], {"chips": chips(), "others": [k["name"] for k in p("otherKinds")]})
    snap("parts_found.png")
    click(api, inside(PN, "stabPart_0"))
    wait_until(lambda: "/1022/" in painted(), 10, "the sky off")
    check("a button switches its colour off and on", picture()(0.5, 0.2)[3] == 0 and picture()(0.2, 0.9)[3] > 50, {"painted": painted()})
    click(api, inside(PN, "stabPart_0"))
    wait_until(lambda: "/1023/" in painted(), 10, "the sky on")

    # -- corrected by a click
    check("without a SAM the click says what it needs", api.exec(f"{PN}.clickPart = 1; {PN}.click(0.5, 0.5); return true;") is not None and "SAM" in p("clickNote"), {"note": p("clickNote")})
    api.exec(f"{PN}.clickPart = -1; return true;")
    load("sam21-tiny"); load("far")
    wait_until(lambda: p("found.depth") is True, 90, "the distances")
    click(api, inside(PN, "stabView_1"))
    wait_until(lambda: "/2047/" in painted(), 10, "the grid too")
    both = picture()
    check("colours and grid together", both(0.5, 0.2)[2] > 40 and p("partsState()")["view"] == "parts, depth grid", {"sky": both(0.5, 0.2)})
    click(api, inside(PN, "stabView_0"))
    wait_until(lambda: "/4095/" in painted(), 10, "only the grid")
    at = picture()
    below = [at((x + 0.5) / 40, (y + 0.5) / 40)[3] for x in range(40) for y in range(22, 39)]
    check("the grid: lines on the ground, none in the sky", sum(a > 60 for a in below) > 20 and sum(a == 0 for a in below) > 100 and all(at((x + 0.5) / 40, 0.2)[3] == 0 for x in range(40)),
          {"lines": sum(a > 60 for a in below), "free": sum(a == 0 for a in below), "note": p("partsNote")})
    snap("depth_grid.png")
    click(api, inside(PN, "stabView_0")); settle(); click(api, inside(PN, "stabView_1"))
    wait_until(lambda: "/1023/" in painted(), 10, "the colours")
    click(api, MON, 1, 0.5, 0.5); settle()
    check("nothing chosen: a click says to choose first; the magnifier is beside the mouse", "First choose" in p("clickNote") and p("corrections.length") == 0
          and api.eval(f"{inside(MON, 'partsMagnifier')}.visible") is True, {"note": p("clickNote")})
    click(api, inside(PN, "stabPick_1")); settle()
    check("the button behind the road: clicks make it road", p("clickPart") == 1 and p("clickNote") == "", {})
    water = [k["part"] for k in p("otherKinds")].index(4)
    api.exec(f"{inside(PN, 'stabOtherPart')}.activated({water}); return true;"); settle()
    check("Other...: water is listed too and chosen", p("clickPart") == 4 and chips() == [0, 1, 2, 4], {"chips": chips()})
    click(api, MON, 1, 0.5, 0.5)
    wait_until(lambda: "4=masks/" in painted() or p("clickNote"), 90, "the correction")
    at = picture()
    middle, above = at(0.5, 0.5), at(0.5, 0.05)
    check("the thing clicked belongs to the chosen part now, the rest stays", middle[1] > middle[0] and middle[1] >= middle[2] and above[2] > above[1], {"middle": middle, "above": above, "note": p("clickNote")})
    check("it is no object of the user's", p("store.of(" + J(MOVIE) + ").length") == 0 and p("store.partsOf(" + J(MOVIE) + ").length") == 1, {})
    snap("parts_corrected.png")
    ai = api.eval("projectCommands.monitorState().logging")
    check("the AI tool get_clip_monitor tells it", ai["visible"] and ai["tab"] == "Stabilisation" and ai["path"] == MOVIE and ai["position_frame"] == 5
          and [x["name"] for x in ai["pictureParts"]["parts"]] == ["Sky", "Road", "Vehicle or person"] and ai["pictureParts"]["corrected"] == ["Water"], ai)
    x, y = api.eval(f"(function(){{var q={MON}.mapToGlobal({MON}.width*0.95, {MON}.height*0.95); return [q.x, q.y]}})()")
    subprocess.run(["xdotool", "mousemove", "--sync", str(int(x)), str(int(y))], check=False); settle()
    inside_it = api.eval(f"(function(){{var m={inside(MON, 'partsMagnifier')}; var q = m.mapToItem({MON}.parent, 0, 0); return m.visible && q.x >= 0 && q.y >= 0 && q.x + m.width <= {MON}.parent.width && q.y + m.height <= {MON}.parent.height}})()")
    check("in the corner the magnifier stays in the monitor", inside_it is True, {})
    snap("magnifier_corner.png")
    go(9)
    wait_until(lambda: p("found.depth") is True and "/1023/" in painted(), 60, "another picture")
    check("another picture has its own, without the correction", "masks/" not in painted() and p("corrections.length") == 0, {"painted": painted()})
    go(5)
    wait_until(lambda: "4=masks/" in painted(), 30, "the corrected picture again")

    # -- saved
    api.exec("Backend.saveProject(); return true;") if api.eval("typeof Backend.saveProject === 'function'") else api.exec("root.saveProject(); return true;")
    saved = lambda: [o for f in glob.glob(os.path.join(R.WORK, "**", "masks", "objects.json"), recursive=True) for o in json.load(open(f)).get("objects", []) if o.get("part") == 4]  # noqa: E731
    wait_until(lambda: len(saved()) == 1, 20, "the correction in the project's objects.json")
    click(api, inside(PN, "stabTakeBack"))
    wait_until(lambda: "/1023/" in painted() and "masks/" not in painted(), 20, "taken back")
    check("Take Back: as it was found", p("corrections.length") == 0 and picture()(0.5, 0.45)[2] > 40, {})

    # -- a second model, playing
    load("good")
    wait_until(lambda: p("partsId") == "good" and p("found.id"), 90, "the better model")
    settle()
    check("the better one is used by itself, the list shows it", api.eval(f"{inside(PN, 'stabPartsModel')}.displayText") == "Parts: Good model" and api.eval(f"{inside(PN, 'stabPartsModel')}.visible"),
          {"shown": api.eval(f"{inside(PN, 'stabPartsModel')}.displayText")})
    api.exec(f"{inside(PN, 'stabPartsModel')}.activated(0); return true;"); settle()
    check("another can be chosen", p("partsId") == "quick" and api.eval(f"{inside(PN, 'stabPartsModel')}.displayText") == "Parts: Quick model", {})
    api.exec(f"{MON}.engine.play(); return true;")
    wait_until(lambda: p("playing") is True, 10, "playing")
    check("nothing is drawn while it plays", painted() == "", {"painted": painted()})
    api.exec(f"{MON}.engine.pause(); return true;"); settle()

    # -- a film of another shape: what lies over the picture never has the size of the one before
    other = os.path.join(R.WORK, "square.mp4")
    subprocess.run(["ffmpeg", "-v", "error", "-y", "-f", "lavfi", "-i", "testsrc2=s=480x480:r=25:d=2", "-pix_fmt", "yuv420p", other], check=True)
    api.exec(f"Backend.projectBinModel.addFile({J(other)}); return true;")
    wait_until(lambda: api.eval(f"Backend.projectBinModel.itemIdForPath({J(other)})") != "", 30, "import")
    shape = lambda: api.eval(f"[{PN}.file, {MON}.width / {MON}.height]")  # noqa: E731
    api.exec(f"{LW}.openItem(Backend.projectBinModel.itemIdForPath({J(other)}), 3, 0); return true;")
    seen = []
    def there():  # noqa: E306
        seen.append(shape())
        return seen[-1][0] == other and abs(seen[-1][1] - 1) < 0.01
    wait_until(there, 20, "the square film")
    check("another shape: never the new film with the old one's shape", all(abs(r - 1) < 0.01 for f, r in seen if f == other), {"seen": seen})
    api.exec(f"{LW}.openItem({J(item)}, 3, 0); return true;")
    wait_until(lambda: shape()[0] == MOVIE, 20, "the first film again")

    # -- the G mark of a graded clip on the timeline says what the grade does
    g = {"type": "grade", "enabled": True, "nodes": [{"id": "n1", "type": "corrector", "label": "Warm", "enabled": True, "params": {"temperature": 0.5}}], "links": []}
    api.exec(f"root.currentWorkspace = 'Editing'; {P}.setClipGrade('c1', {J(g)}, 'setup'); return true;"); ready(api)
    marks = "(function(){var l=[];(function F(o){if(!o)return;if(o.objectName==='gradeBadge'&&o.visible&&o.width>0)l.push(o);var c=o.children||[];for(var i=0;i<c.length;i++)F(c[i])})(%s);return l})()" % P
    wait_until(lambda: api.eval(f"{marks}.length") == 1, 10, "the G mark")
    x, y = api.eval(f"(function(){{var b={marks}[0], q=b.mapToGlobal(b.width/2, b.height/2); return [q.x, q.y]}})()")
    subprocess.run(["xdotool", "mousemove", "--sync", str(int(x)), str(int(y))], check=False)
    wait_until(lambda: api.eval(f"{marks}[0].tipOpen"), 5, "the tooltip of the G mark")
    check("the mouse on the G mark: a line for the node", api.eval(f"{marks}[0].tipOpen") == "01 Warm: Primaries", {"text": api.eval(f"{marks}[0].tipOpen")})
    settle(); snap("grade_tooltip.png")
    srv.close() if hasattr(srv, "close") else None
    print("\nRESULT:", "PASS" if not R.fails else "FAIL " + ", ".join(R.fails))
    return 1 if R.fails else 0


if __name__ == "__main__":
    sys.exit(main())
