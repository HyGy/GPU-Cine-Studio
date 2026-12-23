#!/usr/bin/env python3
"""A new project made while the Editing page is still loading (right after the
start) must get its timeline: without one nothing edited in it is saved.

    RE_TEST_SCRIPT=.../test_app_new_project_early.py tests/render_equiv/run_app.sh x
"""
import json
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import test_app_render as R  # noqa: E402
from gcs_api import GcsApi  # noqa: E402

check, WORK = R.check, R.WORK
PANEL = "root.timelinePanelRef"


def saved(path):
    with open(path) as f:
        return json.load(f)["timelines"]


def main():
    api = GcsApi(timeout=60)
    d = os.path.join(WORK, "early")
    os.makedirs(d, exist_ok=True)
    path = os.path.join(d, "early.gpucs")
    # the page of the app's own start first: Qt 6.4 crashes when a Loader is switched off in the middle of loading
    api.wait_for("!!editingWorkspaceLoader.item", 60)
    # reload the page and create the project in the same call: the page cannot be ready yet
    early = api.exec(f"""
        root.unloadPage(editingWorkspaceLoader); editingWorkspaceLoader.asynchronous = true; editingWorkspaceLoader.active = true;
        var loading = !editingWorkspaceLoader.item;
        Backend.setSetting("project/fileName", "early.gpucs"); Backend.setSetting("project/location", {json.dumps(d)});
        Backend.setSetting("project/name", "early");
        newProjectWindow.isNewProject = true; newProjectWindow.accepted();
        return loading;""")
    check("the project is created while the Editing page is still loading", early is True, {"loading": early})
    api.wait_for(f"!!(editingWorkspaceLoader.item && {PANEL}) && root.timelineStoreRef.order.length === 1", 30)
    api.settle(delayed=True)
    tl = saved(path)
    check("the project file has one timeline with tracks",
          tl.get("count") == 1 and len(tl["items"][0]["state"].get("tracks", [])) == 4, {"timelines": str(tl)[:300]})
    # an edit is in the saved file
    clip = {"clipId": "x1", "trackId": "V1", "itemName": "a", "itemPath": "", "startTime": 1.0, "durationSeconds": 2.0,
            "sourceOffset": 0.0, "hasVideo": True, "hasAudio": False, "hasTransition": False, "transitionDuration": 0,
            "transitionType": "", "linkGroupId": "", "linkedClipId": "", "isLinked": False, "sourceItemId": "",
            "waveformPath": "", "effects": "", "clipKind": "", "titleParams": ""}
    api.exec(f"{PANEL}.clipsModel.append({json.dumps(clip)}); return true;")
    ok = api.exec("return root.saveProject();")
    clips = [c["clipId"] for c in saved(path)["items"][0]["state"]["clips"]]
    check("a clip added afterwards is saved", ok is True and clips == ["x1"], {"clips": clips})
    # safety net: even a store without a timeline must not drop the clips
    api.exec("root.timelineStoreRef.initFromProject(null); return root.saveProject();")
    tl = saved(path)
    clips = [c["clipId"] for it in tl["items"] for c in it["state"]["clips"]]
    check("no timeline in the store: the clips are saved as Timeline 1", clips == ["x1"], {"clips": clips, "count": tl["count"]})
    # quitting while the page is loading (unloadPage() in main.qml): dropped half-made it crashed the app
    done = 0
    for wait_ms in (0, 30, 80, 150, 300, 600):
        api.exec("root.unloadPage(editingWorkspaceLoader); editingWorkspaceLoader.asynchronous = true; "
                 "editingWorkspaceLoader.active = true; return true;")
        time.sleep(wait_ms / 1000)          # how far the load has got is what is tested
        done += api.exec("var l = editingWorkspaceLoader.status === Loader.Loading; root.unloadPage(editingWorkspaceLoader); "
                         "return l && !editingWorkspaceLoader.item;") is True
    check("a page still loading can be unloaded (quit right after the start)", done >= 3, {"while_loading": done})
    print("PASS" if not R.fails else "FAIL: " + ", ".join(R.fails), flush=True)
    return 0 if not R.fails else 1


if __name__ == "__main__":
    sys.exit(main())
