#!/usr/bin/env python3
"""File > Export / Import Timeline with Final Cut Pro XML (.fcpxml): the cut goes
into a second project and is the same there (records, pictures, after saving and
loading too), what is left out is said first, damaged files change nothing.

Run through tests/render_equiv/run_app.sh (RE_TEST_SCRIPT).
"""
import json
import os
import shutil
import sys
import xml.etree.ElementTree as ET

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import test_app_clip_monitor as C  # noqa: E402
import test_app_render as R  # noqa: E402
import test_app_timeline_file as F  # noqa: E402
import test_app_timelines as T  # noqa: E402
from clip_common import undo_count  # noqa: E402
from gcs_api import GcsApi, settle  # noqa: E402

check, wait_until, P, S, J = R.check, R.wait_until, R.P, F.S, json.dumps
SRC, OUT = (os.path.join(R.WORK, d) for d in ("fx_src", "fx_out"))
VOLUME = J([{"id": "v", "type": "volume", "name": "volume", "enabled": True, "params": {"volume": 0.5}}])
ZOOM = J([{"id": "z", "type": "transform", "enabled": True, "params": {"fposx": -40.5, "fposy": 25, "fwidth": 300, "fheight": 210}}])
TIMES = (1.0, 3.5, 5.0, 12.0, 16.0)     # A (zoomed), the dissolve, B, the two clips of the inner timeline


def make_source():
    """Main: a dissolve, linked picture and sound (graded, half as loud), a clip on V2, a timeline inside."""
    path, _n1, _n2 = T.make_project(SRC)
    with open(path) as f:
        p = json.load(f)
    main, short = p["timelines"]["items"]
    main["name"] = "Main & more"
    main["state"]["clips"][0]["transitionCutOffset"] = 0.48      # the file holds whole frames
    nest = dict(clipKind="timeline", timelineRef="tl2", nestedLength=8, itemPath="", sourceItemId="")
    main["state"]["clips"] += [
        T.clip("top", "V2", "rot.mp4", 8, 2, 1),
        T.clip("nv", "V1", "Short", 11, 7, link="na", group="g9", **nest),
        T.clip("na", "A1", "Short", 11, 7, link="nv", group="g9", vid=False, **nest)]
    next(c for c in main["state"]["clips"] if c["clipId"] == "c4")["effects"] = VOLUME
    next(c for c in main["state"]["clips"] if c["clipId"] == "c1")["effects"] = ZOOM
    main["state"]["tracks"] = [T.tr("V2", "video")] + main["state"]["tracks"]
    for c in short["state"]["clips"]:
        c["effects"] = ""
    short["state"]["clips"].append(T.clip("s3", "A1", "pic_a.mp4", 1, 3, hasA=True, vid=False))
    with open(path, "w") as f:
        json.dump(p, f, indent=1)
    return path


def cut(api):
    """{timeline name: its cut}; only what the format holds."""
    tl = json.loads(api.eval(f"JSON.stringify({S}.getTimelinesJSONObject())"))
    names = {t["id"]: t["name"].removesuffix(" 2") for t in tl["items"]}      # "Short 2": the name was taken
    out = {}
    for t in tl["items"]:
        clips = sorted(t["state"]["clips"], key=lambda c: (c["trackId"], c["startTime"]))
        at = {c["clipId"]: i for i, c in enumerate(clips)}
        rows = []
        for c in clips:
            r = {k: round(c[k], 4) for k in ("startTime", "durationSeconds", "sourceOffset", "transitionDuration", "transitionCutOffset")}
            r.update({k: c[k] for k in ("trackId", "itemName", "clipKind", "hasTransition")})
            r["file"] = c["itemPath"].replace("file://", "")
            r["inner"] = names[c["timelineRef"]] if c.get("timelineRef") else ""
            r["linked"], r["next"] = at.get(c["linkedClipId"]), at.get(c["transitionOriginalBId"])
            r["volume"] = [round(e["params"]["volume"], 2) for e in json.loads(c["effects"] or "[]") if e["type"] == "volume"]
            r["place"] = [[round(e["params"][k], 1) for k in ("fposx", "fposy", "fwidth", "fheight")]
                          for e in json.loads(c["effects"] or "[]") if e["type"] == "transform"]
            rows.append(r)
        out[t["name"]] = {"clips": rows, "tracks": [[x["trackId"], x["type"]] for x in t["state"]["tracks"]],
                          "size": [int(t["settings"]["width"]), int(t["settings"]["height"]), float(t["settings"]["fps"])]}
    return out


def bin_read(api):
    """The app has looked at every source (its data goes into the file)."""
    wait_until(lambda: all(i.get("metadata") and i.get("source") for i in api.eval(F.BIN)), 60, "metadata of the sources")
    settle()


def differ(a, b):
    d = [{k: [x[k], y[k]] for k in x if x[k] != y[k]} for x, y in zip(a["clips"], b["clips"])]
    return {"clips": [x for x in d if x][:5], "count": [len(a["clips"]), len(b["clips"])], "tracks": [a["tracks"], b["tracks"]], "size": [a["size"], b["size"]]}


def step(api, what):
    """undo / redo from the panel, as the keys and the menu do; what the notice said ("" = done)."""
    ok = api.eval(f"{P}.stepHistory({-1 if what == 'undo' else 1})")
    wait_until(lambda: api.eval(f"!loadingDialog.visible && !{S}.suppressCapture") is True, 60, what)
    settle()
    return ok


def undo_import(api, now, mine, bin0, bin1):
    """The import is the first step of every timeline that came with it."""
    ids = api.eval(f"{S}.order")
    first, a, b = ids[0], ids[-2], ids[-1]
    names = lambda: list(cut(api))                                          # noqa: E731
    label = api.eval(f"[{P}.canUndo, {P}.undoHistory.undoLabel, {P}.undoCount]")
    api.exec(f"var p={P}, i=0; while (p.tracksModel.get(i).type !== 'audio') i++; p.setTrackVolume(i, 0.3); return true;"); settle()
    edited = undo_count(api)
    api.exec(f"{S}.switchTo({J(b)}, null); return true;"); settle()
    refused = step(api, "undo")
    check("import undo: the first step; refused while another timeline of it was changed since",
          label == [True, "Import timeline", 1] and edited == 2 and refused is False and names() == list(now),
          {"label": label, "edited": edited, "refused": refused})
    api.exec(f"{S}.switchTo({J(a)}, null); return true;"); settle()
    one, two = step(api, "undo"), step(api, "undo")
    check("import undo: both timelines are gone, the one before is open, the bin is as it was", one is True and two is True
          and cut(api) == mine and api.eval(f"{S}.activeId") == first and api.eval(F.BIN) == bin0, {"names": names()})
    back = [step(api, "redo"), undo_count(api), api.eval(f"{P}.undoHistory.redoCount")]
    check("import redo: both are back with their later steps", back == [True, 1, 1] and cut(api) == now and api.eval(f"{S}.activeId") == a
          and api.eval(f"{S}.order") == ids and api.eval(F.BIN) == bin1, {"back": back})


def main():
    api = GcsApi(timeout=90)
    wait_until(lambda: api.eval(f"!!(editingWorkspaceLoader.item && {P})") is True, 60, "workspace")
    shutil.rmtree(OUT, ignore_errors=True)
    os.makedirs(OUT)
    F.open_project(api, make_source(), 2)
    bin_read(api)
    was, ops = cut(api), undo_count(api)
    pics = F.pictures(api, "fa", TIMES)

    # --- export
    api.exec("timelineExportDialog.present('fcpxml'); return true;")
    api.wait_for("timelineExportDialog.visible"); settle()
    d = api.eval("[timelineExportDialog.format.ext, timelineExportDialog.chosen, timelineExportDialog.notes]")
    check("export window: what is left out is said before anything is written", d[0] == "fcpxml" and d[1] == ["tl1"]
          and any("grades" in n for n in d[2]) and os.listdir(OUT) == [], {"window": d})
    if os.environ.get("RE_SCREENSHOT"):
        C.snap("fcpxml_export.png")
    one = os.path.join(OUT, "one.fcpxml")
    ok = api.eval(f"timelineExportDialog.exportTo({J(one[:-7])})")
    root = ET.parse(one).getroot()
    assets = {a.get("name"): a for a in root.iter("asset")}
    check("a well-formed file: one project, the inner timeline as a compound clip, sources with their data",
          ok is True and root.get("version") == "1.9" and len(root.findall("library/event/project")) == 1 and len(root.findall("resources/media")) == 1
          and assets["pic_a"].get("hasAudio") == "1" and assets["pic"].get("hasAudio") is None and assets["pic"].get("duration") == "4s",
          {"assets": {k: dict(a.attrib) for k, a in assets.items()}})
    api.exec("timelineExportDialog.present('fcpxml'); timelineExportDialog.choose('tl2', true); return true;"); settle()
    both = os.path.join(OUT, "both.fcpxml")
    api.eval(f"timelineExportDialog.exportTo({J(both)})")
    check("two timelines in one file", [p.get("name") for p in ET.parse(both).getroot().iter("project")] == ["Main & more", "Short"], {})
    check("the export changes nothing in the project", cut(api) == was and undo_count(api) == ops, {})
    api.exec("root.saveProject(); return true;")

    # --- into another project
    dst, _a, _b = T.load_fixture(api, "fx_dst")
    bin_read(api)
    mine, bin0 = cut(api), api.eval(F.BIN)
    w = F.do_import(api, one)
    check("import window: one timeline to choose, no media missing", w["error"] == "" and w["rows"] == ["Main & more"] and w["missing"] == [], {"window": w})
    now = cut(api)
    new = [n for n in now if n not in mine]
    check("two new timelines beside the project's own, which are as before", len(new) == 2 and new[0] == "Main & more"
          and all(now[k] == mine[k] for k in mine), {"names": list(now)})
    check("the cut is the same: places, dissolve, links, tracks, volume", now[new[0]] == was["Main & more"], differ(was["Main & more"], now[new[0]]))
    check("the inner timeline too", now[new[1]] == was["Short"], differ(was["Short"], now[new[1]]))
    bin1 = api.eval(F.BIN)
    loose = [c["itemName"] for c in api.eval(f"{P}.clipsArray()") if not c["sourceItemId"] and not c["clipKind"]]
    check("sources that were there are not added again", bin1 == bin0 and not loose,
          {"loose": loose, "bin": [[x, y] for x, y in zip(bin0, bin1) if x != y][:2], "count": [len(bin0), len(bin1)]})
    got = F.pictures(api, "fb", TIMES)
    check("the same pictures, in the dissolve and in the inner timeline too", F.worst(got, pics) <= 1, {})
    if os.environ.get("RE_SCREENSHOT"):
        C.snap("fcpxml_timeline.png")
    undo_import(api, now, mine, bin0, bin1)

    # --- save and load
    api.exec("root.saveProject(); return true;")
    F.open_project(api, dst, 4)
    check("the same after saving and loading", cut(api) == now, {})
    gone = [step(api, "undo"), list(cut(api)) == list(mine)]
    check("the import can be undone then too, and redone", gone == [True, True] and step(api, "redo") is True and cut(api) == now, {"gone": gone})

    # --- newer FCPXML is a folder <name>.fcpxmld with Info.fcpxml in it: the folder or the file in it can be chosen
    folder = os.path.join(OUT, "bundle.fcpxmld")
    os.makedirs(folder)
    shutil.copy(one, os.path.join(folder, "Info.fcpxml"))
    seen = {}
    for path in (folder, os.path.join(folder, "Info.fcpxml")):
        api.exec(f"timelineImportDialog.load({J(path)}); return true;"); settle()
        seen[path] = api.eval("[timelineImportDialog.error, timelineImportDialog.fileName, timelineImportDialog.rows.length]")
    api.exec("timelineImportDialog.close(); return true;")
    check("a .fcpxmld folder opens like the file", list(seen.values()) == [["", "bundle", 1]] * 2, seen)

    # --- a source that is not there, and files that cannot be read
    text = open(one).read()
    lost = os.path.join(OUT, "lost.fcpxml")
    open(lost, "w").write(text.replace("/rot.mp4", "/gone%20rot.mp4"))
    api.exec(f"timelineImportDialog.load({J(lost)}); return true;"); settle()
    m = api.eval("timelineImportDialog.found.missing")
    check("a missing source is said before the import", [os.path.basename(x) for x in m] == ["gone rot.mp4"], {"missing": m})
    keep, kbin, said = cut(api), api.eval(F.BIN), {}
    for name, content in (("cut", text[:len(text) // 2]), ("old", '<xmeml version="5"/>'), ("foreign", "<html/>")):
        bad = os.path.join(OUT, name + ".fcpxml")
        open(bad, "w").write(content)
        said[name] = F.do_import(api, bad)["error"]
    if os.environ.get("RE_SCREENSHOT"):
        C.snap("fcpxml_bad.png")
    api.exec("timelineImportDialog.close(); return true;")
    check("each says what is wrong, and nothing changes", "damaged" in said["cut"] and "Final Cut Pro 7" in said["old"]
          and "not an FCPXML" in said["foreign"] and cut(api) == keep and api.eval(F.BIN) == kbin, said)
    print("PASS" if not R.fails else "FAIL: " + ", ".join(R.fails), flush=True)
    return 0 if not R.fails else 1


if __name__ == "__main__":
    sys.exit(main())
