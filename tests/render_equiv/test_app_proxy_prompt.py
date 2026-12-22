#!/usr/bin/env python3
"""Missing-proxies prompt on project open, three choices, and the per-project
"Pause proxy generation" setting (silent synthetic media).

  Later                 proxy editing stays on, the missing proxies are queued
                        with generation paused, the file keeps it (generationPaused)
  reopen                asks again (the queue is not saved)
  Resume / untick       the queue starts; pausing again lets the running one finish
  Disable Proxy Editing proxy editing off, saved, no prompt on the next open
  Generate Now / Later  queue every set's missing proxies; the active proxy is NOT changed

Run through tests/ui/run_ui_test.sh (via the render_equiv wrapper).
"""
import json
import os
import shutil
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.append(os.path.join(HERE, "..", "ui"))   # tests/ui has an inspect.py: append, never insert
sys.path.insert(0, HERE)
from gcs_api import GcsApi, settle  # noqa: E402
import test_app_render as R  # noqa: E402
from test_app_timelines import clip, tr  # noqa: E402

WORK, MEDIA = R.WORK, R.MEDIA
W, H = R.W, R.H
check = R.check
wait_until = R.wait_until
NAMES = ("pic.mp4", "bars.mp4")


def write_set_list(d):
    """The list of proxy sets lives in the cache registry."""
    os.makedirs(os.path.join(d, ".cache"), exist_ok=True)
    with open(os.path.join(d, ".cache", "cache_registry.json"), "w") as f:
        json.dump({"version": 3, "items": {}, "proxySets": ["320x180@h264_intra"]}, f)


def make_project(d):
    os.makedirs(d, exist_ok=True)
    for f in os.listdir(d):
        p = os.path.join(d, f)
        if os.path.isfile(p):
            os.remove(p)
    write_set_list(d)
    clips = [clip("p1", "V1", NAMES[0], 0.0, 4.0), clip("p2", "V1", NAMES[1], 4.0, 4.0)]
    src = [{"audioChannels": 0, "duration": "00:00:04.00", "id": "item_" + n,
            "metadata": {"duration": "00:00:04.00", "hasAudioStream": False, "frameRate": "25.00 fps",
                         "resolution": "640x360", "videoCodec": "H.264"},
            "name": n, "path": "file://" + os.path.join(MEDIA, n), "type": "video"} for n in NAMES]
    proj = {
        "version": "1.0",
        "projectSettings": {"fileName": "px.gpucs", "location": d, "name": "px", "description": "",
                            "profile": {"width": W, "height": H, "fps": "25.00"},
                            "videoTracks": 1, "audioTracks": 1,
                            "thumbnails": {"video": False, "audio": False}, "decoder": "auto",
                            "proxy": {"enabled": True, "targetResolution": "320x180",
                                      "activeResolution": "Original (no proxy)", "format": "h264_intra",
                                      "activeVariant": "", "pauseDuringPlayback": False, "computeDevice": ""},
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
    path = os.path.join(d, "px.gpucs")
    with open(path, "w") as f:
        json.dump(proj, f, indent=2)
    return path


def state(api):
    return {"prompt": api.eval("proxyBackfillPromptDialog.visible"),
            "enabled": str(api.eval("Backend.getSetting('project/proxyEnabled', false)")).lower() == "true",
            "paused": api.eval("Backend.cacheManager.proxyQueuePaused"),
            "pending": api.eval("Backend.cacheManager.pendingProxyCount()"),
            "generating": api.eval("Backend.cacheManager.generatingProxyCount")}


def saved_proxy(path):
    with open(path) as f:
        return json.load(f)["projectSettings"]["proxy"]


def load(api, path, expect_prompt):
    api.exec(f"proxyBackfillPromptDialog.close(); root.loadProject({json.dumps(path)}); return true;")
    wait_until(lambda: api.eval("root.isProjectOpen && !loadingDialog.visible") is True, 90, "project load")
    if expect_prompt:
        wait_until(lambda: api.eval("proxyBackfillPromptDialog.visible") is True, 20, "missing-proxies prompt")
    else:
        time.sleep(3)


def main():
    api = GcsApi(timeout=90)
    path = make_project(os.path.join(WORK, "proxyproj"))
    wait_until(lambda: api.eval("!!editingWorkspaceLoader.item") is True, 60, "workspace")
    api.exec("root.autosaveEnabled = false; return true;")

    # 1. prompt with three buttons
    load(api, path, True)
    btns = api.eval("(function f(it){ var out=[]; (function g(x){ if(!x) return; if(x.objectName && "
                    "String(x.objectName).indexOf('proxyPrompt')===0) out.push(x.objectName); "
                    "var k=x.children||[]; for(var i=0;i<k.length;i++) g(k[i]) })(it); return out.sort() })"
                    "(proxyBackfillPromptDialog.footer)")
    check("prompt offers Generate Now, Later and Disable Proxy Editing",
          btns == ["proxyPromptDisable", "proxyPromptLater", "proxyPromptNow"], {"buttons": btns})

    # 2. Later: enabled stays, queued + paused, nothing starts, saved
    api.exec("proxyBackfillPromptDialog.reject(); return true;")
    time.sleep(3)
    s = state(api)
    check("Later: proxy editing stays on, the missing proxies are queued, generation paused, nothing runs",
          s["enabled"] and s["paused"] and s["pending"] == len(NAMES) and s["generating"] == 0, s)
    f = saved_proxy(path)
    check("Later: the saved file keeps proxy editing on and generation paused; the active proxy is not changed",
          f["enabled"] is True and f.get("generationPaused") is True
          and f["activeResolution"] == "Original (no proxy)" and f.get("activeVariant") == "", f)
    with open(os.path.join(os.path.dirname(path), ".cache", "cache_registry.json")) as rf:
        sets = json.load(rf).get("proxySets")
    check("Later: the cache registry lists the set, the project file has no list",
          sets == ["320x180@h264_intra"] and "variants" not in f, {"sets": sets, "file": f})

    # 3. Proxy tab: the pause is ticked
    api.exec("newProjectWindow.isNewProject = false; newProjectWindow.show(); return true;")
    settle()
    tab = api.eval("(function(){ var r = {}; (function g(x){ if(!x) return; "
                   "if(x.objectName==='proxyGenerationPausedCheckBox') r.paused = x.checked; "
                   "var k=x.children||[]; for(var i=0;i<k.length;i++) g(k[i]) })(newProjectWindow.contentItem); "
                   "return r })()")
    check("Proxy tab: Pause proxy generation is ticked", tab.get("paused") is True, tab)
    api.exec("newProjectWindow.close(); return true;")

    # 4. reopen: asks again
    load(api, path, True)
    s = state(api)
    check("reopen with generation paused: asks again", s["prompt"] and s["paused"], s)

    # 5. Later again, then resume: the queue starts; pausing lets the running one finish
    api.exec("proxyBackfillPromptDialog.reject(); return true;")
    time.sleep(2)
    api.exec("Backend.setSetting('project/proxyGenerationPaused', false); "
             "Backend.cacheManager.setProxyQueuePaused(false); return true;")
    wait_until(lambda: api.eval("Backend.cacheManager.generatingProxyCount") > 0
               or api.eval("Backend.cacheManager.pendingProxyCount()") < len(NAMES), 20, "queue starts")
    api.exec("Backend.cacheManager.setProxyQueuePaused(true); return true;")
    s1 = state(api)
    time.sleep(1)
    s2 = state(api)
    check("resume starts the queue; pausing keeps the rest waiting",
          s1["pending"] < len(NAMES) and s2["pending"] == s1["pending"], {"after_pause": s1, "later": s2})
    api.exec("Backend.cacheManager.cancelAllProxyGeneration(); return true;")
    time.sleep(1)

    # 6. Disable Proxy Editing: off, saved, no prompt next time
    # proxies finished in step 5 would no longer be "missing": start from an empty cache
    shutil.rmtree(os.path.join(os.path.dirname(path), ".cache"), ignore_errors=True)
    write_set_list(os.path.dirname(path))
    load(api, path, True)
    api.exec("proxyBackfillPromptDialog.disableProxyEditing(); return true;")
    time.sleep(2)
    s = state(api)
    f = saved_proxy(path)
    check("Disable Proxy Editing: off and saved", (not s["enabled"]) and f["enabled"] is False, {"s": s, "f": f})
    load(api, path, False)
    s = state(api)
    check("next open after Disable: no prompt", not s["prompt"], s)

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
