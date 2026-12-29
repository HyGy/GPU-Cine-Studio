#!/usr/bin/env python3
"""Pausing playback: the picture and the playhead stop, neither of them steps back, and the
playhead is on the frame that is seen (Editing and Colour workspace, short and longer plays).

Run through tests/render_equiv/run_app.sh (RE_TEST_SCRIPT).
"""
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from clip_common import GcsApi, R, T  # noqa: E402
from test_app_grade_keyframes import ready, seek  # noqa: E402

check, wait_until, P, E = R.check, R.wait_until, R.P, R.E
FRAME = 40.0        # ms, 25 fps
PLAYS = (0.35, 0.6, 1.0, 1.7)


def main():
    api = GcsApi(timeout=90)
    wait_until(lambda: api.eval(f"!!(editingWorkspaceLoader.item && {P})") is True, 60, "workspace")
    T.load_fixture(api, "pause_pos", lambda text: text)
    ready(api)
    api.exec("""var p = Qt.createQmlObject('import QtQuick; Item { objectName: "pauseProbe"; property var log: []; property var eng: null; '
        + 'Connections { target: eng; function onPositionChanged() { log.push([eng.position, eng.playing]) } } }', root.contentItem);
        p.eng = """ + E + "; return true;")
    probe = "(function(){var c=root.contentItem.children; for(var i=0;i<c.length;i++) if(c[i].objectName==='pauseProbe') return c[i]})()"
    for ws in ("Editing", "Colour"):
        api.exec(f"{P}.selectOnly('c3'); root.currentWorkspace = '{ws}'; return true;")
        ready(api)
        rows = []
        for secs in PLAYS:
            seek(api, 7.32)
            api.exec(f"{probe}.log = []; {E}.setFrameWatch(true); {E}.play(); return true;")
            time.sleep(secs)
            api.exec(f"{E}.pause(); return true;")
            ready(api)
            pos = api.eval(f"{probe}.log")
            pts = [f["pts"] / 1e6 for f in api.eval(f"{E}.frameWatchLog()") if "pts" in f]
            end, seen = api.eval(f"{E}.position"), api.eval(f"{E}.lastCanvasPtsNs()") / 1e6
            api.exec(f"{E}.setFrameWatch(false); return true;")
            top = max([p for p, playing in pos if playing] or [0])
            rows.append({"played_s": secs, "playhead": end, "picture": round(seen, 1), "playhead_back": top - end,
                         "picture_back": round(max(pts) - seen, 1), "frames": len(pts)})
            print("  ", ws, rows[-1], flush=True)
        check(f"{ws}: it did play", all(r["frames"] > 3 for r in rows), {"rows": rows})
        check(f"{ws}: the picture never steps back", all(r["picture_back"] < 1 for r in rows), {"ms": [r["picture_back"] for r in rows]})
        check(f"{ws}: the playhead is on the frame that is seen", all(-1 <= r["playhead"] - r["picture"] < FRAME for r in rows),
              {"ms": [round(r["playhead"] - r["picture"], 1) for r in rows]})
        check(f"{ws}: the playhead does not step back (one frame at most)", all(r["playhead_back"] <= FRAME for r in rows), {"ms": [r["playhead_back"] for r in rows]})
    print("PASS" if not R.fails else "FAIL: " + ", ".join(R.fails), flush=True)
    return 0 if not R.fails else 1


if __name__ == "__main__":
    sys.exit(main())
