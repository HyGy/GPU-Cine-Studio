#!/usr/bin/env python3
"""File > Export / Import Timeline with our own file (.gpucst) and straight from
another project (.gpucs): a whole project goes into a second one and comes back
the same (records, pictures, after saving and loading too); names, bin folders,
sources that are there already, embedded files, missing media, damaged files.

Run through tests/render_equiv/run_app.sh (RE_TEST_SCRIPT).
"""
import hashlib
import json
import os
import shutil
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import nested_fixture as N  # noqa: E402
import test_app_clip_monitor as C  # noqa: E402
import test_app_render as R  # noqa: E402
import test_app_timelines as T  # noqa: E402
from clip_common import seek, undo_count  # noqa: E402
from gcs_api import GcsApi, settle  # noqa: E402
from test_app_colour_tab import canvas_frame  # noqa: E402

check, wait_until, P, E, S, J = R.check, R.wait_until, R.P, R.E, N.S, json.dumps
SRC, DST, OUT = (os.path.join(R.WORK, d) for d in ("tf_src", "tf_dst", "tf_out"))
BIN = "JSON.parse(Backend.projectBinModel.toJson())"


def make_source():
    """Main (transition, linked picture and sound, Outer's content twice) uses Inner; Alone uses nothing."""
    path, _n1, _n2 = T.make_project(SRC)
    os.makedirs(os.path.join(SRC, "luts"), exist_ok=True)
    with open(os.path.join(SRC, "luts", "neg.cube"), "w") as f:
        f.write("LUT_3D_SIZE 2\n" + "".join(f"{1 - r} {1 - g} {1 - b}\n" for b in (0, 1) for g in (0, 1) for r in (0, 1)))
    with open(path) as f:
        p = json.load(f)
    p["projectSettings"]["name"] = "Day 1"
    p["projectSettings"]["description"] = "MY SECRET SETTING"
    main, alone = p["timelines"]["items"]
    grade = [{"id": "grade", "type": "grade", "enabled": True,
              "nodes": [{"id": "n1", "type": "corrector", "enabled": True, "label": "skin", "params": {"saturation": 0.4}},
                        {"id": "n2", "type": "lut3d", "enabled": True, "label": "", "params": {"lut-file": "luts/neg.cube", "intensity": 0.6}},
                        {"id": "n3", "type": "corrector", "enabled": True, "label": "", "params": {"gamma": 1.2}}],
              "keyMixers": [{"id": "km1", "x": 90, "y": 200, "params": {"inputs": [{"mode": "add"}, {"mode": "subtract"}]}}],
              "keyLinks": [{"from": "n1", "to": "km1", "port": 0}, {"from": "n1", "to": "km1", "port": 1}, {"from": "km1", "to": "n3", "port": 0}]}]
    inner = N.inner_clips()
    next(c for c in inner if c["clipId"] == "c")["effects"] = J(grade)
    tracks = [N.track("V3"), N.track("V2", name="Over"), N.track("V1"), N.track("A1"), N.track("A2", volume=0.5, pan=-0.6)]
    state = dict(main["state"], clips=inner, tracks=tracks)
    item = {"id": "tl3", "name": "Inner", "comment": "a note", "settings": dict(main["settings"]), "view": main["view"], "state": state}
    nest = dict(clipKind="timeline", timelineRef="tl3", nestedLength=N.LEN / N.FPS, itemPath="", sourceItemId="")
    main["name"] = "Outer"
    main["state"]["clips"] += [T.clip("nv", "V1", "Inner", 11, 7, link="na", group="g9", **nest),
                               T.clip("na", "A1", "Inner", 11, 7, link="nv", group="g9", vid=False, **nest)]
    alone["name"] = "Alone"
    p["timelines"].update(items=[main, alone, item], count=3, nextId=4)
    src = p["projectBin"]["sourceFiles"]
    pick = {s["name"]: s for s in src}
    for s in src:
        size = os.path.getsize(os.path.join(R.MEDIA, s["name"]))
        s["source"] = {"size": str(size), "mtime": "1"}
    p["projectBin"]["sourceFiles"] = [
        {"id": "f1", "type": "folder", "name": "Cam", "children": [
            {"id": "f2", "type": "folder", "name": "A", "children": [pick["bars.mp4"], pick["full.mp4"]]}, pick["pic_a.mp4"]]},
        pick["pic.mp4"], pick["rot.mp4"]]
    with open(path, "w") as f:
        json.dump(p, f, indent=1)
    return path


def store(api):
    """{name: comparable timeline}: clip ids replaced by the clip's place, timeline ids by names."""
    tl = json.loads(api.eval(f"JSON.stringify({S}.getTimelinesJSONObject())"))
    names = {t["id"]: t["name"] for t in tl["items"]}
    out = {}
    for t in tl["items"]:
        clips = sorted(t["state"]["clips"], key=lambda c: (c["trackId"], c["startTime"]))
        at = {c["clipId"]: i for i, c in enumerate(clips)}
        rows = []
        for c in clips:
            # written once a timeline was open; the same as not there
            r = {"transitionBorder": 0, "transitionInvert": False}
            r.update({k: v for k, v in c.items() if k not in ("clipId", "waveformPath", "sourceItemId", "linkGroupId", "itemPath", "effects")})
            r["linkedClipId"], r["transitionOriginalBId"] = at.get(c["linkedClipId"]), at.get(c["transitionOriginalBId"])
            r["grouped"] = c["linkGroupId"] != ""
            r["itemPath"] = c["itemPath"].replace("file://", "")
            r["effects"] = json.loads(c["effects"].replace(SRC + "/luts", "luts")) if c["effects"] else []
            if c.get("timelineRef"):
                r["timelineRef"] = names[c["timelineRef"]].split(" (")[0]
            rows.append(r)
        out[t["name"]] = {"tracks": t["state"]["tracks"], "clips": rows, "settings": t["settings"], "comment": t["comment"],
                          "masterVolume": t["state"]["masterVolume"]}
    return out


def ids(api):
    tl = json.loads(api.eval(f"JSON.stringify({S}.getTimelinesJSONObject())"))
    return [t["id"] for t in tl["items"]], [c["clipId"] for t in tl["items"] for c in t["state"]["clips"]], tl


def tree(items, at=""):
    out = []
    for i in items:
        if i["type"] == "folder":
            out += tree(i["children"], at + i["name"] + "/")
        else:
            out.append(at + i["name"])
    return sorted(out)


def open_project(api, path, n):
    api.exec(f"root.loadProject({J(path)}); return true;")
    wait_until(lambda: api.eval(f"!!(root.isProjectOpen && {P} && !loadingDialog.visible && root.currentProjectFilePath() === {J(path)}"
                                f" && {S}.order.length === {n})") is True, 90, "open " + path)
    api.exec('root.currentWorkspace = "Editing"; root.autosaveEnabled = false; return true;')
    settle()


def show(api, tid):
    api.exec(f"{S}.switchTo({J(tid)}, null); return true;")
    wait_until(lambda: api.eval(f"{S}.activeId === {J(tid)} && !loadingDialog.visible && {E}.previewSettled()") is True, 60, "show " + tid)
    settle()


def pictures(api, tag, times):
    out = []
    for i, t in enumerate(times):
        seek(api, t)
        out.append(canvas_frame(api, f"tf_{tag}{i}.rgba").astype(int))
    return out


def worst(a, b):
    d = [int(abs(x - y).max()) for x, y in zip(a, b)]
    for i, m in enumerate(d):
        if m > 1:       # both next to the logs
            for n, x in (("got", a[i]), ("was", b[i])):
                f = os.path.join(os.environ.get("GCS_TEST_RESULT_DIR", R.WORK), f"diff{len(R.fails)}_{i}_{n}.png")
                subprocess.run(["ffmpeg", "-v", "error", "-y", "-f", "rawvideo", "-pix_fmt", "rgba", "-s", f"{x.shape[1]}x{x.shape[0]}",
                                "-i", "-", f], input=x.astype("uint8").tobytes(), check=False)
    print("largest differences", d, "in pixels", [int((abs(x - y).max(axis=2) > 1).sum()) for x, y in zip(a, b)])
    return max(d)


def do_import(api, path, names=None):
    """Through the window; names: only these rows. Returns what the window said."""
    before = api.eval(f"{S}.order.length")
    api.exec(f"timelineImportDialog.load({J(path)}); return true;"); settle()
    if names is not None:
        api.exec(f"var d = timelineImportDialog; d.chosen = d.rows.filter(function(r) {{ return {J(names)}.indexOf(r.name) >= 0 }})"
                 ".map(function(r) { return r.id }); return true;")
        settle()
    w = api.eval("(function(){var d=timelineImportDialog; return {error: d.error, rows: d.rows.map(function(r){return r.name}),"
                 " chosen: d.chosen.length, along: d.comeAlong, missing: d.found.ok ? d.found.missing : [], notes: d.found.ok ? d.found.notes : []}})()")
    if os.environ.get("RE_SCREENSHOT"):
        C.snap(f"import_{before}.png")
    if w["error"]:
        return w
    api.exec("timelineImportDialog.doImport(); return true;")
    wait_until(lambda: api.eval(f"{S}.order.length > {before} && !loadingDialog.visible && !{S}.suppressCapture && {E}.previewSettled()") is True, 60, "import")
    settle()
    return w


def digest(path):
    with open(path, "rb") as f:
        return hashlib.sha256(f.read()).hexdigest(), os.stat(path).st_mtime_ns


def main():
    api = GcsApi(timeout=90)
    wait_until(lambda: api.eval(f"!!(editingWorkspaceLoader.item && {P})") is True, 60, "workspace")
    shutil.rmtree(OUT, ignore_errors=True)
    os.makedirs(OUT)

    # --- export
    src = make_source()
    open_project(api, src, 3)
    was = store(api)
    show(api, "tl3")
    inner_pics = pictures(api, "si", (0.5, 2.5, 4.5, 6.0))
    show(api, "tl1")
    outer_pics = pictures(api, "so", (3.5, 8.0, 12.5, 17.0))
    ops = undo_count(api)
    api.exec("timelineExportDialog.present('gpucst'); return true;")
    api.wait_for("timelineExportDialog.visible"); settle()
    d = api.eval("[timelineExportDialog.own, timelineExportDialog.chosen, timelineExportDialog.notes]")
    check("export window: our own format, the open timeline chosen, the LUT is only named", d[0] is True and d[1] == ["tl1"]
          and len(d[2]) == 1 and "LUT" in d[2][0], {"window": d})
    if os.environ.get("RE_SCREENSHOT"):
        C.snap("export.png")
    one, whole = os.path.join(OUT, "one.gpucst"), os.path.join(OUT, "whole.gpucst")
    api.eval(f"timelineExportDialog.exportTo({J(one)})")
    names = [(t["name"], t["inner"]) for t in json.load(open(one))["timelines"]]
    check("one timeline: the one inside it goes along, the third does not", names == [("Outer", False), ("Inner", True)], {"names": names})
    api.exec("timelineExportDialog.present('gpucst'); var d = timelineExportDialog;"
             " d.chosen = d.rows.map(function(r) { return r.id }); d.embed = true; return true;"); settle()
    if os.environ.get("RE_SCREENSHOT"):
        C.snap("export_whole.png")
    ok = api.eval(f"timelineExportDialog.exportTo({J(whole)})")
    text = open(whole).read()
    f = json.loads(text)
    check("whole project: three timelines, the LUT in it; no settings, no cache paths", ok is True and len(f["timelines"]) == 3
          and "data" in f["files"][0] and "SECRET" not in text and ".cache" not in text, {"files": [x["ref"] for x in f["files"]]})
    check("the export changes nothing in the project", store(api) == was and undo_count(api) == ops, {})
    api.exec("root.saveProject(); return true;")

    # --- into another project, which has a timeline "Outer", pic.mp4 and bars.mp4 already
    dst, n1, _n2 = T.load_fixture(api, "tf_dst", lambda t: t.replace('"Short"', '"Outer"'))
    mine, bin0 = store(api), api.eval(BIN)
    old_ids = ids(api)
    w = do_import(api, whole)
    check("import window: three timelines, all chosen, nothing missing", w["rows"] == ["Outer", "Alone", "Inner"] and w["chosen"] == 3
          and w["missing"] == [] and w["along"] == [], {"window": w})
    now = store(api)
    check("three new timelines; the taken name says where it is from; the first one is open",
          list(now) == ["Timeline 1", "Outer", "Outer (Day 1)", "Alone", "Inner"] and api.eval(f"{S}.activeId") == "tl3", {"names": list(now)})
    check("the project's own timelines are as before", all(now[k] == mine[k] for k in mine), {})
    same = {k: now[n] == was[k] for k, n in (("Outer", "Outer (Day 1)"), ("Alone", "Alone"), ("Inner", "Inner"))}
    diff = [{k: [x.get(k), y.get(k)] for k in x if x.get(k) != y.get(k)}
            for k, n in (("Outer", "Outer (Day 1)"), ("Alone", "Alone"), ("Inner", "Inner")) for x, y in zip(was[k]["clips"], now[n]["clips"])]
    check("everything on them came over: tracks, clips, effects, keyframes, grade, title, links", all(same.values()),
          {"same": same, "differ": [x for x in diff if x][:4]})
    tl_ids, clip_ids, full = ids(api)
    check("every id is new", len(set(clip_ids)) == len(clip_ids) and not set(clip_ids) & {"a", "b", "c", "nv", "na"}
          and set(old_ids[1]) <= set(clip_ids), {})
    bin1 = api.eval(BIN)
    check("sources that were there are not added again; the others are in their places",
          tree(bin1) == sorted(tree(bin0) + ["small.mp4", "tone440.mov", "tone1000.mov"]), {"bin": tree(bin1)})
    new = [c for t in full["items"][2:] for c in t["state"]["clips"] if c["itemPath"]]
    known = api.eval("Backend.projectBinModel.fileItemsForCheck().map(function(x) { return x.itemId })")
    check("every clip knows its source", all(c["sourceItemId"] in known for c in new), {})
    check("the same pictures", worst(pictures(api, "do", (3.5, 8.0, 12.5, 17.0)), outer_pics) <= 1, {})
    show(api, "tl5")
    check("the same pictures in the inner one (wipe, keyframes, title, LUT and key mixer)",
          worst(pictures(api, "di", (0.5, 2.5, 4.5, 6.0)), inner_pics) <= 1, {})

    # --- save and load
    api.exec("root.saveProject(); return true;")
    open_project(api, dst, 5)
    check("the same after saving and loading", store(api) == now, {})
    check("the same pictures then", worst(pictures(api, "ri", (0.5, 2.5, 4.5, 6.0)), inner_pics) <= 1
          if api.eval(f"{S}.activeId") == "tl5" else False, {"active": api.eval(f"{S}.activeId")})

    # --- straight from the project file, one timeline; the folders come over
    before = digest(src), sorted(os.listdir(SRC))
    dst2, _a, _b = T.load_fixture(api, "tf_dst2", lambda t: json.dumps(
        dict(json.loads(t), projectBin={"sourceFiles": [s for s in json.loads(t)["projectBin"]["sourceFiles"] if s["name"] != "full.mp4"]})))
    mine, bin0 = store(api), api.eval(BIN)
    w = do_import(api, src, ["Outer"])
    check("from a project file: every timeline is listed, the one inside comes along", w["rows"] == ["Outer", "Alone", "Inner"]
          and w["along"] == ['"Inner"'], {"window": w})
    check("two came over, whole", list(store(api)) == ["Timeline 1", "Short", "Outer", "Inner"] and store(api)["Outer"] == was["Outer"]
          and store(api)["Inner"] == was["Inner"], {"names": list(store(api))})
    check("its bin folders came over", "Cam/A/full.mp4" in tree(api.eval(BIN)), {"bin": tree(api.eval(BIN))})
    whole2, bin1 = store(api), api.eval(BIN)
    done = []
    for n, what in ((-1, mine), (1, whole2)):
        done.append(api.eval(f"{P}.stepHistory({n})"))
        wait_until(lambda: api.eval(f"!loadingDialog.visible && !{S}.suppressCapture") is True, 60, "undo / redo of the import"); settle()
        done += [store(api) == what, tree(api.eval(BIN)) == tree(bin0 if n < 0 else bin1)]
    check("undo takes the timelines, the sources and the folders away, redo brings them back", done == [True] * 6, {"done": done})
    check("the other project was only read", (digest(src), sorted(os.listdir(SRC))) == before, {})

    # --- the media and the LUT are gone
    p = json.loads(text)
    for i in p["bin"]:
        if i["type"] != "folder" and i["name"] == "small.mp4":
            i["path"] = "/gone/small.mp4"
            i["relativePath"] = "nowhere/small.mp4"
    lost = json.loads(json.dumps(p).replace(os.path.join(R.MEDIA, "small.mp4"), "/gone/small.mp4").replace(SRC, "/gone/project"))
    json.dump(lost, open(os.path.join(OUT, "lost.gpucst"), "w"))
    w = do_import(api, os.path.join(OUT, "lost.gpucst"), ["Inner"])
    check("a missing file is said before the import", w["missing"] == ["/gone/small.mp4"], {"window": w})
    wait_until(lambda: api.eval("Backend.mediaAvailability.missing.map(function(m) { return m.path })") == ["/gone/small.mp4"], 20, "missing media")
    cube = os.path.join(os.path.dirname(dst2), "Imported files", "neg.cube")
    check("it is in Missing Media; the embedded LUT was written into the project and is used",
          os.path.exists(cube) and any(cube in c["effects"] for c in api.eval(f"{P}.clipsArray()")), {})
    seek(api, 6.0)
    check("the graded picture is the same with it", worst(pictures(api, "li", (6.0,)), inner_pics[3:]) <= 1, {})

    # --- files that cannot be read: said, and nothing changes
    keep, kbin, files = store(api), api.eval(BIN), sorted(os.listdir(os.path.dirname(cube)))
    said = {}
    for name, content in (("cut", text[:5000]), ("newer", text.replace('"version": "1.0"', '"version": "9.0"')), ("foreign", '{"a": 1}')):
        bad = os.path.join(OUT, name + ".gpucst")
        open(bad, "w").write(content)
        said[name] = do_import(api, bad)["error"]
        check(f"{name} file: nothing to import", api.eval("timelineImportDialog.rows.length === 0 && timelineImportDialog.chosen.length === 0") is True, {})
    if os.environ.get("RE_SCREENSHOT"):
        C.snap("import_bad.png")
    api.exec("timelineImportDialog.close(); return true;")
    check("each says what is wrong", "damaged" in said["cut"] and "newer version" in said["newer"] and "not a timeline" in said["foreign"], said)
    check("the project is as it was", store(api) == keep and api.eval(BIN) == kbin and sorted(os.listdir(os.path.dirname(cube))) == files, {})
    print("PASS" if not R.fails else "FAIL: " + ", ".join(R.fails), flush=True)
    return 0 if not R.fails else 1


if __name__ == "__main__":
    sys.exit(main())
