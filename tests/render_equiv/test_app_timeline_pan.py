#!/usr/bin/env python3
"""Grab-and-drag scrolling of the timeline, with real mouse events. Run
through run_app.sh:  RE_TEST_SCRIPT=$PWD/tests/render_equiv/test_app_timeline_pan.py \
    tests/render_equiv/run_app.sh pan

Empty space: left drag scrolls (and throws on a quick release), also over the
track area below the tracks. On a clip: left drag moves the clip and does not
scroll, middle drag scrolls and leaves the clip alone. Trim handles and a
plain click keep working. During playback the view stays where it was dragged.
"""
import json
import os
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, ".."))
import test_app_overlay as T  # noqa: E402
from gcs_api import settle  # noqa: E402
import common_project  # noqa: E402

P, E = T.P, T.E
FIND = ("function fl(it){ if(it.panning!==undefined && it.contentX!==undefined) return it;"
        " for(var i=0;i<it.children.length;i++){var r=fl(it.children[i]); if(r) return r} return null }"
        f" var f=fl({P}); ")


def xd(*a):
    subprocess.run(["xdotool", *map(str, a)], check=True)


def main():
    png = os.path.join(T.WORK, "ov.png")
    T.write_png(png, 40, 24, True)
    path, n = T.make_project(os.path.join(T.WORK, "proj"), {"a": png, "b": png, "c": png})
    proj = json.load(open(path))
    tracks = common_project.active_state(proj)["tracks"]
    tracks += [dict(tracks[-1], trackId=f"A{i}") for i in (2, 3, 4)]   # more than fit: vertical scrolling
    proj["projectSettings"]["audioTracks"] = 4
    json.dump(common_project.to_timelines(proj), open(path, "w"))
    api = T.GcsApi(timeout=60)
    T.load(api, path, n)
    js = lambda body: api.exec(FIND + body)
    cx = lambda: js("return f.contentX")
    clips = lambda: api.exec(f"var r=[]; var m={P}.clipsModel; for(var i=0;i<m.count;i++){{var c=m.get(i);"
                             " r.push([c.startTime,c.durationSeconds])} return JSON.stringify(r)")
    js(f"{P}.pixelsPerSecond = 40; f.contentX = 0; return 1")
    settle()
    g = json.loads(js("var a=f.mapToGlobal(0,0); return JSON.stringify([a.x,a.y,f.width,f.height])"))
    start = json.loads(clips())
    end_x = max(s + d for s, d in start) * 40
    print("geometry", g, "clips", start, flush=True)
    pt = lambda x, y: (int(g[0] + x), int(g[1] + y))

    def drag(x0, y0, dx, button=1, hold=0.3, steps=12, delay=0.02, dy=0):
        xd("mousemove", *pt(x0, y0)); settle()
        xd("mousedown", button)
        for i in range(1, steps + 1):
            xd("mousemove", *pt(x0 + dx * i / steps, y0 + dy * i / steps)); time.sleep(delay)
        time.sleep(hold)
        xd("mouseup", button)
        settle()

    w = g[2]
    # empty space: right of the clips on V1, or below the tracks
    js("f.contentX = 300; return 1"); settle()
    drag(w * 0.7, 122 + 20 if g[3] > 150 else 70, -200)
    T.check("empty space: left drag scrolls 1:1", abs(cx() - 500) <= 2, {"contentX": cx()})
    drag(w * 0.4, 90, 2000)
    T.check("stops at the start", cx() == 0, {"contentX": cx()})
    js("f.contentX = 300; return 1"); settle()
    drag(w * 0.8, 90, -200, hold=0, steps=6, delay=0.01)
    a = cx(); settle(); b = cx()
    T.check("quick release throws the view on", b > 520, {"after": a, "later": b})
    T.check("no clip changed", json.loads(clips()) == start)

    # over a clip
    js("f.contentX = 0; return 1"); settle()
    drag(60, 30, -40, button=2)
    T.check("middle drag over a clip scrolls", abs(cx() - 40) <= 2, {"contentX": cx()})
    T.check("middle drag leaves the clips", json.loads(clips()) == start)
    js("f.contentX = 0; return 1"); settle()
    last = start[-1]
    mid = (last[0] + last[1] / 2) * 40
    T.check("last clip is on screen", mid + 80 < w, {"x": mid})
    drag(mid, 30, 80)
    now = json.loads(clips())
    T.check("left drag on a clip moves it", abs(now[-1][0] - last[0] - 2.0) < 0.3, {"start": now[-1][0], "was": last[0]})
    T.check("and does not scroll", cx() == 0, {"contentX": cx()})
    x_end = (now[-1][0] + now[-1][1]) * 40
    drag(x_end - 3, 30, -40)
    now2 = json.loads(clips())
    T.check("trim handle works", now2[-1][1] < now[-1][1] - 0.5 and cx() == 0, {"before": now[-1], "after": now2[-1]})

    # clip dragged to the edge: the view scrolls, the clip stays under the pointer
    c_x = (now2[-1][0] + now2[-1][1] / 2) * 40
    drag(c_x, 30, w - 20 - c_x, hold=1.0)
    end = json.loads(clips())[-1]
    view_x = (end[0] + end[1] / 2) * 40 - cx()
    T.check("edge scroll keeps the clip under the pointer", cx() > 200 and abs(view_x - (w - 20)) < 60,
            {"contentX": cx(), "clip in view": view_x, "pointer": w - 20})
    # a clip wider than the view: no scrolling while the pointer is inside
    js(f"{P}.pixelsPerSecond = 400; return 1"); settle()
    js("f.contentX = %d; return 1" % int(end[0] * 400 - 600)); settle()
    v = cx()
    drag(700, 30, 100, hold=1.0)
    moved = json.loads(clips())[-1]
    T.check("wide clip: moved by the drag only", cx() == v and abs(moved[0] - end[0] - 0.25) < 0.05,
            {"moved_s": moved[0] - end[0], "scrolled": cx() - v})
    js(f"{P}.pixelsPerSecond = 40; return 1"); settle()

    # playback: the view stays where the user dragged it
    js("f.contentX = 0; return 1")
    api.exec(f"{E}.seek(1000); return true;"); T.idle(api)
    api.exec(f"{E}.play(); return true;"); api.wait_for(f"{E}.position > 1300")
    drag(w * 0.8, 90, -500)
    a = cx(); api.wait_for(f"{E}.position > {api.eval(E + '.position') + 1500}"); b = cx()
    T.check("playing: view not pulled back", a > 400 and abs(a - b) <= 2, {"after": a, "later": b,
            "playing": api.eval(f"{E}.playing")})
    api.exec(f"{E}.pause(); return true;"); T.idle(api)
    api.exec(f"{E}.seek(2000); return true;"); T.idle(api); settle()
    T.check("a seek brings the playhead back into view", cx() < 80, {"contentX": cx()})

    # vertical: the headers go along with their tracks
    js("f.contentX = 0; f.contentY = 0; return 1"); settle()
    drag(w * 0.8, 140, 0, dy=-60)
    hdr = ("function hl(it){ for(var i=0;i<it.children.length;i++){var c=it.children[i];"
           " if(c!==f && c.width===150 && c.contentY!==undefined) return c; var r=hl(c); if(r) return r} return null }"
           f" return hl({P}).contentY")
    cy = js("return f.contentY")
    T.check("vertical drag scrolls tracks and headers", abs(cy - 60) <= 2 and js(hdr) == cy, {"tracks": cy, "headers": js(hdr)})
    js("f.contentX = 300; f.contentY = 0; return 1"); settle()
    drag(w * 0.8, 140, -25, dy=-60)
    T.check("diagonal, mostly vertical: vertical only", cx() == 300 and abs(js("return f.contentY") - 60) <= 2, {"x": cx()})
    js("f.contentY = 0; return 1")
    drag(w * 0.8, 140, -200, dy=-60)
    T.check("diagonal, mostly horizontal: horizontal only", abs(cx() - 500) <= 2 and js("return f.contentY") == 0, {"x": cx()})
    print(json.dumps({"failed": T.fails}))
    return 1 if T.fails else 0


if __name__ == "__main__":
    sys.exit(main())
