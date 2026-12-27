#!/usr/bin/env python3
"""The magnet of a drop on the timeline: an edge close to a neighbour's goes
onto it (real mouse drags out of the Project Bin).

Run through tests/render_equiv/run_app.sh (RE_TEST_SCRIPT).
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from clip_common import *  # noqa: F401,F403,E402
import clip_common as C  # noqa: E402
import test_app_timelines as T  # noqa: E402
from test_app_push import bin_point, hover, release, starts  # noqa: E402


def check_magnet(api):
    """An edge close to a neighbour goes onto it, on both sides, Push on or off."""
    load(api, "magnet", [T.clip("x1", "V1", "pic.mp4", 0.0, 2.0), T.clip("x2", "V1", "pic.mp4", 12.0, 2.0)])
    api.exec(f"{P}.setTrackHeight(50); return true;")
    idle(api)
    base, pps = state(api), api.eval(f"{P}.pixelsPerSecond")
    start = bin_point(api, "bars.mp4")      # 4 s
    for push in ("false", "true"):
        api.exec(f"{P}.setPushEnabled({push}); return true;")
        for what, at, want in (("start near the left clip's end", 2 + 6 / pps, 2.0),
                               ("start a little over it", 2 - 6 / pps, 2.0),
                               ("end near the right clip's start", 8 - 6 / pps, 8.0),
                               ("end a little over it", 8 + 6 / pps, 8.0),
                               ("far from both", 5.0, None)):
            got = hover(api, start, "bars.mp4", at, "x1")
            release(api)
            new = [c["startTime"] for c in all_clips(api) if c["clipId"].startswith("clip_")]
            kept = {k: v for k, v in starts(api).items() if k in ("x1", "x2")} == {"x1": 0.0, "x2": 12.0}
            good = len(new) == 1 and kept and got[0] is True and (
                abs(new[0] - want) < 1e-6 if want is not None else abs(new[0] - at) <= 2 / pps + 0.04)
            check(f"magnet, Push {push}: {what}", good, {"hover": got, "new": new, "at": at})
            call(api, "undo()")
            idle(api)
            if state(api) != base:
                check("undo", False, {})
    api.exec(f"{P}.setPushEnabled(false); return true;")

    # Thrown in: one move onto the timeline, let go at once. It lands where it was
    # let go, not where the drag before was.
    hover(api, start, "bars.mp4", 4.0, "x1")
    x, y = hover.pointer
    release(api)
    call(api, "undo()")
    idle(api)
    xdo("mousemove", "--sync", start[0], start[1])
    xdo("mousedown", 1)
    xdo("mousemove", "--sync", start[0] + 12, start[1])
    settle()
    xdo("mousemove", x + int(2 * pps), y, "mouseup", 1)
    idle(api)
    new = [c["startTime"] for c in all_clips(api) if c["clipId"].startswith("clip_")]
    check("one quick move and drop: at the place of this drag", len(new) == 1 and abs(new[0] - 6.0) <= 2 / pps + 0.04, {"new": new})


def main():
    api = C.connect()
    check_magnet(api)
    return finish()


if __name__ == "__main__":
    sys.exit(main())
