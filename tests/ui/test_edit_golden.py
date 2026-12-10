#!/usr/bin/env python3
"""
Golden-state test for the timeline's edit operations (API only, no AT-SPI).

Records what every scripted edit does to the timeline model TODAY, through
the existing QML/JS edit functions (TimelinePanel.qml, called via the test
API's exec), and checks later builds reproduce it exactly. It is the
equivalence net for moving the edit logic behind a typed C++ front-end /
MCP tools (phase 1a) or into a C++ model (phase 1b): the new path must give
byte-for-byte the same golden files.

Per step it records:
  - the normalized timeline state: serializeTimelineState() = {tracks,
    clips} in model row order, minus waveformPath, with fixture paths
    replaced by $FIXTURE and generated ids (clip_<ms>_left, fx_<ms>_<rnd>,
    link_<ms>, title_<ms>_<rnd>) renamed in order of first appearance
  - undo/redo counts and the undo/redo stack labels
  - how many times updateTimelineEngine() called setClips (app log)
  - the edit function's return value (normalized)
and after every undoable edit: undo (state must equal the state before the
edit), then redo (state must equal the state after it), both recorded too.

The fixture (tests/ui/golden_fixture.py) is generated into a temp dir:
silent synthetic media, nothing from tests/sourceFiles or testProjects.

Usage (through run_ui_test.sh, which starts the app with the test API):
  GCS_TEST_NO_ATSPI=1 tests/ui/run_ui_test.sh test_edit_golden.py
  GCS_TEST_NO_ATSPI=1 tests/ui/run_ui_test.sh test_edit_golden.py --record
  ... test_edit_golden.py --case split_one_track --case delete_linked_ripple

  --record   (re)write tests/ui/golden/<case>.json instead of comparing
  --case X   only run case X (repeatable); default: all cases

Environment: GCS_API_SOCKET / GCS_TEST_API_SOCKET (run_ui_test.sh sets
them), GCS_APP_LOG (app log for counting setClips calls), GCS_GOLDEN_DIR
(default tests/ui/golden), GCS_GOLDEN_KEEP=1 keeps the fixture dir.
"""

import json
import os
import re
import shutil
import sys
import tempfile
import time

from gcs_api import GcsApi
import golden_fixture

HERE = os.path.dirname(os.path.abspath(__file__))
GOLDEN_DIR = os.environ.get("GCS_GOLDEN_DIR", os.path.join(HERE, "golden"))
APP_LOG = os.environ.get("GCS_APP_LOG", "/tmp/ui_test_app.log")
SETCLIPS_MARKER = "updateTimelineEngine: Calling timelineEngine.setClips"

P = "root.timelinePanelRef"
E = "editingWorkspaceLoader.item.timelineEngine"

# Generated ids: <kind>_<epoch ms>[_<suffix>]. clip_ ids keep their
# meaningful suffix (_left, _linked_right); fx_/title_ suffixes are random.
GEN_ID = re.compile(r"^(clip|fx|title|link)_(\d{12,})(?:_(.*))?$")


# ---------------------------------------------------------------- helpers

class Normalizer:
    """Per-case id renaming, stable across the steps of one case."""

    def __init__(self, fixture_dir):
        self.ids = {}
        self.counts = {}
        self.fixture_url = "file://" + fixture_dir
        self.fixture_dir = fixture_dir

    def _id(self, s):
        m = GEN_ID.match(s)
        if not m:
            return s
        if s not in self.ids:
            kind, _, suffix = m.groups()
            n = self.counts.get(kind, 0) + 1
            self.counts[kind] = n
            keep = suffix if (kind == "clip" and suffix) else ""
            self.ids[s] = f"{kind}#{n}" + (f"_{keep}" if keep else "")
        return self.ids[s]

    def value(self, v):
        if isinstance(v, str):
            v = v.replace(self.fixture_url, "$FIXTURE").replace(self.fixture_dir, "$FIXTURE")
            return self._id(v)
        if isinstance(v, list):
            return [self.value(x) for x in v]
        if isinstance(v, dict):
            return {k: self.value(x) for k, x in v.items()}
        return v

    def state(self, raw):
        st = json.loads(raw)
        clips = []
        for c in st["clips"]:
            c = {k: v for k, v in c.items() if k != "waveformPath"}
            if c.get("effects"):
                c["effects"] = json.loads(c["effects"])
            clips.append(self.value(c))
        return {"tracks": self.value(st["tracks"]), "clips": clips}


def setclips_count():
    try:
        with open(APP_LOG, "r", errors="replace") as f:
            return sum(1 for line in f if SETCLIPS_MARKER in line)
    except OSError:
        return -1


def wait_until(pred, timeout, what):
    deadline = time.time() + timeout
    while time.time() < deadline:
        if pred():
            return
        time.sleep(0.1)
    raise TimeoutError(f"timed out waiting for {what}")


class Runner:
    def __init__(self, api, fixture_path, fixture_dir):
        self.api = api
        self.fixture_path = fixture_path
        self.fixture_dir = fixture_dir

    def settle(self):
        """No restore in flight and no further setClips calls for 0.6 s."""
        time.sleep(0.3)
        wait_until(lambda: self.api.eval(f"!{P}.undoRestoreInProgress && {P}.undoDepth === 0") is True,
                   10, "undo restore / edit scope to finish")
        last, stable_since = setclips_count(), time.time()
        while time.time() - stable_since < 0.6:
            time.sleep(0.15)
            n = setclips_count()
            if n != last:
                last, stable_since = n, time.time()

    def load(self):
        self.api.exec(f"root.loadProject({json.dumps(self.fixture_path)}); return true;")
        wait_until(lambda: self.api.eval(
            f"!!(root.isProjectOpen && editingWorkspaceLoader.item && {P}"
            f" && !loadingDialog.visible && {P}.clipsModel.count === 9 && {P}.undoCount === 0)") is True,
            40, "fixture project to load")
        if self.api.eval("root.currentWorkspace") != "Editing":
            self.api.exec('root.currentWorkspace = "Editing"; return true;')
        # Deterministic defaults; the autosave timer must never write a
        # .autosave next to the fixture (the next load would then show the
        # recovery prompt).
        self.api.exec(f"""
            root.autosaveEnabled = false;
            var p = {P};
            p.rippleEditEnabled = true; p.rippleAllTracks = false; p.splitAllTracksMode = false;
            p.selectOnly(""); p.setActiveTrack("V1");
            {E}.seek(0);
            return true;""")
        self.settle()

    def snapshot(self, norm):
        info = self.api.exec(f"""
            var p = {P};
            return {{state: p.serializeTimelineState(), undoCount: p.undoCount, redoCount: p.redoCount,
                     undoLabels: p.undoStack.map(function(e) {{ return e.label }}),
                     redoLabels: p.redoStack.map(function(e) {{ return e.label }})}};""")
        return {
            "undoCount": info["undoCount"], "redoCount": info["redoCount"],
            "undoLabels": info["undoLabels"], "redoLabels": info["redoLabels"],
            "state": norm.state(info["state"]),
        }

    def do(self, js):
        before = setclips_count()
        result = self.api.exec(js)
        self.settle()
        return result, setclips_count() - before


# ---------------------------------------------------------------- JS snippets

def row(cid):
    return f"{P}.findClipRowById({json.dumps(cid)})"


def seek_js(ms):
    return f"{E}.seek({ms}); return {E}.position;"


def tidx(tid):
    return f"{P}.getTrackIndexFromId({json.dumps(tid)})"


def write_effects_js(cid, effects, label):
    # = EffectInspectorPanel.writeEffects()
    return (f"var p = {P}; p.beginUndoableEdit(); "
            f"p.setClipEffects({json.dumps(cid)}, {json.dumps(effects)}, true); "
            f"p.commitUndoableEdit({json.dumps(label)}); return true;")


ADD_TRACK_JS = """
    // = TimelineToolbar.qml's "Add Track" dialog: pick type + name, OK.
    var tb = %s.toolbar;
    function walk(o, pred, depth) {
        if (!o || depth > 10) return null;
        if (pred(o)) return o;
        var lists = [o.contentChildren, o.children, o.resources];
        for (var l = 0; l < lists.length; l++) {
            var arr = lists[l];
            if (!arr) continue;
            for (var i = 0; i < arr.length; i++) {
                var r = walk(arr[i], pred, depth + 1);
                if (r) return r;
            }
        }
        return null;
    }
    var dlg = walk(tb, function(o) { return o.title === "Add Track" && o.accept !== undefined; }, 0);
    if (!dlg) return "no dialog";
    var combo = walk(dlg.contentItem, function(o) { return o.currentText !== undefined && o.find !== undefined; }, 0);
    var field = walk(dlg.contentItem, function(o) { return o.placeholderText === "Track name"; }, 0);
    if (!combo || !field) return "no fields";
    combo.currentIndex = combo.find(%s);
    field.text = %s;
    dlg.accept();
    return true;
"""


def add_track_js(typ, name=""):
    return ADD_TRACK_JS % (P, json.dumps(typ), json.dumps(name))


def delete_track_js(tid):
    # = header click, "- Del", Yes (test_delete_linked_tracks_api.py's API path)
    dlg = P + ".toolbar.deleteTrackDialog"
    return f"""
        var p = {P};
        p.selectTrackRow({json.dumps(tid)});
        p.toolbar.openDeleteTrackDialog();
        var info = {{ids: {dlg}.trackIdsToDelete, linked: {dlg}.linkedTrackIds, title: {dlg}.title}};
        {dlg}.confirmDelete();
        return info;"""


# ---------------------------------------------------------------- cases
# Each case: a list of (label, setup_js or None, edit_js). setup is applied
# (and settled) without being recorded as an edit - for modes/playhead.

def mode_js(ripple=True, all_tracks=False, split_all=False, active="V1", select=""):
    return (f"var p = {P}; p.rippleEditEnabled = {str(ripple).lower()}; "
            f"p.rippleAllTracks = {str(all_tracks).lower()}; "
            f"p.splitAllTracksMode = {str(split_all).lower()}; "
            f"p.setActiveTrack({json.dumps(active)}); p.selectOnly({json.dumps(select)}); ")


CASES = {
    "delete_no_ripple": [
        ("delete v2b", mode_js(ripple=False), f"return {P}.deleteClipsById(['v2b']);"),
        ("delete v1a (linked a1a goes too)", None, f"return {P}.deleteClipsById(['v1a']);"),
    ],
    "delete_linked_ripple": [
        ("delete v1a, ripple", mode_js(ripple=True), f"return {P}.deleteClipsById(['v1a']);"),
        ("delete a1c, ripple (nothing follows)", None, f"return {P}.deleteClipsById(['a1c']);"),
        ("delete v2a+v1c batch, ripple", None, f"return {P}.deleteClipsById(['v2a', 'v1c']);"),
    ],
    "delete_ripple_all_tracks": [
        ("delete v2b, all-tracks ripple", mode_js(ripple=True, all_tracks=True),
         f"return {P}.deleteClipsById(['v2b']);"),
        ("delete v1a, all-tracks ripple (blocked: v2a starts inside)", None,
         f"return {P}.deleteClipsById(['v1a']);"),
    ],
    "transition_apply_resize_remove": [
        ("apply transition v1a|v1b", mode_js(), f"{P}.applyTransition({row('v1a')}); return true;"),
        ("transition duration 0.8", None, f"return {P}.setTransitionDurationById('v1a', 0.8);"),
        ("remove transition", None, f"{P}.removeTransition({row('v1a')}); return true;"),
    ],
    "delete_transition_neighbour": [
        ("apply transition v1a|v1b", mode_js(), f"{P}.applyTransition({row('v1a')}); return true;"),
        ("delete v1b (B side), ripple", None, f"return {P}.deleteClipsById(['v1b']);"),
    ],
    "split_one_track": [
        ("split V1 at 2.52 s", mode_js(active="V1") + seek_js(2520), f"{P}.splitAtPlayhead(); return true;"),
        ("split V2 at 5.0 s", mode_js(active="V2") + seek_js(5000), f"{P}.splitAtPlayhead(); return true;"),
        ("split A2 at 1.0 s (unlinked audio)", mode_js(active="A2") + seek_js(1000),
         f"{P}.splitAtPlayhead(); return true;"),
    ],
    "split_all_tracks": [
        ("split all at 3.0 s", mode_js(split_all=True) + seek_js(3000), f"{P}.splitAtPlayhead(); return true;"),
        ("split all at 11.04 s", mode_js(split_all=True) + seek_js(11040), f"{P}.splitAtPlayhead(); return true;"),
    ],
    "trim_to_playhead": [
        ("Q (trim start) V1 at 5.0 s, ripple", mode_js(active="V1") + seek_js(5000),
         f"{P}.trimToPlayhead(true); return true;"),
        ("W (trim end) V2 at 3.0 s, ripple", mode_js(active="V2") + seek_js(3000),
         f"{P}.trimToPlayhead(false); return true;"),
        ("Q all tracks at 11.0 s, no ripple", mode_js(ripple=False, split_all=True) + seek_js(11000),
         f"{P}.trimToPlayhead(true); return true;"),
    ],
    "tracks_add_delete": [
        ("add Video track", mode_js(), add_track_js("Video")),
        ("add Audio track named", None, add_track_js("Audio", "Music")),
        ("add AV track", None, add_track_js("AV", "Pair")),
        ("delete V1 (linked closure V1+A1)", None, delete_track_js("V1")),
        ("delete V2 (unlinked)", None, delete_track_js("V2")),
    ],
    "track_properties": [
        ("A1 volume 0.5", mode_js(), f"{P}.setTrackVolume({tidx('A1')}, 0.5, false); return true;"),
        ("A2 pan -0.25", None, f"{P}.setTrackPan({tidx('A2')}, -0.25, false); return true;"),
        ("A2 mute", None, f"{P}.setTrackMuted({tidx('A2')}, true); return true;"),
        ("A1 solo", None, f"{P}.setTrackSolo({tidx('A1')}, true); return true;"),
        ("V2 hide", None, f"{P}.setTrackHidden({tidx('V2')}, true); return true;"),
    ],
    "effects": [
        ("v2a brightness 0.8", mode_js(), write_effects_js("v2a", [
            {"id": "fx_br_1", "type": "brightness", "name": "Brightness (frei0r)",
             "enabled": True, "params": {"brightness": 0.8}}], "Adjust Brightness")),
        ("add Contrast preset to v1b+v2b", None,
         f"{P}.applyPresetToClips({{type: 'contrast', name: 'Contrast (frei0r)', mediaType: 'video', "
         f"params: {{contrast: 0.7}}}}, ['v1b', 'v2b', 'a1b']); return true;"),
        ("v2a toggle effect off", None, write_effects_js("v2a", [
            {"id": "fx_br_1", "type": "brightness", "name": "Brightness (frei0r)",
             "enabled": False, "params": {"brightness": 0.8}}], "Toggle effect")),
        ("v2a remove effect", None, write_effects_js("v2a", [], "Remove Brightness (frei0r)")),
    ],
    "link_unlink_title": [
        ("unlink v1a", mode_js(), f"{P}.unlinkClips('v1a'); return true;"),
        ("link v1c + a1c", None, f"{P}.linkClips('v1c', 'a1c'); return true;"),
        ("add title on V2 at 10.0 s", None, f"return {P}.addTitleClip('V2', 10.0, 'Golden');"),
    ],
}


def run_case(runner, name, steps):
    api = runner.api
    norm = Normalizer(runner.fixture_dir)
    runner.load()
    out = {"case": name, "initial": runner.snapshot(norm), "steps": []}
    for label, setup, edit in steps:
        if setup:
            api.exec(setup if "return" in setup else setup + "return true;")
            runner.settle()
        pre = runner.snapshot(norm)
        result, n_set = runner.do(edit)
        post = runner.snapshot(norm)
        step = {"label": label, "result": norm.value(result), "setClips": n_set, "after": post}
        if post["undoCount"] > pre["undoCount"] or (
                post["undoCount"] == pre["undoCount"] == 50 and post["state"] != pre["state"]):
            _, n_undo = runner.do(f"{P}.undo(); return true;")
            undone = runner.snapshot(norm)
            assert undone["state"] == pre["state"], f"{name}/{label}: undo did not restore the pre-edit state"
            _, n_redo = runner.do(f"{P}.redo(); return true;")
            redone = runner.snapshot(norm)
            assert redone["state"] == post["state"], f"{name}/{label}: redo did not restore the post-edit state"
            step.update({"undo": {"setClips": n_undo, "after": undone},
                         "redo": {"setClips": n_redo, "after": redone}})
        else:
            step["undoable"] = False
        out["steps"].append(step)
        print(f"  {label}: result={step['result']!r} setClips={n_set} "
              f"undo={post['undoCount']} clips={len(post['state']['clips'])}")
    return out


def first_difference(a, b, path="$"):
    if type(a) is not type(b):
        return f"{path}: {a!r} != {b!r}"
    if isinstance(a, dict):
        for k in list(a.keys()) + [k for k in b if k not in a]:
            if k not in a or k not in b:
                return f"{path}.{k}: only in {'golden' if k in a else 'actual'}"
            d = first_difference(a[k], b[k], f"{path}.{k}")
            if d:
                return d
        if list(a.keys()) != list(b.keys()):
            return f"{path}: key order {list(a.keys())} != {list(b.keys())}"
        return None
    if isinstance(a, list):
        for i, (x, y) in enumerate(zip(a, b)):
            d = first_difference(x, y, f"{path}[{i}]")
            if d:
                return d
        if len(a) != len(b):
            return f"{path}: length {len(a)} != {len(b)}"
        return None
    return None if a == b else f"{path}: golden {a!r} != actual {b!r}"


def dump(obj):
    return json.dumps(obj, indent=1, ensure_ascii=False) + "\n"


def main(argv):
    record = "--record" in argv
    only = [argv[i + 1] for i, a in enumerate(argv) if a == "--case" and i + 1 < len(argv)]
    unknown = [c for c in only if c not in CASES]
    if unknown:
        print(f"unknown case(s): {unknown}; known: {sorted(CASES)}")
        return 2

    fixture_dir = tempfile.mkdtemp(prefix="gcs-golden-")
    try:
        fixture_path = golden_fixture.make(fixture_dir)
        api = GcsApi(timeout=60)
        print(f"API {api.call('ping')} (socket {api.socket_path}); fixture {fixture_dir}; "
              f"mode {'RECORD' if record else 'verify'}")
        assert setclips_count() >= 0, f"app log {APP_LOG} not readable (set GCS_APP_LOG)"
        runner = Runner(api, fixture_path, fixture_dir)
        os.makedirs(GOLDEN_DIR, exist_ok=True)
        failed = []
        for name, steps in CASES.items():
            if only and name not in only:
                continue
            print(f"\n=== {name} ===")
            got = run_case(runner, name, steps)
            path = os.path.join(GOLDEN_DIR, name + ".json")
            if record:
                with open(path, "w") as f:
                    f.write(dump(got))
                print(f"  recorded {path}")
                continue
            if not os.path.exists(path):
                failed.append(name)
                print(f"  FAIL: no golden file {path} (run with --record)")
                continue
            with open(path) as f:
                golden_text = f.read()
            if dump(got) == golden_text:
                print("  matches golden")
            else:
                failed.append(name)
                print("  FAIL: differs from golden: " + str(first_difference(json.loads(golden_text), got)))
                actual = path + ".actual"
                with open(actual, "w") as f:
                    f.write(dump(got))
                print(f"  actual written to {actual}")
        api.close()
    finally:
        if os.environ.get("GCS_GOLDEN_KEEP") == "1":
            print(f"fixture kept: {fixture_dir}")
        else:
            shutil.rmtree(fixture_dir, ignore_errors=True)
    if failed:
        print(f"\n=== FAILED: {failed} ===")
        return 1
    print("\n=== ALL CHECKS PASSED ===" if not record else "\n=== GOLDENS RECORDED ===")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
