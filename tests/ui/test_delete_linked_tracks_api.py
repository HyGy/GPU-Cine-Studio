"""
Track deletion with linked A/V pairs, API-assisted.

Deleting a track must also delete every track its clips are linked to
(transitively, e.g. a V1-A1-V2 chain), so a track deletion never splits a
linked A/V pair. The toolbar's "- Del" button shows a WARNING naming every
linked track in that case, and the plain "Delete track ... ?" confirmation
for unlinked tracks. Each delete is one undo step and one engine rebuild.

  1. Via API: create a 1920x1080@25 project with V1/V2/A1/A2, add one source
     file to the bin, inject clips: vA(V1)<->aA(A1), vB(V1)<->aB(A1) linked,
     vC(V2) unlinked. Record the baseline {tracks, clips}.
  2. Delete V1 -> linked warning names A1; V1 and A1 go, V2/A2/vC stay,
     exactly one undo entry, exactly one setClips call.
  3. Undo -> tracks and clips (link fields included) equal the baseline.
  4. Delete A1 -> symmetric (V1 goes too); undo.
  5. Delete V2 (unlinked) -> plain confirmation text, only V2 goes; undo.
     Third delete in a row, so it also proves "- Del" still follows the
     header selection after a delete.
  6. Cancel -> nothing changes, no undo entry.
  7. Delete V1, save, reload -> same tracks/clips (ignoring waveformPath),
     no V1/A1 in the saved file.
  8. Chain V1-A1-V2: deleting V1 deletes V2, V1, A1; undo restores.

The "- Del" click and the dialog's Yes/No buttons go through AT-SPI. If the
dialog's buttons cannot be found within 5 s (it is a separate top-level
Window), the test falls back to the API and prints which path was used.

Environment knobs (all optional):
  GCS_TEST_NO_ATSPI=1  skip AT-SPI entirely (API fallback for every UI
                       gesture; responsiveness checked via API ping) - for
                       running while another gpu-cine-studio instance is up.
  GCS_API_SOCKET=path  test-API socket to connect to (default: newest).
  GCS_APP_LOG=path     app log to count setClips calls in
                       (default /tmp/ui_test_app.log, run_ui_test.sh's).

Run via tests/ui/run_ui_test.sh test_delete_linked_tracks_api.py (needs
GCS_TEST_API=1, which run_ui_test.sh exports).
"""

import json
import os
import shutil
import subprocess
import sys
import time

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
import common_project  # noqa: E402

from gcs_api import GcsApi, GcsApiError

NO_ATSPI = os.environ.get("GCS_TEST_NO_ATSPI") == "1"
if not NO_ATSPI:
    from atspi_helpers import assert_responsive, click, find_all, find_one, wait_until
else:
    def wait_until(predicate, timeout=10, interval=0.3, description="condition"):
        deadline = time.time() + timeout
        last_error = None
        while time.time() < deadline:
            try:
                if predicate():
                    return
            except Exception as e:
                last_error = e
            time.sleep(interval)
        extra = f" (last error: {last_error})" if last_error else ""
        raise TimeoutError(f"Timed out waiting for: {description}{extra}")

REPO_ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
SOURCE_DIR = os.path.join(REPO_ROOT, "tests", "sourceFiles")
PROJECT_DIR = os.path.join(REPO_ROOT, "tests", "testProjects")
PROJECT_NAME = "apiTestDeleteLinkedTracks"
SOURCE_FILE = "test1_full_hd_h264.mp4"
APP_LOG = os.environ.get("GCS_APP_LOG", "/tmp/ui_test_app.log")
SETCLIPS_MARKER = "updateTimelineEngine: Calling timelineEngine.setClips"

P = "root.timelinePanelRef"
DLG = P + ".toolbar.deleteTrackDialog"

# Which path pressed the dialog buttons / "- Del" ("atspi" or "api").
PATHS_USED = {"del_button": set(), "dialog_buttons": set()}
SETCLIPS_PER_DELETE = []


def step(msg):
    print(f"\n=== {msg} ===")


def responsive(api, label="", timeout=5):
    if not NO_ATSPI:
        assert_responsive(timeout=timeout, label=label)
    # The API is served on the GUI thread too - a ping answering proves
    # the event loop is alive (and works without AT-SPI).
    t0 = time.time()
    api.call("ping")
    dt = time.time() - t0
    assert dt < timeout, f"API ping took {dt:.1f}s ({label})"
    if NO_ATSPI:
        print(f"  [responsive/api] OK{(' - ' + label) if label else ''}")


def setclips_count():
    try:
        with open(APP_LOG, "r", errors="replace") as f:
            return sum(1 for line in f if SETCLIPS_MARKER in line)
    except OSError:
        return None


def state(api):
    return {
        "tracks": api.eval(P + ".tracksArray()"),
        "clips": sorted(api.eval(P + ".clipsArray()"), key=lambda c: c["clipId"]),
    }


def track_ids(api):
    return [t["trackId"] for t in api.eval(P + ".tracksArray()")]


def undo_count(api):
    return api.eval(P + ".undoCount")


def strip_waveform(clips):
    return [{k: v for k, v in c.items() if k != "waveformPath"} for c in clips]


def assert_state_equals(api, expected, label, ignore_waveform=False):
    got = state(api)
    exp_clips, got_clips = expected["clips"], got["clips"]
    if ignore_waveform:
        exp_clips, got_clips = strip_waveform(exp_clips), strip_waveform(got_clips)
    assert got["tracks"] == expected["tracks"], (
        f"{label}: tracks differ\n  expected {expected['tracks']}\n  got      {got['tracks']}"
    )
    if got_clips != exp_clips:
        for e, g in zip(exp_clips, got_clips):
            if e != g:
                diff = {k: (e.get(k), g.get(k)) for k in set(e) | set(g) if e.get(k) != g.get(k)}
                print(f"  first differing clip {e.get('clipId')}: {diff}")
                break
        raise AssertionError(f"{label}: clips differ ({len(exp_clips)} expected, {len(got_clips)} got)")
    print(f"  {label}: state equals expected ({len(got['tracks'])} tracks, {len(got['clips'])} clips)")


def assert_no_dangling_links(api):
    clips = api.eval(P + ".clipsArray()")
    ids = {c["clipId"] for c in clips}
    for c in clips:
        if c["linkedClipId"]:
            assert c["linkedClipId"] in ids, f"dangling linkedClipId on {c['clipId']}: {c['linkedClipId']}"
        if c["isLinked"]:
            assert c["linkedClipId"], f"{c['clipId']} isLinked with empty linkedClipId"


def dialog_visible(api):
    return api.eval(DLG + ".visible") is True


def dialog_info(api):
    return json.loads(api.eval(
        "JSON.stringify({ids: %s.trackIdsToDelete, linked: %s.linkedTrackIds, "
        "text: %s.messageText, title: %s.title})" % (DLG, DLG, DLG, DLG)
    ))


def _find_button_atspi(name, timeout=5.0):
    deadline = time.time() + timeout
    while time.time() < deadline:
        try:
            found = find_all(name=name, timeout=2)
            if found:
                return found[0]
        except Exception:
            pass
        time.sleep(0.3)
    return None


def request_delete(api, track_id):
    """Select the track's row, press "- Del", wait for the dialog."""
    api.exec(f"{P}.selectTrackRow({json.dumps(track_id)}); return true;")
    wait_until(
        lambda: api.eval(P + ".toolbar.currentTrackIndex") == api.eval(
            f"{P}.getTrackIndexFromId({json.dumps(track_id)})"),
        timeout=5, description=f"toolbar to follow selection of {track_id}",
    )
    used = "api"
    if not NO_ATSPI:
        # The very first synthetic click into a freshly started session is
        # occasionally swallowed (seen once in the first of three runs:
        # button enabled, click logged, no onClicked). Opening the dialog
        # twice is harmless (same deletion set), so retry the real click
        # once before falling back to the API.
        for attempt in range(2):
            btn = _find_button_atspi("- Del")
            if btn is None:
                break
            click(btn)
            try:
                wait_until(lambda: dialog_visible(api), timeout=3,
                           description="delete-track dialog to open")
                used = "atspi"
                break
            except TimeoutError:
                print(f"  '- Del' click attempt {attempt + 1} did not open the dialog")
    if used == "api":
        if not NO_ATSPI:
            print("  AT-SPI '- Del' path failed - using the API fallback")
        api.exec(P + ".toolbar.openDeleteTrackDialog(); return true;")
    PATHS_USED["del_button"].add(used)
    wait_until(lambda: dialog_visible(api), timeout=5, description="delete-track dialog to open")
    info = dialog_info(api)
    print(f"  dialog ({used}): title={info['title']!r} ids={info['ids']} linked={info['linked']}")
    print("  text: " + info["text"].replace("\n", "\n        "))
    return info


def press_dialog_button(api, confirm):
    name = "Confirm track deletion" if confirm else "Cancel track deletion"
    used = "api"
    if not NO_ATSPI:
        btn = _find_button_atspi(name, timeout=5.0)
        if btn is not None:
            click(btn)
            used = "atspi"
        else:
            print(f"  AT-SPI could not find '{name}' within 5 s - using the API fallback")
    if used == "api":
        if confirm:
            api.exec(DLG + ".confirmDelete(); return true;")
        else:
            api.exec(DLG + ".visible = false; return true;")
    PATHS_USED["dialog_buttons"].add(used)
    print(f"  pressed '{name}' via {used}")
    wait_until(lambda: not dialog_visible(api), timeout=5, description="delete-track dialog to close")


def confirm_delete_counted(api, label):
    """Confirm, then check exactly one undo entry and one setClips call."""
    undo_before = undo_count(api)
    sc_before = setclips_count()
    press_dialog_button(api, confirm=True)
    time.sleep(1.0)   # let the deferred engine push / log flush
    sc_after = setclips_count()
    n = None if sc_before is None or sc_after is None else sc_after - sc_before
    SETCLIPS_PER_DELETE.append((label, n))
    print(f"  setClips calls for this delete: {n}")
    if n is not None:
        assert n == 1, f"{label}: expected exactly 1 setClips call, got {n}"
    assert undo_count(api) == undo_before + 1, (
        f"{label}: expected exactly one new undo entry ({undo_before} -> {undo_count(api)})"
    )


def undo(api):
    api.exec(P + ".undo(); return true;")
    time.sleep(0.5)


def run():
    step("Connecting to the test API")
    sock = os.environ.get("GCS_API_SOCKET") or None
    try:
        api = GcsApi(socket_path=sock)
    except GcsApiError as e:
        print(f"  !!! {e}")
        print("  Launch the app with GCS_TEST_API=1 exported before running this test.")
        raise
    print(f"  {api.call('ping')}  (socket {api.socket_path})")
    print(f"  AT-SPI: {'disabled (GCS_TEST_NO_ATSPI=1)' if NO_ATSPI else 'enabled'}; app log: {APP_LOG}")
    responsive(api, "startup", timeout=10)

    project_folder = os.path.join(PROJECT_DIR, PROJECT_NAME)
    if os.path.exists(project_folder):
        shutil.rmtree(project_folder)
    os.makedirs(PROJECT_DIR, exist_ok=True)
    project_file = os.path.join(project_folder, PROJECT_NAME + ".gpucs")

    step("Creating the project via API (1920x1080 @ 25, 2 video + 2 audio tracks)")
    create_src = f"""
        if (Backend.projectFolderWouldConflict({json.dumps(PROJECT_DIR)}, {json.dumps(PROJECT_NAME)})) {{
            return {{ok: false, error: "project folder conflict"}};
        }}
        var newDir = Backend.createProjectFolder({json.dumps(PROJECT_DIR)}, {json.dumps(PROJECT_NAME)});
        if (newDir === "") return {{ok: false, error: "createProjectFolder failed"}};

        Backend.setSetting("project/fileName", {json.dumps(PROJECT_NAME + ".gpucs")});
        Backend.setSetting("project/location", newDir);
        Backend.setSetting("project/name", {json.dumps(PROJECT_NAME)});
        Backend.setSetting("project/description", "");
        Backend.setSetting("project/width", 1920);
        Backend.setSetting("project/height", 1080);
        Backend.setSetting("project/fps", 25);
        Backend.setSetting("project/decoder", "nvdec_h264");
        Backend.setSetting("project/videoTracks", 2);
        Backend.setSetting("project/audioTracks", 2);
        Backend.setSetting("project/videoThumbnails", true);
        Backend.setSetting("project/audioThumbnails", true);

        newProjectWindow.isNewProject = true;
        newProjectWindow.accepted();
        return {{ok: true, dir: newDir}};
    """
    result = api.exec(create_src)
    assert result.get("ok"), f"project creation failed: {result}"
    print(f"  project folder: {result['dir']}")
    wait_until(lambda: api.eval("root.isProjectOpen") is True, timeout=10,
               description="root.isProjectOpen to become true")

    step("Adding the source file to the project bin via API")
    src_path = os.path.join(SOURCE_DIR, SOURCE_FILE)
    api.exec(f"Backend.projectBinModel.addFile({json.dumps('file://' + src_path)}); return true;")
    responsive(api, "after adding the file to the project bin", timeout=20)

    step("Switching to the Editing workspace via API")
    api.exec('root.currentWorkspace = "Editing"; return true;')
    wait_until(
        lambda: api.eval("!!(editingWorkspaceLoader && editingWorkspaceLoader.item && root.timelinePanelRef)") is True,
        timeout=15, description="Editing workspace / timelinePanelRef to be ready",
    )
    responsive(api, "after switching to Editing")

    step("Injecting clips: vA/vB on V1 linked to aA/aB on A1, vC on V2 unlinked")
    inject_src = """
        var p = root.timelinePanelRef;
        var path = %s;
        var sid = Backend.projectBinModel.itemIdForPath(path) || "";
        function add(id, track, start, dur, v, a, linked, group) {
            p.clipsModel.append({
                clipId: id, trackId: track,
                itemName: %s, itemPath: path,
                startTime: start, durationSeconds: dur,
                sourceOffset: 0,
                hasVideo: v, hasAudio: a,
                hasTransition: false, transitionDuration: 0, transitionType: "",
                transitionCutOffset: 0, transitionOriginalBId: "",
                transitionOriginalStartB: 0, transitionAudioTrimA: 0,
                linkGroupId: group, linkedClipId: linked, isLinked: linked !== "",
                sourceItemId: sid, waveformPath: "",
                effects: "", clipKind: "", titleParams: ""
            });
        }
        p.beginUndoableEdit();
        add("vA", "V1", 0, 5, true, false, "aA", "link_t1");
        add("aA", "A1", 0, 5, false, true, "vA", "link_t1");
        add("vB", "V1", 6, 5, true, false, "aB", "link_t2");
        add("aB", "A1", 6, 5, false, true, "vB", "link_t2");
        add("vC", "V2", 0, 5, true, false, "", "");
        p.updateTimelineEngine();
        p.checkAllClipNeighbors();
        p.commitUndoableEdit("test setup");
        return {count: p.clipsModel.count, sid: sid};
    """ % (json.dumps(src_path), json.dumps(SOURCE_FILE))
    print(f"  {api.exec(inject_src)}")
    time.sleep(1.0)
    responsive(api, "after injecting clips")

    # ---------------------------------------------------------------- 1
    step("1. Baseline")
    baseline = state(api)
    tids = [t["trackId"] for t in baseline["tracks"]]
    print(f"  tracks: {tids}; clips: {[c['clipId'] + '@' + c['trackId'] for c in baseline['clips']]}")
    for t in ("V1", "V2", "A1", "A2"):
        assert t in tids, f"baseline track {t} missing ({tids})"
    assert len(baseline["clips"]) == 5, f"expected 5 clips, got {len(baseline['clips'])}"
    vc_baseline = next(c for c in baseline["clips"] if c["clipId"] == "vC")
    baseline_undo = undo_count(api)

    # ---------------------------------------------------------------- 2
    step("2. Delete V1 -> linked A1 goes too")
    info = request_delete(api, "V1")
    assert info["linked"] == ["A1"], f"linkedTrackIds: {info['linked']}"
    for s in ("V1", "A1", "linked"):
        assert s in info["text"], f"messageText lacks {s!r}: {info['text']!r}"
    assert info["title"] == "Delete linked tracks", info["title"]
    # The dialog is its own top-level Window, so the API's screenshot
    # (main window only) would not show it - grab the whole X display
    # (run_ui_test.sh's DISPLAY, the virtual one by default) instead.
    time.sleep(0.5)
    shot = os.path.join(os.environ.get("GCS_SCREENSHOT_DIR", "/tmp"), "delete_linked_tracks_dialog.png")
    rc = subprocess.call(["import", "-window", "root", shot],
                         stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    print(f"  screenshot of the display: {shot}" if rc == 0 else f"  (screenshot failed, rc={rc})")
    confirm_delete_counted(api, "delete V1")
    after = state(api)
    assert [t["trackId"] for t in after["tracks"]] == ["V2", "A2"], f"tracks after: {after['tracks']}"
    assert not [c for c in after["clips"] if c["trackId"] in ("V1", "A1")], "clips left on V1/A1"
    assert after["clips"] == [vc_baseline], f"vC changed: {after['clips']}"
    assert_no_dangling_links(api)
    responsive(api, "after deleting V1+A1")

    # ---------------------------------------------------------------- 3
    step("3. Undo restores tracks, clips and links exactly")
    undo(api)
    assert_state_equals(api, baseline, "after undo of V1 delete")
    assert undo_count(api) == baseline_undo

    # ---------------------------------------------------------------- 4
    step("4. Delete A1 -> linked V1 goes too")
    info = request_delete(api, "A1")
    assert info["linked"] == ["V1"], f"linkedTrackIds: {info['linked']}"
    confirm_delete_counted(api, "delete A1")
    after = state(api)
    assert [t["trackId"] for t in after["tracks"]] == ["V2", "A2"], f"tracks after: {after['tracks']}"
    assert after["clips"] == [vc_baseline], f"V2/vC not untouched: {after['clips']}"
    undo(api)
    assert_state_equals(api, baseline, "after undo of A1 delete")

    # ---------------------------------------------------------------- 5
    step("5. Delete V2 (unlinked) -> plain confirmation, only V2 goes")
    info = request_delete(api, "V2")
    assert info["linked"] == [], f"linkedTrackIds: {info['linked']}"
    assert info["text"] == 'Delete track "V2" and all its clips?', repr(info["text"])
    assert info["title"] == "Delete track", info["title"]
    confirm_delete_counted(api, "delete V2")
    after = state(api)
    expected_tracks = [t for t in baseline["tracks"] if t["trackId"] != "V2"]
    expected_clips = [c for c in baseline["clips"] if c["clipId"] != "vC"]
    assert after["tracks"] == expected_tracks, f"tracks after: {after['tracks']}"
    assert after["clips"] == expected_clips, "V1/A1 clips or links changed"
    undo(api)
    assert_state_equals(api, baseline, "after undo of V2 delete")

    # ---------------------------------------------------------------- 6
    step("6. Cancel leaves everything untouched")
    u0 = undo_count(api)
    request_delete(api, "V1")
    press_dialog_button(api, confirm=False)
    time.sleep(0.5)
    assert_state_equals(api, baseline, "after cancel")
    assert undo_count(api) == u0, f"cancel created an undo entry ({u0} -> {undo_count(api)})"

    # ---------------------------------------------------------------- 7
    step("7. Delete V1, save, reload")
    request_delete(api, "V1")
    confirm_delete_counted(api, "delete V1 before save")
    after = state(api)
    if os.path.exists(project_file):
        mtime0 = os.path.getmtime(project_file)
    else:
        mtime0 = None
    assert api.exec("return root.saveProject();") is True, "saveProject() failed"
    wait_until(lambda: os.path.exists(project_file) and os.path.getmtime(project_file) != mtime0,
               timeout=10, description="project file to be written")
    with open(project_file) as f:
        saved = json.load(f)
    saved_tracks = [t.get("trackId") for t in common_project.active_state(saved).get("tracks", [])]
    print(f"  saved tracks: {saved_tracks}")
    assert "V1" not in saved_tracks and "A1" not in saved_tracks, saved_tracks
    kept = undo_count(api)
    assert kept > 0
    # the saved history comes back with the project: emptied here, so only the load can bring it
    api.exec("root.timelinePanelRef.undoHistory.clearAll(); return true;")
    api.exec(f"root.loadProject({json.dumps(project_file)}); return true;")
    wait_until(
        lambda: api.eval(
            "!!(root.timelinePanelRef && !loadingDialog.visible && root.timelinePanelRef.undoCount === %d)"
            " && root.timelinePanelRef.clipsModel.count === %d" % (kept, len(after["clips"]))
        ) is True,
        timeout=30, description="project to reload",
    )
    time.sleep(1.0)
    assert_state_equals(api, after, "after reload", ignore_waveform=True)
    responsive(api, "after reload", timeout=10)

    # ---------------------------------------------------------------- 8
    step("8. Chain V1-A1-V2 -> deleting V1 deletes V2, V1, A1")
    chain_src = """
        var p = root.timelinePanelRef;
        var path = %s;
        var sid = Backend.projectBinModel.itemIdForPath(path) || "";
        function track(id, type) {
            return {trackId: id, type: type, name: "", disabled: false, hidden: false,
                    muted: false, volume: 1.0, solo: false, pan: 0.0, locked: false};
        }
        function add(id, trk, start, dur, v, a, linked, group) {
            p.clipsModel.append({
                clipId: id, trackId: trk,
                itemName: %s, itemPath: path,
                startTime: start, durationSeconds: dur,
                sourceOffset: 0,
                hasVideo: v, hasAudio: a,
                hasTransition: false, transitionDuration: 0, transitionType: "",
                transitionCutOffset: 0, transitionOriginalBId: "",
                transitionOriginalStartB: 0, transitionAudioTrimA: 0,
                linkGroupId: group, linkedClipId: linked, isLinked: linked !== "",
                sourceItemId: sid, waveformPath: "",
                effects: "", clipKind: "", titleParams: ""
            });
        }
        p.beginUndoableEdit();
        // Same row order as the defaults: V2, V1 above the audio tracks.
        var v2 = p.getTrackIndexFromId("V2");
        p.tracksModel.insert(v2 + 1, track("V1", "video"));
        var a2 = p.getTrackIndexFromId("A2");
        p.tracksModel.insert(a2, track("A1", "audio"));
        add("vD", "V1", 0, 5, true, false, "aD", "link_t4");
        add("aD", "A1", 0, 5, false, true, "vD", "link_t4");
        add("vE", "V2", 6, 5, true, false, "aE", "link_t5");
        add("aE", "A1", 6, 5, false, true, "vE", "link_t5");
        p.updateTimelineEngine();
        p.checkAllClipNeighbors();
        p.commitUndoableEdit("test chain setup");
        return p.tracksArray().map(function(t) { return t.trackId; });
    """ % (json.dumps(src_path), json.dumps(SOURCE_FILE))
    print(f"  tracks: {api.exec(chain_src)}")
    time.sleep(1.0)
    chain_state = state(api)
    info = request_delete(api, "V1")
    assert info["ids"] == ["V2", "V1", "A1"], f"trackIdsToDelete: {info['ids']}"
    for t in ("V2", "V1", "A1"):
        assert f'"{t}"' in info["text"], f"messageText lacks {t}: {info['text']!r}"
    confirm_delete_counted(api, "delete chain V1")
    assert track_ids(api) == ["A2"], f"tracks after chain delete: {track_ids(api)}"
    assert api.eval(P + ".clipsModel.count") == 0
    undo(api)
    assert_state_equals(api, chain_state, "after undo of chain delete")
    responsive(api, "end")

    api.close()
    print("\n  '- Del' pressed via: " + ", ".join(sorted(PATHS_USED["del_button"])))
    print("  dialog buttons pressed via: " + ", ".join(sorted(PATHS_USED["dialog_buttons"])))
    print("  setClips per delete: " + ", ".join(f"{l}={n}" for l, n in SETCLIPS_PER_DELETE))
    print("\n=== ALL CHECKS PASSED ===")
    return 0


if __name__ == "__main__":
    sys.exit(run())
