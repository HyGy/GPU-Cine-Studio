#!/usr/bin/env python3
"""The Colour tab's Gallery: a still is the monitor's picture + the clip's
grade; compared beside the current picture (the scopes measure the split
picture), applied to a clip, renamed, deleted, saved with the project and by
Save As; and the same for an AI (list / save / compare / apply / delete_still).

Run through tests/render_equiv/run_app.sh (RE_TEST_SCRIPT).
"""
import glob
import json
import os
import shutil
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from clip_common import GcsApi, R, T, settle, snap, xdo  # noqa: E402
from test_app_push import find_js  # noqa: E402

check, wait_until, P, E, J = R.check, R.wait_until, R.P, R.E, json.dumps
CL = "editingWorkspaceLoader.item.colourLayout"
GP = CL + ".galleryPanel"


def ready(api):
    settle()
    wait_until(lambda: api.eval(f"{E}.previewSettled()") is True, 30, "preview")
    settle()


def seek(api, sec):
    api.exec(f"{E}.seek({round(sec * 1000)}); return true;")
    ready(api)


def grab(api):
    f = os.path.join(R.WORK, "gal.rgba")
    i = json.loads(api.eval(f"{E}.grabCanvasFrame({J(f)})"))
    return np.fromfile(f, np.uint8).reshape(i["height"], i["width"], 4)[:, :, :3].astype(int)


def png(path):
    import subprocess
    w, h = map(int, subprocess.check_output(["ffprobe", "-v", "error", "-show_entries", "stream=width,height", "-of", "csv=p=0:s=x", path], text=True).strip().split("x"))
    raw = subprocess.check_output(["ffmpeg", "-v", "error", "-i", path, "-f", "rawvideo", "-pix_fmt", "rgb24", "-"])
    return np.frombuffer(raw, np.uint8).reshape(h, w, 3).astype(int)


def point(api, js, fx=0.5, fy=0.5):
    return api.eval(f"(function(){{var i={js}; var p=i.mapToGlobal(i.width*{fx}, i.height*{fy}); return [Math.round(p.x),Math.round(p.y)]}})()")


def click(api, js, n=1, button=1, fx=0.5, fy=0.5):
    x, y = point(api, js, fx, fy)
    xdo("mousemove", "--sync", x, y)
    xdo("click", "--repeat", n, "--delay", 60, button)
    settle()


def named(n):
    return find_js("o.objectName===" + J(n))


def stills(api):
    return api.eval("Stills.stills")


def grade(api, cid):
    return api.eval(f"{P}.clipGrade({J(cid)})")


def main():
    api = GcsApi(timeout=90)
    wait_until(lambda: api.eval(f"!!(editingWorkspaceLoader.item && {P})") is True, 60, "workspace")
    path, _, _ = T.load_fixture(api, "gallery/one")
    ready(api)
    ids = {c["itemName"]: c["clipId"] for c in api.eval(f"{P}.clipsArray()") if c["hasVideo"]}
    graded, plain = ids["pic_a.mp4"], ids["pic.mp4"]
    check("a project without stills has no gallery", api.eval("JSON.parse(root.getCompleteProjectJSON()).gallery === undefined") is True, {})

    api.exec("root.currentWorkspace = 'Colour'; return true;"); ready(api)
    check("closed at first", api.eval(f"{GP}.visible") is False, {})
    click(api, named("galleryBarToggle"))
    check("the bar opens it", api.eval(f"{GP}.visible && {GP}.width >= 150") is True, {"w": api.eval(f"{GP}.width")})

    # --- take
    seek(api, 8.0)
    api.exec(f"{P}.selectOnly({J(graded)}); return true;"); ready(api)
    want = grab(api)
    click(api, named("takeStillButton"))
    api.exec("Stills.waitForFiles(); return true;"); settle()
    s = stills(api)
    file = os.path.join(os.path.dirname(path), s[0]["file"])
    check("+ Still: the monitor's picture, exactly, with the clip's grade", len(s) == 1 and s[0]["hasGrade"] and s[0]["clipName"] == "pic_a.mp4"
          and np.array_equal(png(file), want) and api.eval("Stills.grade('st1')") == grade(api, graded) is not None, {"still": s})
    check("it is an unsaved change", api.eval("root.hasUnsavedChanges()") is True, {})

    # --- compare
    seek(api, 1.0)
    api.exec(f"{P}.selectOnly({J(plain)}); return true;"); ready(api)
    now = grab(api)
    before = api.eval("Scopes.imageStats('waveform')")
    n = api.eval("Scopes.updateCount")
    click(api, named("still_st1"), fy=0.4)
    wait_until(lambda: api.eval(f"Scopes.updateCount > {n}") is True, 15, "scopes")
    check("a click compares", api.eval("Stills.compareId") == "st1" and api.eval(f"{named('stillCompare')}.visible") is True, {})
    after = api.eval("Scopes.imageStats('waveform')")
    check("the scopes measure the split picture", before != after, {"before": before, "after": after})
    wait_until(lambda: api.eval(f"{named('stillCompareImage')}.status") == 1, 15, "still shown")
    settle()
    snap("gallery_compare.png")
    x, y = point(api, named("stillCompareLine"))
    w = api.eval(f"{named('stillCompare')}.width")
    xdo("mousemove", "--sync", x, y); xdo("mousedown", 1)
    for d in (10, 40, 80):
        xdo("mousemove", "--sync", x + d, y)
    xdo("mouseup", 1); settle()
    sp = api.eval("Stills.split")
    check("the line is dragged", abs(sp - (0.5 + 80 / w)) < 0.02, {"split": sp, "width": w})
    check("the picture itself is untouched", np.array_equal(grab(api), now), {})
    xdo("key", "Escape"); settle()
    check("Esc ends it", api.eval("Stills.compareId") == "", {})

    # --- apply: double click, one undo step
    u = api.eval(f"{P}.undoCount")
    click(api, named("still_st1"), n=2, fy=0.4); ready(api)
    check("a double click applies the grade, one undo step, no comparison", grade(api, plain) == grade(api, graded) and api.eval(f"{P}.undoCount") == u + 1
          and api.eval("Stills.compareId") == "", {"label": api.eval(f"{P}.undoHistory.undoLabel")})
    T.steps(api, "undo", 1); ready(api)
    check("undone", grade(api, plain) is None and len(stills(api)) == 1, {})

    # --- rename, wipe direction
    click(api, named("still_st1"), button=3, fy=0.4)
    click(api, f"(function(){{var m={GP}.resources; for (var i=0;i<m.length;i++) if (m[i].objectName==='stillMenu') for (var k=0;k<m[i].count;k++) if (m[i].itemAt(k).objectName==='stillRenameItem') return m[i].itemAt(k)}})()")
    xdo("type", "Sunset"); xdo("key", "Return"); settle()
    check("renamed", stills(api)[0]["name"] == "Sunset" and api.eval(f"{GP}.editingId") == "", {"name": stills(api)[0]["name"]})

    # --- AI
    tool = lambda tool_name, **a: api.tool(tool_name, a, source="ai", client="claude")  # noqa: E731
    r = tool("save_still", time_s=1.0, name="Plain")
    st2 = r["still"]["id"]
    check("AI: save_still at a time", r["ok"] and r["still"]["clipName"] == "pic.mp4" and r["still"]["hasGrade"] is False and r["still"]["timeline"] == "Timeline 1"
          and r["still"]["width"] == want.shape[1], r)
    r = tool("list_stills")
    one = tool("list_stills", stillId="st1")
    check("AI: list_stills", [x["id"] for x in r["stills"]] == ["st1", st2] and "file" not in r["stills"][0] and one["stills"][0]["grade"]["nodes"], r)
    r = tool("compare_still", stillId=st2, time_s=1.0)
    d = r["levels"]["difference"]
    check("AI: the same picture has no difference", r["ok"] and all(abs(v) < 0.2 for c in ("red", "green", "blue", "luma") for v in d[c].values()), d)
    g = {"nodes": [{"id": "n1", "type": "corrector", "params": {"gain-r": 0.5}}]}
    tool("set_clip_grade", clipId=plain, grade=g); ready(api)
    r = tool("compare_still", stillId=st2, time_s=1.0)
    cur = grab(api) if api.eval(f"{E}.position") == 1000 else None
    d = r["levels"]["difference"]
    check("AI: less red gain shows as less red", d["red"]["white"] < -20 and abs(d["luma"]["mean"]) < 1.5 and d["warmth"] < -5, d)   # Lum Mix keeps the luma
    if cur is not None:
        check("AI: the numbers are the picture's", abs(r["levels"]["current"]["red"]["mean"] - cur[:, :, 0].mean() / 2.55) < 0.2, {"got": r["levels"]["current"]["red"], "want": cur[:, :, 0].mean() / 2.55})
    half = tool("compare_still", stillId=st2, time_s=1.0, region={"x": 0.5, "y": 0, "width": 0.5, "height": 1})
    check("AI: a region measures that part", half["levels"]["still"] != r["levels"]["still"], {})
    bad = [tool("compare_still", stillId="st99"), tool("compare_still", stillId=st2, region={"x": 0.8, "y": 0, "width": 0.5, "height": 1}),
           tool("apply_still", stillId=st2, clipIds=[plain]), tool("apply_still", stillId="st1", clipIds=["nope"])]
    check("AI: refusals say why", [b["error"]["code"] for b in bad] == ["not_found", "invalid_argument", "invalid_argument", "not_found"], {"r": bad})
    r = tool("apply_still", stillId="st1", clipIds=[plain]); ready(api)
    check("AI: apply_still", r["ok"] and r["applied"] and r["undoLabel"].startswith("AI: ") and grade(api, plain) == grade(api, graded), r)

    # --- saved, opened, saved as
    api.exec("root.saveProject(); return true;"); settle()
    check("saved", api.eval("root.hasUnsavedChanges()") is False, {})
    api.exec(f"root.loadProject({J(path)}); return true;")
    wait_until(lambda: api.eval("root.isProjectOpen && !loadingDialog.visible") is True, 60, "opened"); ready(api)
    check("opened again: the same stills", [(x["name"], x["hasGrade"], x["missing"]) for x in stills(api)] == [("Sunset", True, False), ("Plain", False, False)], {"stills": stills(api)})
    r = api.eval(f"root.saveProjectAs({J(os.path.join(R.WORK, 'gallery'))}, 'copy', 'copy')")
    copies = glob.glob(os.path.join(R.WORK, "gallery", "copy", "stills", "*", "*.png"))
    check("Save As takes the pictures along", r == "" and len(copies) == 2 and not any(x["missing"] for x in stills(api)), {"r": r, "copies": copies})

    # --- delete: the file goes with the save, not before
    r = tool("delete_still", stillId=st2)
    left = len([f for f in copies if os.path.exists(f)])
    api.exec("root.saveProject(); return true;"); settle()      # .bak still names it
    api.exec("root.saveProject(); return true;"); settle()
    gone = len([f for f in copies if os.path.exists(f)])
    check("deleted: its file only goes after saving; the first project keeps its own", r["ok"] and left == 2 and gone == 1 and len(stills(api)) == 1
          and len(glob.glob(os.path.join(os.path.dirname(path), "stills", "*", "*.png"))) == 2, {"left": left, "gone": gone})
    shutil.rmtree(os.path.join(R.WORK, "gallery", "copy", "stills"))
    api.exec("Stills.open(Backend.getSetting('project/location',''), Stills.toJson()); root.currentWorkspace = 'Colour'; return true;"); ready(api)
    r = tool("compare_still", stillId="st1")
    check("a missing picture is told", stills(api)[0]["missing"] is True and r["error"]["code"] == "not_found", {"r": r})
    snap("gallery_missing.png")

    print("PASS" if not R.fails else "FAIL: " + ", ".join(R.fails), flush=True)
    return 0 if not R.fails else 1


if __name__ == "__main__":
    sys.exit(main())
