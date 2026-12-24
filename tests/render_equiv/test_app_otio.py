#!/usr/bin/env python3
"""File > Export / Import Timeline (OTIO) in the app: a cut goes out and comes
back the same (records and pictures), several timelines, missing media, a
file of another program, a broken file.

Run through tests/render_equiv/run_app.sh (RE_TEST_SCRIPT).
"""
import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import test_app_render as R  # noqa: E402
import test_app_timelines as T  # noqa: E402
import test_app_clip_monitor as C  # noqa: E402
from test_app_colour_tab import canvas_frame  # noqa: E402
from clip_common import seek, undo_count  # noqa: E402
from gcs_api import GcsApi, settle  # noqa: E402

check, wait_until, P, E = R.check, R.wait_until, R.P, R.E
J = json.dumps
OUT = os.path.join(R.WORK, "otio")
KEYS = ("trackId", "itemName", "startTime", "durationSeconds", "sourceOffset", "hasVideo", "hasAudio", "hasTransition",
        "transitionDuration", "transitionType", "transitionCutOffset", "effects", "isLinked", "clipKind")


def rec(api):
    out = []
    for c in api.eval(f"{P}.clipsArray()"):
        r = {k: (round(c[k], 4) if isinstance(c[k], float) else c[k]) for k in KEYS}
        r["file"] = os.path.basename(c["itemPath"])
        out.append(r)
    return sorted(out, key=lambda r: (r["trackId"], r["startTime"]))


def ready(api, tid, n):
    wait_until(lambda: api.eval(f"root.timelineStoreRef.activeId === {J(tid)} && !loadingDialog.visible"
                                f" && {P}.clipsModel.count === {n}") is True, 60, "timeline " + tid)
    settle()


def shot(api, s, name):
    seek(api, s)
    return canvas_frame(api, "otio_" + name + ".rgba").astype(int)


def main():
    api = GcsApi(timeout=90)
    wait_until(lambda: api.eval(f"!!(editingWorkspaceLoader.item && {P})") is True, 60, "workspace")
    os.makedirs(OUT, exist_ok=True)
    for f in os.listdir(OUT):
        os.remove(os.path.join(OUT, f))
    T.load_fixture(api, "otioproj")
    before, n0 = rec(api), len(api.eval(f"{P}.clipsArray()"))
    ops = undo_count(api)

    # --- export through the window
    api.exec("timelineExportDialog.present('otio'); return true;")
    api.wait_for("timelineExportDialog.visible"); settle()
    d = api.eval("[timelineExportDialog.chosen, timelineExportDialog.rows.length, timelineExportDialog.notes]")
    check("export window: both timelines listed, the open one chosen, what others will not show is said",
          d[0] == ["tl1"] and d[1] == 2 and any("grades" in n for n in d[2]), {"window": d})
    if os.environ.get("RE_SCREENSHOT"):
        C.snap("otio_export.png")
    one = os.path.join(OUT, "one.otio")
    ok = api.eval(f"timelineExportDialog.exportTo({J(one[:-5])})")
    check("one timeline is written (the ending is added) and the window closes", ok is True and os.path.exists(one)
          and api.eval("timelineExportDialog.visible") is False, {})
    api.exec("timelineExportDialog.present('otio'); timelineExportDialog.choose('tl2', true); return true;"); settle()
    both = os.path.join(OUT, "both.otio")
    api.eval(f"timelineExportDialog.exportTo({J(both)})")
    api.exec("timelineExportDialog.present('otio'); timelineExportDialog.choose('tl2', true); timelineExportDialog.oneEach = true; return true;"); settle()
    api.eval(f"timelineExportDialog.exportTo({J(OUT)})")
    files = sorted(os.listdir(OUT))
    check("both in one file, and a file for each", files == ["Short.otio", "Timeline 1.otio", "both.otio", "one.otio"]
          and json.load(open(both))["OTIO_SCHEMA"] == "SerializableCollection.1", {"files": files})
    api.exec("timelineExportDialog.present('otio'); return true;"); settle()
    r = api.eval("timelineExportDialog.exportTo('/nonexistent/x.otio')")
    check("a place that cannot be written: said in the window, nothing closes",
          r is False and api.eval("timelineExportDialog.visible && timelineExportDialog.error !== ''") is True, {})
    api.exec("timelineExportDialog.close(); return true;")
    check("the export changes nothing in the project", rec(api) == before and undo_count(api) == ops, {})

    # --- and back
    bin0 = api.eval("Backend.projectBinModel.toJson()")
    shots = {s: shot(api, s, f"a{i}") for i, s in enumerate((1.0, 3.5, 5.0, 8.0))}
    api.exec(f"timelineImportDialog.load({J(both)}); return true;"); settle()
    w = api.eval("[timelineImportDialog.rows.map(function(r){return r.name}), timelineImportDialog.chosen.length, timelineImportDialog.found.missing.length]")
    check("import window: two timelines, both chosen, no media missing", w == [["Timeline 1", "Short"], 2, 0], {"window": w})
    if os.environ.get("RE_SCREENSHOT"):
        C.snap("otio_import.png")
    api.exec("""(function(){function G(o){if(!o)return null;if(o.objectName==='importButton')return o;var c=o.children||[];
        for(var i=0;i<c.length;i++){var r=G(c[i]);if(r)return r}return null} G(timelineImportDialog.contentItem).clicked()})(); return true;""")
    ready(api, "tl3", n0)
    names = api.eval("root.timelineStoreRef.listItems().map(function(t){return t.name})")
    check("two new timelines with free names, the first one is open, the old ones are kept",
          names == ["Timeline 1", "Short", "Timeline 1 2", "Short 2"] and api.eval("timelineImportDialog.visible") is False, {"names": names})
    after = rec(api)
    check("the cut came back the same: places, transition, link, grade", after == before,
          {"differ": [{k: [x[k], y[k]] for k in x if x[k] != y[k]} for x, y in zip(before, after)], "count": [len(before), len(after)]})
    check("media already in the bin is not added again", api.eval("Backend.projectBinModel.toJson()") == bin0
          and all(c["sourceItemId"] for c in api.eval(f"{P}.clipsArray()")), {})
    worst = max(int(abs(shot(api, s, f"b{i}") - shots[s]).max()) for i, s in enumerate(shots))
    check("the same pictures (dissolve and grade too)", worst <= 1, {"max": worst})

    # --- a file of another program: no metadata of ours, one file missing
    o = json.load(open(one))

    def strip(x):
        if isinstance(x, dict):
            if "metadata" in x:
                x["metadata"] = {}
            if "target_url" in x and "bars" in x["target_url"]:
                x["target_url"] = "gone.mp4"
            for v in x.values():
                strip(v)
        elif isinstance(x, list):
            for v in x:
                strip(v)
    strip(o)
    foreign = os.path.join(OUT, "foreign.otio")
    json.dump(o, open(foreign, "w"))
    api.exec(f"timelineImportDialog.load({J(foreign)}); return true;"); settle()
    m = api.eval("timelineImportDialog.found.missing")
    api.exec("timelineImportDialog.accepted(JSON.parse(timelineImportDialog.found.timelines), timelineImportDialog.fileName); return true;")
    ready(api, "tl5", n0)
    got = rec(api)
    strip_keys = lambda rs: [{k: r[k] for k in ("trackId", "startTime", "durationSeconds", "sourceOffset", "hasTransition", "isLinked")} for r in rs]
    check("without our data: the same cut, the picture linked to its sound, the missing file named",
          m == [os.path.join(OUT, "gone.mp4")] and strip_keys(got) == strip_keys(before), {"missing": m, "got": strip_keys(got)})
    wait_until(lambda: api.eval("Backend.mediaAvailability.missingCount") == 1, 20, "missing media noticed")
    check("the missing file is in Missing Media", True, {})

    # --- a timeline inside a timeline: written with the one that uses it, one timeline again after the import
    S = "root.timelineStoreRef"
    api.exec(f"{S}.switchTo('tl2', null); return true;")
    wait_until(lambda: api.eval(f"{S}.activeId === 'tl2' && !loadingDialog.visible") is True, 60, "tl2 open")
    settle()
    api.exec(f"var o = {S}.nestedPlacement('tl1').clip; o.videoTrackId = 'V1'; o.audioTrackId = 'A1';"
             f" o.startTime = {P}.clipsArray().reduce(function(m, c) {{ return Math.max(m, c.startTime + c.durationSeconds) }}, 0);"
             f" {P}.placeBinClip(o); return true;")
    settle()
    at = next(c for c in api.eval(f"{P}.clipsArray()") if c["clipKind"] == "timeline")["startTime"]
    outer, n = rec(api), len(api.eval(f"{P}.clipsArray()"))
    pics = {s: shot(api, at + s, f"n{i}") for i, s in enumerate((1.0, 3.5))}
    count = len(api.eval(f"{S}.order"))
    nested = os.path.join(OUT, "nested.otio")
    api.exec("timelineExportDialog.present('otio'); return true;"); settle()
    check("a timeline with another one in it is written", api.eval(f"timelineExportDialog.exportTo({J(nested)})") is True, {})
    api.exec(f"timelineImportDialog.load({J(nested)}); return true;"); settle()
    check("import window: only the timeline itself is to choose", api.eval("timelineImportDialog.rows.length") == 1, {})
    api.exec("timelineImportDialog.accepted(timelineImportDialog.withInner(JSON.parse(timelineImportDialog.found.timelines), timelineImportDialog.chosen),"
             " timelineImportDialog.fileName); return true;")
    wait_until(lambda: api.eval(f"{S}.order.length === {count + 2} && {S}.activeId === {S}.order[{count}] && !loadingDialog.visible"
                                f" && {P}.clipsModel.count === {n}") is True, 60, "nested import")
    settle()
    refs = api.eval(f"{P}.clipsArray().filter(function(c) {{ return c.clipKind === 'timeline' }}).map(function(c) {{ return c.timelineRef }})")
    check("it came back with the inner one as a new timeline of its own", rec(api) == outer and set(refs) == {api.eval(f"{S}.order[{count + 1}]")},
          {"refs": refs, "got": rec(api), "was": outer})
    worst = max(int(abs(shot(api, at + s, f"m{i}") - pics[s]).max()) for i, s in enumerate(pics))
    check("the same pictures inside it", worst <= 1, {"max": worst})

    bad = os.path.join(OUT, "bad.otio")
    open(bad, "w").write("{ no")
    api.exec(f"timelineImportDialog.load({J(bad)}); return true;"); settle()
    check("a broken file: said in the window, nothing to import",
          api.eval("timelineImportDialog.error !== '' && timelineImportDialog.rows.length === 0") is True, {})
    api.exec("timelineImportDialog.close(); return true;")
    print("PASS" if not R.fails else "FAIL: " + ", ".join(R.fails), flush=True)
    return 0 if not R.fails else 1


if __name__ == "__main__":
    sys.exit(main())
