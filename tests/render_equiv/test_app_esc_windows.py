#!/usr/bin/env python3
"""Esc in the app's windows and dialogs (silent synthetic media).

Every window is opened and gets a REAL Esc key (xdotool). Esc does what the
window's Cancel / Close button does: it closes and nothing is applied.

  1  About, GPU info, Save As, Kdenlive import, Missing media, Project Settings
  2  Settings: plain close; a typed value is committed as with the Close
     button; an open combo list, the key capture cell, the "Replace?" and
     "Reset all?" questions each take the first Esc
  3  delete track, add track (with its combo open), split blocked
  4  render: overwrite and missing-source confirmations (no job starts)
  5  colour node dialogs
  6  main window dialogs: recovery, codecs, no GPU, version, decoder,
     proxy prompt (= Later), unsaved changes (= Cancel)
  7  media stall (= Keep waiting) and its cancelled notice (= Close)
  8  deliberately ignored: project loading dialog, proxy switch popup

Run through tests/ui/run_ui_test.sh (via the render_equiv wrapper).
"""
import json
import os
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.append(os.path.join(HERE, "..", "ui"))   # tests/ui has an inspect.py: append, never insert
sys.path.insert(0, HERE)
from gcs_api import GcsApi, settle  # noqa: E402
import test_app_render as R  # noqa: E402
from test_app_settings_guard import make_project  # noqa: E402

check, wait_until = R.check, R.wait_until
DISP = os.environ.get("GCS_TEST_DISPLAY", ":98")
P = "root.timelinePanelRef"
EW = "editingWorkspaceLoader.item"
api = None

# Walks an item tree (children + Flickable content items) for the first match.
FIND = """function find(n, pred) {
    if (!n) return null;
    if (pred(n)) return n;
    var kids = [];
    if (n.children) for (var i = 0; i < n.children.length; i++) kids.push(n.children[i]);
    if (n.contentItem && n.contentItem !== n) kids.push(n.contentItem);
    for (var j = 0; j < kids.length; j++) { var r = find(kids[j], pred); if (r) return r; }
    return null;
}
"""


def xdo(*args):
    subprocess.run(["xdotool", *map(str, args)], env=dict(os.environ, DISPLAY=DISP), check=True)


def key(name):
    xdo("key", name)
    settle()


def esc():
    key("Escape")


def ev(expr):
    return api.eval(expr)


def run(js):
    return api.exec(js)


def item_js(win, pred, body):
    return run(f"{FIND} var it = find({win}.contentItem, function(n) {{ return {pred} }}); {body}")


def click(win, pred):
    pos = item_js(win, pred, "if (!it) return ''; var p = it.mapToGlobal(it.width / 2, it.height / 2);"
                             " return p.x + ' ' + p.y;")
    if not pos:
        raise RuntimeError(f"item not found in {win}: {pred}")
    x, y = pos.split()
    xdo("mousemove", int(float(x)), int(float(y)), "click", "1")
    settle()


def visible(w):
    return ev(f"{w}.visible") is True


def show(w, how=None):
    run((how or f"{w}.show()") + "; return true;")
    wait_until(lambda: visible(w), 10, f"{w} shown")
    settle()


def esc_closes(name, w, how=None, extra=None):
    show(w, how)
    esc()
    check(f"{name}: Esc closes", not visible(w), {"visible": visible(w)})
    if extra:
        cond, info = extra()
        check(f"{name}: nothing applied", cond, info)


def opened(d):
    return ev(f"{d}.opened") is True


def open_popup(d):
    run(f"{d}.open(); return true;")
    wait_until(lambda: opened(d), 10, f"{d} opened")
    settle()


def setting(k):
    return str(ev(f"Backend.getSetting('{k}', '')"))


def project_identity():
    return [setting("project/name"), setting("project/location"), ev("root.currentProjectFilePath()")]


def test_plain_windows():
    esc_closes("About", "aboutWindow")
    esc_closes("GPU info", "gpuInfoDialog")
    esc_closes("Updates", "updateDialog")
    esc_closes("Timeline import", "timelineImportDialog", "timelineImportDialog.load('/nonexistent.otio')")
    esc_closes("History", "historyWindow")

    before = project_identity()
    show("saveAsWindow")
    xdo("type", "x")
    settle()
    esc()
    check("Save As: Esc closes", not visible("saveAsWindow"), {})
    check("Save As: nothing applied", project_identity() == before, {"now": project_identity()})

    esc_closes("Kdenlive import", "importKdenliveWindow",
               extra=lambda: (project_identity() == before, {"now": project_identity()}))
    esc_closes("Missing media", "missingMediaDialog", "missingMediaDialog.present(false)")
    esc_closes("Project Settings (no change)", "newProjectWindow", "root.openTimelineSettings()")


def settings_page(title):
    click("settingsWindow", f"n.current !== undefined && n.text === '{title}'")


def test_settings():
    w = "settingsWindow"
    esc_closes("Settings", w)

    show(w)
    settings_page("Editing")
    field = "n.objectName === 'defaultTransitionDurationField'"
    click(w, field)
    xdo("key", "ctrl+a")
    xdo("type", "3")
    settle()
    esc()
    got = setting("editing/defaultTransitionDuration")
    check("Settings: Esc commits a typed value like the Close button", not visible(w) and float(got) == 3.0,
          {"visible": visible(w), "value": got})

    for title, pred, keyname in (
            ("Proxy", "n.popup !== undefined && n.visible && n.model && n.model.length === 5"
                      " && n.model[0] === 'H.264 all-intra'", "proxy/defaultFormat"),
            ("Playback", "n.objectName === 'thumbDeviceCombo'", "thumbnails/decodeDevice")):
        show(w)
        settings_page(title)
        before = setting(keyname)
        click(w, pred)
        is_up = lambda: item_js(w, pred, "return it.popup.visible;")
        up = is_up()
        esc()
        check(f"Settings {title}: Esc closes the combo list only", up is True and is_up() is False and visible(w),
              {"wasUp": up, "up": is_up(), "window": visible(w)})
        esc()
        check(f"Settings {title}: second Esc closes, nothing applied",
              not visible(w) and setting(keyname) == before, {"visible": visible(w)})

    # keyboard page: capture cell, "Replace?" and "Reset all?"
    show(w)
    settings_page("Keyboard")
    cell = ("n.actionId !== undefined && n.slot === 1 && n.capturing !== undefined && n.visible"
            " && n.actionId !== 'play_pause'")
    snapshot = lambda: ev("JSON.stringify(Backend.shortcuts.actions().map(function(a) { return a.sequences }))")
    keys0 = snapshot()
    click(w, cell)
    cap = lambda: item_js(w, cell, "return it.capturing;")
    was = cap()
    esc()
    check("Settings capture cell: Esc cancels the capture, window stays",
          was is True and cap() is False and visible(w) and snapshot() == keys0, {"was": was, "now": cap()})

    question = lambda text: item_js(w, f"n.text === '{text}' && n.visible", "return !!it;")
    click(w, cell)
    key("space")   # already bound -> "Replace?"
    asked = question("Replace")
    esc()
    check("Settings 'Replace?' question: Esc cancels it, window stays",
          asked is True and question("Replace") is False and visible(w) and snapshot() == keys0, {"asked": asked})
    click(w, "n.text === 'Reset all to defaults' && n.visible")
    asked = question("Reset all")
    esc()
    check("Settings 'Reset all?' question: Esc cancels it, window stays",
          asked is True and question("Reset all") is False and visible(w), {"asked": asked})
    esc()
    check("Settings keyboard page: next Esc closes", not visible(w), {})


def test_timeline_windows():
    ntracks = lambda: ev(f"{P}.tracksModel.count")
    n0 = ntracks()
    w = f"{P}.toolbar.deleteTrackDialog"
    esc_closes("Delete track", w, f"{P}.toolbar.currentTrackIndex = 0; {P}.toolbar.openDeleteTrackDialog()",
               extra=lambda: (ntracks() == n0, {"tracks": ntracks()}))

    d, combo = f"{P}.toolbar.addTrackPopup", f"{P}.toolbar.addTrackTypeCombo"
    open_popup(d)
    run(f"{combo}.forceActiveFocus(); {combo}.popup.open(); return true;")
    wait_until(lambda: ev(f"{combo}.popup.visible") is True, 5, "combo list")
    settle()
    esc()
    check("Add track: Esc closes the combo list only",
          ev(f"{combo}.popup.visible") is False and opened(d), {"dialog": opened(d)})
    esc()
    check("Add track: second Esc closes, no track added", not opened(d) and ntracks() == n0, {"tracks": ntracks()})

    esc_closes("Split blocked", f"{P}.splitBlockedDialog", f"{P}.splitBlockedDialog.present()")


def test_render():
    run('root.currentWorkspace = "Render"; return true;')
    wait_until(lambda: ev("!!renderWorkspaceLoader.item") is True, 30, "render workspace")
    settle()
    idle = lambda: (R.jobs_idle(api) is True, {})
    for name, alias in (("Overwrite confirm", "overwriteDialog"), ("Missing sources warning", "missingDialog")):
        w = f"renderWorkspaceLoader.item.settingsPanel.{alias}"
        esc_closes(name, w, f"{w}.pendingOutputPath = '/nonexistent/x.mp4'; {w}.visible = true", extra=idle)


def test_colour():
    run('root.currentWorkspace = "Colour"; return true;')
    settle()
    for name, alias in (("Reset grade", "resetDialog"), ("Node label", "nodeLabelDialog")):
        d = f"{EW}.colourLayout.nodeEditor.{alias}"
        open_popup(d)
        esc()
        check(f"{name}: Esc closes", not opened(d), {})
    run('root.currentWorkspace = "Editing"; return true;')
    settle()


def test_main_dialogs():
    for name, d in (("Version", "projectVersionDialog"), ("Decoder missing", "decoderUnavailableDialog"),
                    ("Undo history not loaded", "historyRefusedDialog")):
        open_popup(d)
        esc()
        check(f"{name}: Esc closes", not opened(d), {})

    before = setting("warnings/noGPU")
    open_popup("noGPUDialog")
    run("dontShowAgainCheckbox.checked = true; return true;")
    esc()
    check("No GPU: Esc closes without saving the checkbox",
          not opened("noGPUDialog") and setting("warnings/noGPU") == before, {"value": setting("warnings/noGPU")})

    run("Backend.setSetting('warnings/codecsDismissed', 'not yet'); return true;")
    open_popup("codecMissingDialog")
    run("codecDontShowCheck.checked = true; return true;")
    esc()
    want = str(ev("Codecs.missingSignature"))
    check("Codecs missing: Esc = the Close button (checkbox remembered)",
          not opened("codecMissingDialog") and setting("warnings/codecsDismissed") == want,
          {"stored": setting("warnings/codecsDismissed"), "signature": want})

    identity = project_identity()
    open_popup("recoveryDialog")
    xdo("mousemove", 5, 450, "click", "1")
    settle()
    check("Recovery: a click outside still does nothing", opened("recoveryDialog"), {})
    esc()
    check("Recovery: Esc = Cancel, nothing loaded",
          not opened("recoveryDialog") and not visible("loadingDialog") and project_identity() == identity, {})

    open_popup("proxyBackfillPromptDialog")
    esc()
    paused = setting("project/proxyGenerationPaused")
    check("Proxy prompt: Esc = Later (queued paused)",
          not opened("proxyBackfillPromptDialog") and paused.lower() == "true", {"paused": paused})

    # the app's own way to the question, with a really modified project
    n = ev(f"{P}.tracksModel.count")
    run(f"{P}.addTrack('Video', ''); return true;")
    settle()
    run("root.guardUnsaved('testing', function() { root.title = 'ESC-RAN-ACTION' }); return true;")
    wait_until(lambda: opened("unsavedDialog"), 10, "unsaved question")
    settle()
    esc()
    check("Unsaved changes: Esc = Cancel, action not run",
          not opened("unsavedDialog") and ev("root.title") != "ESC-RAN-ACTION"
          and ev("unsavedDialog.pendingAction === null") is True and ev(f"{P}.tracksModel.count") == n + 1, {})
    # the default answer: Enter = Save, then the action runs
    old = ev("root.title")
    run("root.guardUnsaved('testing', function() { root.title = 'ENTER-RAN-ACTION' }); return true;")
    wait_until(lambda: opened("unsavedDialog"), 10, "unsaved question again")
    settle()
    xdo("key", "Return")
    settle()
    check("Unsaved changes: Enter = Save, then the action runs",
          not opened("unsavedDialog") and ev("root.title") == "ENTER-RAN-ACTION" and ev("root.hasUnsavedChanges()") is False, {})
    run(f"root.title = {json.dumps(old)}; return true;")


def test_media_stall():
    w = f"{EW}.mediaStallDialog"
    esc_closes("Media stall (Keep waiting)", w, f"{w}.present()",
               extra=lambda: (ev(f"{w}.cancelledNotice") is False, {}))
    esc_closes("Media stall cancelled notice", w, f"{w}.cancelledNotice = true; {w}.present()",
               extra=lambda: (ev(f"{w}.cancelledNotice") is False, {}))


def test_ignored():
    show("loadingDialog", "loadingDialog.open()")
    esc()
    check("Loading dialog has no Cancel: Esc ignored", visible("loadingDialog"), {})
    run("loadingDialog.close(); return true;")
    settle()
    open_popup("proxySwitchPopup")
    esc()
    check("Proxy switch popup has no Cancel: Esc ignored", opened("proxySwitchPopup"), {})
    run("proxySwitchPopup.close(); return true;")


def main():
    global api
    for _ in range(60):
        try:
            api = GcsApi(timeout=90)
            break
        except OSError:
            time.sleep(1)
    path = make_project(os.path.join(R.WORK, "escproj"))
    wait_until(lambda: ev(f"!!{EW}") is True, 60, "workspace")
    run("root.autosaveEnabled = false; return true;")
    run(f"root.loadProject({json.dumps(path)}); return true;")
    wait_until(lambda: ev("root.isProjectOpen && !loadingDialog.visible") is True, 90, "project load")
    settle()

    for t in (test_plain_windows, test_settings, test_timeline_windows, test_render, test_colour,
              test_main_dialogs, test_media_stall, test_ignored):
        try:
            t()
        except Exception as e:  # noqa: BLE001
            import traceback
            traceback.print_exc()
            check(t.__name__, False, {"error": str(e)})

    with open(os.environ["GCS_APP_LOG"], errors="replace") as f:
        log = f.read()
    bad = [ln for ln in log.splitlines()
           if "Ambiguous" in ln or "set multiple times" in ln or "unavailable" in ln and "qrc:" in ln
           or "TypeError" in ln or "ReferenceError" in ln]
    check("app log: no ambiguous shortcut / QML errors", not bad, {"lines": bad[:10]})

    if R.fails:
        print("RESULT: FAIL " + "; ".join(R.fails))
        sys.exit(1)
    print("RESULT: PASS")


if __name__ == "__main__":
    main()
