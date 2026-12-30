#!/usr/bin/env python3
"""The Track Between node: a part of a clip's picture above the tracks over it, in the running app.

  picture  the same as with a second copy of the clip on top that has only that part (Alpha output):
           colour, effect list, speed, fade, transitions, nested timeline, another track in between;
           the export is the preview
  stress   BETWEEN_SECONDS (40) of jumps, playing, stopping, live changes, edits: nothing gets stuck, every
           frame shown is the right one

Run through tests/render_equiv/run_app.sh (RE_TEST_SCRIPT).
"""
import json
import os
import random
import re
import sys
import time

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from clip_common import GcsApi, R, T  # noqa: E402
from test_app_grade_keyframes import OFF, ready  # noqa: E402
from test_app_node_effects import WINDOW, check, pic  # noqa: E402
from gcs_api import settle  # noqa: E402
import test_app_nested as N  # noqa: E402

P, E, J = R.P, R.E, json.dumps
FRAMES = (176, 190, 205, 226, 240)
W = dict(WINDOW, pan=30, tilt=60, size=50, soft1=10)
AWAY = dict(WINDOW, pan=-400, tilt=60, size=5, soft1=0)         # selects nothing
COLOUR = {"id": "n1", "type": "corrector", "enabled": True, "params": {"saturation": 1.6, "gain-master": 1.2}}


def entry(kind, i, params):
    return {"type": kind, "id": i, "enabled": True, "params": params}


def grade(nodes, links=None):
    g = {"type": "grade", "id": "g", "enabled": True, "nodes": nodes}
    if links:
        g["keyLinks"] = links
    return g


def node(over="V2", win=W):
    return {"id": "b", "type": "between", "enabled": True, "params": {"over": over, "windows": [win]}}


def with_node(c, over="V2", fx=(), **kw):
    return dict(c, effects=J([*fx, grade([COLOUR, node(over)])]), **kw)


def plain(c, fx=(), **kw):
    return dict(c, effects=J([*fx, grade([COLOUR])]), **kw)


def copy(c, track="V3", fx=(), win=W, **kw):
    """Only the part, as a clip of its own."""
    cut = {"id": "b", "type": "corrector", "enabled": True, "params": {"windows": [win]}}
    return dict(c, clipId=c["clipId"] + "x", trackId=track, effects=J([*fx, grade([COLOUR, cut], [{"from": "b", "to": "out", "port": 0}])]), **kw)


def cases(base):
    cw, ch = R.W, R.H
    title = {"clipId": "t", "clipKind": "title", "trackId": "V2", "startTime": base["startTime"] + 0.4, "durationSeconds": 2.0, "itemPath": "", "sourceOffset": 0,
             "hasVideo": True, "hasAudio": False, "hasTransition": False, "effects": "",
             "titleParams": J({"text": "BEHIND", "font-desc": "Sans Bold 90", "color": 4294967295, "halignment": 4, "valignment": 4, "xpos": 0.3, "ypos": 0.4})}
    over3 = dict(title, clipId="t3", trackId="V3", titleParams=J({"text": "SECOND", "font-desc": "Sans Bold 60", "color": 4294901760, "halignment": 4, "valignment": 4, "xpos": 0.35, "ypos": 0.5}))
    flip = entry("flip", "f", {"horizontal": True, "vertical": False})
    small = entry("transform", "t", {"fposx": cw / 4, "fposy": ch / 4, "fwidth": cw / 2, "fheight": ch / 2})
    fade = entry("fade", "fd", {"fadeIn": 1.0, "fadeOut": 1.0})
    other = dict(base, clipId="o", startTime=base["startTime"] + 2.0, durationSeconds=2.0)
    first = dict(base, hasTransition=True, transitionDuration=1.0, transitionType="crossfade")
    wipe = dict(first, transitionType="bar-wipe-lr")
    out = {
        "a title in between": ([with_node(base), title], [plain(base), title, copy(base)]),
        "two tracks in between": ([with_node(base, "V3"), title, over3], [plain(base), title, over3, copy(base, "V4")]),
        "one of two tracks in between": ([with_node(base), title, over3], [plain(base), title, copy(base), dict(over3, trackId="V4")]),
        "a Flip": ([with_node(base, fx=[flip]), title], [plain(base, fx=[flip]), title, copy(base, fx=[flip])]),
        "Position and Zoom": ([with_node(base, fx=[small]), title], [plain(base, fx=[small]), title, copy(base, fx=[small])]),
        "a fade": ([with_node(base, fx=[fade]), title], [plain(base, fx=[fade]), title, copy(base, fx=[fade])]),
        "half speed": ([with_node(base, speed=0.5), title], [plain(base, speed=0.5), title, copy(base, speed=0.5)]),
        "faster": ([with_node(base, speed=1.25, sourceOffset=0), title], [plain(base, speed=1.25, sourceOffset=0), title, copy(base, speed=1.25, sourceOffset=0)]),
        "a dissolve, both have it": ([with_node(first), with_node(other), title], [plain(first), plain(other), title, copy(first), copy(other)]),
        "a dissolve, the first has it": ([with_node(first), plain(other), title], [plain(first), plain(other), title, copy(first), copy(other, win=AWAY)]),
        "a dissolve, the second has it": ([plain(first), with_node(other), title], [plain(first), plain(other), title, copy(first, win=AWAY), copy(other)]),
        "a dissolve, two different tracks": ([with_node(first), with_node(other, "V3"), title, over3],
                                             [plain(first), plain(other), title, copy(first), copy(other, win=AWAY), dict(over3, trackId="V4"),
                                              copy(dict(first, clipId="p"), "V5", win=AWAY), copy(dict(other, clipId="q"), "V5")]),
        "a wipe": ([with_node(wipe), with_node(other), title], [plain(wipe), plain(other), title, copy(wipe), copy(other)]),
    }
    inner = [dict(c, startTime=c["startTime"] - base["startTime"]) for c in out["a title in between"][0]]
    inner2 = [dict(c, startTime=c["startTime"] - base["startTime"]) for c in out["a title in between"][1]]
    out["inside a nested timeline"] = tuple([dict(c, startTime=base["startTime"]) for c in N.nested(x, dur=3.0, v="V1", a="")] for x in (inner, inner2))
    return out


def part_picture(api, base):
    ref, cpu = {}, not api.eval(f"{E}.glMode")
    for i, (name, (a, b)) in enumerate(cases(base).items()):
        if os.environ.get("BETWEEN_CASE", "") not in name:
            continue
        N.put(api, b)
        want = N.preview(api, FRAMES, "w")
        N.put(api, a)
        got = N.preview(api, FRAMES, "g")
        # (in CPU mode a dissolve against the empty clip that stands in is rounded in another format)
        N.same(f"as with a second copy: {name}", got, want, limit=8 if cpu and "a dissolve" in name else 3)
        ref[name] = got
        if i == 0:
            N.put(api, [c for c in a if c["clipId"] != "t"])
            alone = N.preview(api, FRAMES, "n")
            N.put(api, [plain(base)])
            N.same("nothing in between: the picture is as without the node", alone, N.preview(api, FRAMES, "n2"), limit=2)
            d = {f: np.abs(pic(alone[f]) - pic(got[f])).max(2) > 40 for f in FRAMES}
            check("the title is seen, but not over the part", all(d[f].mean() > 0.002 for f in (190, 205)), {f: round(float(d[f].mean()), 4) for f in d})
        r, _ = N.render(api, a, 11.0, f"tb{i}")
        N.same(f"render == preview: {name}", got, r, limit=2)
    return ref


def part_stress(api, base):
    """Jumps, playing and edits in any order; at every rest the picture is the right one."""
    c = cases(base)
    lists = [c[n][1 if os.environ.get("BETWEEN_TWIN") else 0] for n in   # (BETWEEN_TWIN: the second copies, to compare the memory)
             ("a title in between", "two tracks in between", "a dissolve, the first has it", "a Flip", "faster", "inside a nested timeline")]
    want = {}
    for i, l in enumerate(lists):
        N.put(api, l)
        want[i] = N.preview(api, FRAMES, "s")
    rnd = random.Random(5)
    secs, begun = float(os.environ.get("BETWEEN_SECONDS", "40")), time.time()
    n = {"jumps": 0, "plays": 0, "lists": 0, "frames": 0, "bursts": 0, "hidden": 0, "reloads": 0, "grades": 0, "renders": 0}
    bad, slow, cur = [], [], 0
    pos = R.log_pos()
    N.put(api, lists[0])
    pid = 0
    for p in os.popen("pgrep -x gpu-cine-studio").read().split():       # the one on this display
        try:
            if f"DISPLAY={os.environ['DISPLAY']}".encode() in open(f"/proc/{p}/environ", "rb").read().split(b"\0"):
                pid = p
        except OSError:
            pass
    rss = lambda: int(open(f"/proc/{pid}/statm").read().split()[1]) * 4096 // 2**20 if pid else 0  # noqa: E731
    mem = [rss()]
    while time.time() - begun < secs:
        k = rnd.random()
        t0 = time.time()
        try:
            if k < 0.2:
                cur = rnd.randrange(len(lists)); n["lists"] += 1
                N.put(api, lists[cur])
            elif k < 0.45:              # many jumps, none waited for
                n["bursts"] += 1
                for _ in range(rnd.randrange(3, 15)):
                    api.exec(f"{E}.seek({rnd.randrange(6900, 10000)}); return true;"); n["jumps"] += 1
            elif k < 0.7:
                n["plays"] += 1
                api.exec(f"{E}.play(); return true;"); time.sleep(rnd.random() * 0.8)
                if rnd.random() < 0.5:
                    api.exec(f"{E}.seek({rnd.randrange(6900, 9000)}); return true;"); n["jumps"] += 1
                    time.sleep(rnd.random() * 0.3)
                api.exec(f"{E}.pause(); return true;")
            elif k < 0.76:
                n["hidden"] += 1
                for h in ("true", "false"):
                    api.exec(f"{E}.setTrackVideoHidden('V1', {h}); return true;"); time.sleep(rnd.random() * 0.4)
            elif k < 0.80:
                n["reloads"] += 1
                api.exec(f"{E}.reloadAssets(); return true;")
            elif k < 0.92:              # the colour changes on the living clip, and back
                n["grades"] += 1
                for m in (0.3, 0.8, None):
                    l = lists[cur] if m is None else [dict(c, effects=c["effects"].replace('"gain-master": 1.2', f'"gain-master": {m}')) for c in lists[cur]]
                    api.exec(f"{E}.setClips({J(l)}); return true;"); time.sleep(rnd.random() * 0.2)
            elif k < 0.94:
                n["renders"] += 1
                got, _ = N.render(api, lists[cur], 11.0, "st")
                bad += [["render", cur, f] for f in FRAMES if np.abs(got[f].astype(np.int16) - want[cur][f]).max() > 2]
            settle(f"{E}.previewSettled()", 15)
            f = rnd.choice(FRAMES)
            got = N.preview(api, (f,), "s")[f]
            n["frames"] += 1
            d = int(np.abs(got.astype(np.int16) - want[cur][f]).max())
            if d > 2:
                bad.append([cur, f, d])
        except Exception as e:  # noqa: BLE001
            bad.append([cur, "stuck", repr(e)[:160]])
            if len(bad) > 5:
                break
        slow.append(round(time.time() - t0, 2))
        mem.append(rss())
    log = R.log_tail_since(pos)
    miss = sorted(set(re.findall(r"gcccutsrc[^\n]*|ASYNC TIMEOUT[^\n]*", log)))[:4]
    check("jumps, playing and edits: always the right picture", not bad and not miss, {**n, "slowest_s": max(slow), "MB": [mem[0], mem[len(mem) // 2], mem[-1]], "bad": bad[:6], "log": miss})


def main():
    api = GcsApi(timeout=90)
    R.wait_until(lambda: api.eval(f"!!(editingWorkspaceLoader.item && {P})") is True, 60, "workspace")

    def edit(text):
        d = json.loads(text)
        for c in d["timelines"]["items"][0]["state"]["clips"]:
            if c["clipId"] in ("c3", "c4"):
                c.update(sourceOffset=OFF, durationSeconds=3.0, effects="")
        return json.dumps(d)
    T.load_fixture(api, "track_between", edit)
    ready(api)
    base = [c for c in api.eval(f"{P}.clipsArray()") if c["clipId"] == "c3"][0]
    print("base", base, flush=True)
    parts = os.environ.get("BETWEEN_PART", "picture,stress").split(",")
    if "picture" in parts:
        part_picture(api, base)
    if "stress" in parts:
        part_stress(api, base)
    print("PASS" if not R.fails else "FAIL: " + ", ".join(R.fails), flush=True)
    return 0 if not R.fails else 1


if __name__ == "__main__":
    sys.exit(main())
