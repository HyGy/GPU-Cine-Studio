#!/usr/bin/env python3
"""A file that is still being read is not placed on the timeline (its length and
sound would be guessed); it can be as soon as it is read, also in the middle of a
drag, and reading is tried again after a timeout.

Run through run_app.sh with GCS_METADATA_HOLD (a file: nothing is read while it
exists) and GCS_METADATA_TIMEOUTS=1,20000 (the first attempt always times out).
"""
import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from clip_common import *  # noqa: F401,F403,E402
import clip_common as C  # noqa: E402
import test_app_timelines as T  # noqa: E402
from test_app_push import AREA, bin_point, hover, release  # noqa: E402

HOLD = os.environ["GCS_METADATA_HOLD"]
BIN = "Backend.projectBinModel"


def unread_project(api):
    path = C.make_project(os.path.join(C.R.WORK, "unread"), [T.clip("x1", "V1", "pic.mp4", 0.0, 2.0)])
    with open(path) as f:
        text = f.read()
    proj = json.loads(text)

    def strip(o):
        if isinstance(o, list):
            for x in o:
                strip(x)
        elif isinstance(o, dict):
            if o.get("id") == "item_bars.mp4":
                o.pop("metadata", None), o.pop("source", None)
                o["duration"] = ""
            for x in o.values():
                strip(x)
    strip(proj)
    with open(path, "w") as f:
        json.dump(proj, f)
    api.exec(f"root.loadProject({J(path)}); return true;")
    wait_until(lambda: api.eval(f"!!(root.isProjectOpen && {P} && !loadingDialog.visible && {P}.clipsModel.count === 1)") is True, 90, "load")
    api.exec('root.currentWorkspace = "Editing"; root.autosaveEnabled = false; return true;')
    api.exec(f"{P}.setTrackHeight(50); return true;")
    idle(api)


def new_clips(api):
    return [[c["trackId"], round(c["startTime"], 2), round(c["durationSeconds"], 2)] for c in all_clips(api) if c["clipId"] != "x1"]


def main():
    api = C.connect()
    open(HOLD, "w").close()
    unread_project(api)
    check("the file is still being read", api.eval(f"{BIN}.itemStillRead('item_bars.mp4')") is True, {})
    start = bin_point(api, "bars.mp4")

    clear_notice(api)
    got = hover(api, start, "bars.mp4", 5.0, "x1")
    release(api)
    check("not placed, and the user is told why", got[0] is False and new_clips(api) == [] and "still being read" in notice(api),
          {"hover": got, "clips": new_clips(api), "notice": notice(api)})

    clear_notice(api)
    ok = api.exec(f"return {P}.clipboard.placeBinItem({{itemId: 'item_bars.mp4', itemName: 'bars.mp4', itemPath: '', clipKind: '', titleParams: '', duration: ''}});")
    check("not pasted either", ok is False and new_clips(api) == [] and "still being read" in notice(api), {"notice": notice(api)})

    got = hover(api, start, "bars.mp4", 5.0, "x1")
    os.remove(HOLD)
    wait_until(lambda: api.eval(f"{AREA}.showPreview && {AREA}.previewIsValid") is True, 40, "the drag becomes possible")
    check("possible in the middle of the drag once it is read", got[0] is False, {"hover": got})
    release(api)
    check("one clip with the real length, no sound clip", new_clips(api) == [["V1", 5.0, 4.0]], {"clips": new_clips(api)})
    log = open(C.R.APP_LOG, errors="replace").read() if C.R.APP_LOG else ""
    check("the first attempt timed out and was repeated", "- once more later" in log.replace('"', ""), {})
    return finish()


if __name__ == "__main__":
    sys.exit(main())
