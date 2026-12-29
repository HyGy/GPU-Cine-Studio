#!/usr/bin/env python3
"""Files and folders of the Project Bin dragged into another folder with the mouse.

  1  a file onto a folder (the folder is lit while over it), onto a file inside a folder
     (that folder takes it), onto the empty place under the list (top level)
  2  a folder into another one, not into itself or one of its own
  3  ids stay: the clips on the timeline keep their source; a file still goes to the timeline
  4  every move is an undo step: back to its folder and place, and there again

Run through run_app.sh, see tests/manifest.py ("bin-drag").
"""
import json
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from test_app_virtual_clips import C, P, R, T, WS, GcsApi, check, row_rect, settle, wait_until  # noqa: E402

M = "Backend.projectBinModel"


def folder(api, item):
    return api.eval(f"{M}.parentFolderId({json.dumps(item)})")


def middle(api, item):
    x, y, w, h = row_rect(api, item)
    return x + 120, y + h / 2


def drag_onto(api, item, target, hold=None):
    x0, y0 = middle(api, item)
    x1, y1 = middle(api, target) if isinstance(target, str) else target
    C.drag(api, x0, y0, x1, y1, hold=hold)
    settle()


def main():
    api, t_end = None, time.time() + 90
    while api is None:
        try:
            api = GcsApi(timeout=90)
        except (FileNotFoundError, ConnectionRefusedError):
            if time.time() > t_end:
                raise
            time.sleep(0.5)
    wait_until(lambda: api.eval(f"!!({WS} && {P})") is True, 60, "workspace")
    T.load_fixture(api, "drag")
    sources = api.eval(f"(function(){{var o=[];for(var i=0;i<{P}.clipsModel.count;i++)o.push({P}.sourceItemOf({P}.clipsModel.get(i).clipId));return o}})()")
    a, b = api.exec(f"var a={M}.addFolder('A'), b={M}.addFolder('B'); return [a,b];")
    # (into a closed folder, not by the mouse: there must be room under the list)
    api.exec(f"{M}.moveItems(['item_rot.mp4', 'item_pic_a.mp4'], {M}.addFolder('C')); return true;")
    settle()

    start = api.eval(f"(function(){{var o=[];(function w(l,p){{l.forEach(function(x){{o.push(p+x.id);w(x.children||[],p+x.id+'/')}})}})(JSON.parse({M}.toJson()),'');return o}})()")
    lit = []
    panel = "(function(){function G(o){if(!o)return null;if(o.dropAt&&o.endDrop)return o;var c=o.children||[];for(var i=0;i<c.length;i++){var r=G(c[i]);if(r)return r}return null} return G(" + WS + ")})()"
    drag_onto(api, "item_pic.mp4", a, hold=lambda: lit.append(api.eval(panel + ".dropRowId")))
    check("a file onto a folder", folder(api, "item_pic.mp4") == a and lit == [a], {"lit": lit, "in": folder(api, "item_pic.mp4")})
    check("nothing stays lit", api.eval(panel + ".dropRowId") == "", {})
    api.exec(f"Backend.setItemExpanded('editing', {json.dumps(a)}, true); return true;")
    settle()
    drag_onto(api, "item_bars.mp4", "item_pic.mp4")
    check("a file onto a file in a folder", folder(api, "item_bars.mp4") == a, {"in": folder(api, "item_bars.mp4")})
    drag_onto(api, b, a)
    check("a folder into a folder", folder(api, b) == a, {"in": folder(api, b)})
    drag_onto(api, a, b)
    check("not into one of its own", folder(api, a) == "" and folder(api, b) == a, {"a": folder(api, a), "b": folder(api, b)})
    x, y, w, h = api.eval("(function(){var p=" + panel + ", q=p.mapToGlobal(0,0); return [q.x,q.y,p.width,p.height]})()")
    drag_onto(api, "item_bars.mp4", (x + w / 2, y + h - 40))
    check("onto the empty place: the top level", folder(api, "item_bars.mp4") == "", {"in": folder(api, "item_bars.mp4")})
    now = api.eval(f"(function(){{var o=[];for(var i=0;i<{P}.clipsModel.count;i++)o.push({P}.sourceItemOf({P}.clipsModel.get(i).clipId));return o}})()")
    check("the clips keep their sources", now == sources and "" not in now, {"sources": now})

    # ---- undo / redo: each state of the bin again, without touching the clips
    def bin_now():
        return api.eval(f"(function(){{var o=[];(function w(l,p){{l.forEach(function(x){{o.push(p+x.id);w(x.children||[],p+x.id+'/')}})}})(JSON.parse({M}.toJson()),'');return o}})()")
    end, rev = bin_now(), api.eval(f"{P}.undoHistory.undoLabel")
    clips = api.eval(f"{P}.serializeTimelineState()")
    check("the step is named", rev == "Move item_bars.mp4 to the top of the Project Bin" or rev.startswith("Move "), {"label": rev})
    states = [end]
    for _ in range(4):
        api.exec(f"{P}.undo(); return true;")
        states.append(bin_now())
    check("four moves undone", states[4] == start and len(set(map(str, states))) == 5, {"start": start, "states": states})
    check("the timeline stays", api.eval(f"{P}.serializeTimelineState()") == clips, {})
    back = []
    for _ in range(4):
        api.exec(f"{P}.redo(); return true;")
        back.append(bin_now())
    check("and done again", back == states[3::-1], {"back": back})
    api.exec(f"{P}.stepHistory(-3); return true;")
    check("three at once", bin_now() == states[3], {})
    api.exec(f"{M}.removeItem('item_pic.mp4'); {P}.stepHistory(-1); return true;")
    check("an item that is gone does not stop it", api.eval(f"{P}.undoHistory.redoCount") == 4 and "no longer there" in api.eval(f"{P}.lastNotice"), {"notice": api.eval(f"{P}.lastNotice")})

    n = api.eval(f"{P}.clipsModel.count")
    r = api.eval("(function(){var p=" + P + ".mapToGlobal(0,0); return [p.x,p.y," + P + ".width," + P + ".height]})()")
    drag_onto(api, "item_full.mp4", (r[0] + r[2] - 120, r[1] + 190))
    wait_until(lambda: api.eval(f"{P}.clipsModel.count") > n, 10, "a clip")
    check("a file still goes to the timeline", folder(api, "item_full.mp4") == "", {"clips": api.eval(f"{P}.clipsModel.count")})
    print("\nRESULT:", "PASS" if not R.fails else "FAIL " + ", ".join(R.fails))
    return 1 if R.fails else 0


if __name__ == "__main__":
    sys.exit(main())
