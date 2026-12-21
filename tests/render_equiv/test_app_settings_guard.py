#!/usr/bin/env python3
"""Project Settings: the unsaved-changes guard (silent synthetic media).

Closing the dialog WITHOUT OK (Cancel / the window's X / Esc) while a setting that OK would save
differs from what it was when the dialog opened asks "Unsaved changes" first.

  1  no change: Cancel closes at once, no question
  2  Settings-tab change + Cancel -> question; Keep editing keeps the dialog and the edit;
     Cancel again + Discard closes, the project setting is unchanged
  3  change and change back: no question; switching tabs is not a change
  4  a Timelines-tab rename -> question
  5  an immediate Proxy tab action (Add proxy format) alone: no question, the set exists
  6  the window's X (close()) with a change -> stays open, question shown
  7  OK with changes: no question, applied
     (also: Esc with a change asks; Esc inside the question = Keep editing)


Run through tests/ui/run_ui_test.sh (via the render_equiv wrapper).
"""
import json
import os
import shutil
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.append(os.path.join(HERE, "..", "ui"))   # tests/ui has an inspect.py: append, never insert
sys.path.insert(0, HERE)
from gcs_api import GcsApi  # noqa: E402
import test_app_render as R  # noqa: E402
from test_app_timelines import clip, tr  # noqa: E402

WORK, MEDIA = R.WORK, R.MEDIA
W, H = R.W, R.H
check = R.check
wait_until = R.wait_until
NAMES = ("pic.mp4", "bars.mp4")
D = "newProjectWindow"


def make_project(d):
    os.makedirs(d, exist_ok=True)
    for f in os.listdir(d):
        p = os.path.join(d, f)
        if os.path.isfile(p):
            os.remove(p)
    shutil.rmtree(os.path.join(d, ".cache"), ignore_errors=True)
    clips = [clip("p1", "V1", NAMES[0], 0.0, 4.0), clip("p2", "V1", NAMES[1], 4.0, 4.0)]
    src = [{"audioChannels": 0, "duration": "00:00:04.00", "id": "item_" + n,
            "metadata": {"duration": "00:00:04.00", "hasAudioStream": False, "frameRate": "25.00 fps",
                         "resolution": "640x360", "videoCodec": "H.264"},
            "name": n, "path": "file://" + os.path.join(MEDIA, n), "type": "video"} for n in NAMES]
    proj = {
        "version": "1.0",
        "projectSettings": {"fileName": "sg.gpucs", "location": d, "name": "sg", "description": "orig",
                            "profile": {"width": W, "height": H, "fps": "25.00"},
                            "videoTracks": 1, "audioTracks": 1,
                            "thumbnails": {"video": False, "audio": False}, "decoder": "auto",
                            "proxy": {"enabled": False, "targetResolution": "320x180",
                                      "activeResolution": "Original (no proxy)", "format": "h264_intra",
                                      "variants": [], "activeVariant": "",
                                      "pauseDuringPlayback": False, "computeDevice": ""},
                            "clipFitting": {"scaling": "fit", "anchorH": "center", "anchorV": "center"},
                            "renderQuality": {}, "currentWorkspace": "Editing"},
        "projectBin": {"sourceFiles": src},
        "timelines": {"count": 1, "active": "tl1", "nextId": 2, "items": [
            {"id": "tl1", "name": "Timeline 1", "settings": {"width": W, "height": H, "fps": "25.00"},
             "view": {"playhead_s": 0, "pps": 60, "contentX": 0, "contentY": 0, "trackHeight": 121},
             "state": {"clips": clips, "tracks": [tr("V1", "video"), tr("A1", "audio")],
                       "pixelsPerSecond": 60, "totalSeconds": 10, "masterVolume": 1,
                       "rippleAllTracks": False}}]},
        "audio": {}, "effects": {},
    }
    path = os.path.join(d, "sg.gpucs")
    with open(path, "w") as f:
        json.dump(proj, f, indent=2)
    return path


def open_dialog(api, tab=0):
    api.exec("root.openTimelineSettings(); return true;")
    wait_until(lambda: api.eval(f"{D}.visible") is True, 20, "settings dialog")
    time.sleep(0.6)
    api.exec(f"{D}.setTab({tab}); return true;")


def asking(api):
    return api.eval(f"{D}.unsavedDialogVisibleForTests()") is True


def is_open(api):
    return api.eval(f"{D}.visible") is True


def desc(api):
    return str(api.eval("Backend.getSetting('project/description', '')"))


def force_close(api):
    api.exec(f"{D}.unsavedKeepForTests(); {D}.guardBypass = true; {D}.close(); return true;")
    wait_until(lambda: not is_open(api), 10, "dialog closed")


def main():
    api = GcsApi(timeout=90)
    path = make_project(os.path.join(WORK, "sgproj"))
    wait_until(lambda: api.eval("!!editingWorkspaceLoader.item") is True, 60, "workspace")
    api.exec("root.autosaveEnabled = false; return true;")
    api.exec(f"root.loadProject({json.dumps(path)}); return true;")
    wait_until(lambda: api.eval("root.isProjectOpen && !loadingDialog.visible") is True, 90, "project load")
    time.sleep(2)
    shot = os.environ.get("RE_GUARD_SHOT", "")

    # 1. no change -> Cancel closes at once
    open_dialog(api)
    titles = api.eval(f"{D}.tabTitlesForTests()")
    check("the tab bar has exactly Settings, Timelines, Proxy, Cache",
          titles == "Settings,Timelines,Proxy,Cache", {"tabs": titles})
    if shot:
        time.sleep(0.5)
        subprocess.run(["import", "-display", os.environ.get("GCS_TEST_DISPLAY", ":98"), "-window", "root",
                        shot + "_tabs.png"], check=False)
    check("fresh dialog: no unsaved changes", api.eval(f"{D}.hasUnsavedChangesForTests()") is False, {})
    api.exec(f"{D}.setTab(1); {D}.setTab(2); {D}.setTab(0); return true;")
    check("switching tabs is not a change", api.eval(f"{D}.hasUnsavedChangesForTests()") is False, {})
    api.exec(f"{D}.pressCancelForTests(); return true;")
    time.sleep(0.6)
    check("no change: Cancel closes at once, no question", not is_open(api) and not asking(api), {"open": is_open(api)})

    # 2. Settings change -> Cancel -> question
    open_dialog(api)
    api.exec(f"{D}.setDescriptionForTests('changed text'); return true;")
    check("a description edit is an unsaved change", api.eval(f"{D}.hasUnsavedChangesForTests()") is True, {})
    api.exec(f"{D}.pressCancelForTests(); return true;")
    wait_until(lambda: asking(api), 10, "question")
    txt = api.eval(f"{D}.unsavedTextForTests()")
    check("Cancel with a change asks 'Close without saving?' and names the area",
          is_open(api) and "not saved yet" in txt and "Settings" in txt, {"text": txt})
    if shot:
        time.sleep(0.5)
        subprocess.run(["import", "-display", os.environ.get("GCS_TEST_DISPLAY", ":98"), "-window", "root",
                        shot + "_question.png"], check=False)
    api.exec(f"{D}.unsavedKeepForTests(); return true;")
    time.sleep(0.5)
    check("Keep editing: the dialog stays open with the edit",
          is_open(api) and not asking(api) and api.eval(f"{D}.descriptionForTests()") == "changed text", {})
    api.exec(f"{D}.pressCancelForTests(); return true;")
    wait_until(lambda: asking(api), 10, "question again")
    api.exec(f"{D}.unsavedDiscardForTests(); return true;")
    wait_until(lambda: not is_open(api), 10, "closed by Discard")
    check("Discard changes closes; the project's description is unchanged", desc(api) == "orig", {"desc": desc(api)})

    # 3. change and change back
    open_dialog(api)
    api.exec(f"{D}.setDescriptionForTests('x'); {D}.setDescriptionForTests('orig'); return true;")
    check("changing a value back is not a change", api.eval(f"{D}.hasUnsavedChangesForTests()") is False, {})
    api.exec(f"{D}.pressCancelForTests(); return true;")
    time.sleep(0.5)
    check("changed back: Cancel closes at once", not is_open(api) and not asking(api), {})

    # 4. Timelines tab rename
    open_dialog(api, 1)
    api.exec(f"{D}.tlModel.setProperty(0, 'name', 'Renamed'); return true;")
    api.exec(f"{D}.pressCancelForTests(); return true;")
    wait_until(lambda: asking(api), 10, "question for the rename")
    txt = api.eval(f"{D}.unsavedTextForTests()")
    check("a timeline rename asks (Timelines named)", "Timelines" in txt, {"text": txt})
    api.exec(f"{D}.unsavedDiscardForTests(); return true;")
    wait_until(lambda: not is_open(api), 10, "closed")

    # 5. immediate proxy action only
    open_dialog(api, 2)
    added = api.eval(f"{D}.pxAddForTests('320x180', 'h264_intra')")
    time.sleep(0.5)
    check("Add proxy format alone is not an unsaved change (it acted at once)",
          added is True and api.eval(f"{D}.hasUnsavedChangesForTests()") is False, {"added": added})
    api.exec(f"{D}.pressCancelForTests(); return true;")
    time.sleep(0.6)
    check("no question; the proxy set exists",
          not is_open(api) and not asking(api) and api.eval("Backend.proxyVariants().length") == 1, {})
    api.exec("Backend.cacheManager.cancelAllProxyGeneration(); return true;")

    # 6. the window's X
    open_dialog(api)
    api.exec(f"{D}.setDescriptionForTests('via X'); {D}.close(); return true;")
    time.sleep(0.8)
    check("window close (X) with a change stays open and asks", is_open(api) and asking(api), {"open": is_open(api)})
    api.exec(f"{D}.unsavedKeepForTests(); return true;")
    time.sleep(0.4)
    api.exec(f"{D}.close(); return true;")
    wait_until(lambda: asking(api), 10, "question on second X")
    api.exec(f"{D}.unsavedDiscardForTests(); return true;")
    wait_until(lambda: not is_open(api), 10, "closed by X + Discard")
    check("X + Discard: closed, setting unchanged", desc(api) == "orig", {"desc": desc(api)})

    # Esc: asks; Esc inside the question = Keep editing (needs the window to have the keyboard focus)
    open_dialog(api)
    api.exec(f"{D}.setDescriptionForTests('via Esc'); {D}.requestActivate(); return true;")
    time.sleep(0.6)
    disp = os.environ.get("GCS_TEST_DISPLAY", ":98")
    subprocess.run(["xdotool", "key", "Escape"], env=dict(os.environ, DISPLAY=disp), check=False)
    time.sleep(0.8)
    check("Esc with a change asks", is_open(api) and asking(api), {"open": is_open(api), "asking": asking(api)})
    subprocess.run(["xdotool", "key", "Escape"], env=dict(os.environ, DISPLAY=disp), check=False)
    time.sleep(0.8)
    check("Esc inside the question = Keep editing (dialog and edit stay)",
          is_open(api) and not asking(api) and api.eval(f"{D}.descriptionForTests()") == "via Esc", {})
    api.exec(f"{D}.setDescriptionForTests('orig'); {D}.pressCancelForTests(); return true;")
    time.sleep(0.6)

    # 7. OK with changes
    open_dialog(api)
    api.exec(f"{D}.setDescriptionForTests('saved text'); {D}.pressOkForTests(); return true;")
    time.sleep(1.0)
    check("OK with changes: closes without a question, applied",
          not is_open(api) and not asking(api) and desc(api) == "saved text", {"desc": desc(api)})
    open_dialog(api)
    check("reopened after OK: clean again", api.eval(f"{D}.hasUnsavedChangesForTests()") is False, {})
    api.exec(f"{D}.pressCancelForTests(); return true;")
    time.sleep(0.5)

    if R.fails:
        print("RESULT: FAIL " + "; ".join(R.fails))
        sys.exit(1)
    print("RESULT: PASS")


if __name__ == "__main__":
    try:
        main()
    except SystemExit:
        raise
    except Exception as e:  # noqa: BLE001
        import traceback
        traceback.print_exc()
        print(f"RESULT: FAIL {e}")
        sys.exit(1)
