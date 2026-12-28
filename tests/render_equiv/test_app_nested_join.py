"""Playing from a plain clip into a nested timeline: the picture goes on, also past
the joins inside the nested timeline (it stopped at the first of them)."""
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import nested_fixture as F  # noqa: E402
import test_app_nested as N  # noqa: E402

R, E, FPS = F.R, F.E, F.FPS


def media(cid, name, start, dur, off=0.0, join="", trk="V1"):
    vid = trk[0] == "V"
    path = os.path.join(R.MEDIA, name) if vid else F.tone("tone440.mov", 440)
    return {"clipId": cid, "trackId": trk, "itemPath": "file://" + path, "startTime": start, "durationSeconds": dur,
            "sourceOffset": off, "hasVideo": vid, "hasAudio": not vid, "effects": "", "hasTransition": bool(join),
            "transitionDuration": 0.8, "transitionType": join}


def play(api, start, seconds):
    """Pictures shown per half second of the clock, from `start` s of the timeline."""
    api.exec(f"{E}.seek({int(start * 1000)}); return true;")
    F.settle(f"{E}.previewSettled()", 15)
    api.exec(f"{E}.setFrameWatch(true); {E}.play(); return true;")
    time.sleep(seconds)                       # the clock is what is measured here
    log = api.eval(f"{E}.frameWatchLog()") or []
    pos = api.eval(f"{E}.position")
    api.exec(f"{E}.pause(); {E}.setFrameWatch(false); return true;")
    F.settle(f"{E}.previewSettled()", 15)
    return log, pos


def main():
    api = F.connect()
    F.load(api, "nested_join")
    for name, inner_join, outer_join in (("cuts", "", ""), ("dissolve inside", "dissolve", ""),
                                         ("dissolves", "dissolve", "dissolve")):
        o = 0.8 if inner_join else 0.0
        inner = [media("i1", "pic.mp4", 0, 2.4, join=inner_join), media("i2", "bars.mp4", 2.4 - o, 2.4 + o, join=inner_join),
                 media("i3", "full.mp4", 4.8 - o, 2.4), media("ia", "", 0, 5.0, trk="A1")]
        at = 2.4 - (0.8 if outer_join else 0)
        clips = [media("c", "bars.mp4", 0, 2.4, join=outer_join), media("ca", "", 0, 2.4, trk="A1", join=outer_join)]
        clips += N.nested(inner, at, 6.4, cid="n")
        N.put(api, clips)
        for frm in (0.0, at + 0.6):
            secs = at + 6.0 - frm
            log, pos = play(api, frm, secs)
            if log and name == "cuts" and frm == 0.0:
                print("ENTRY", log[0], flush=True)
            want = round(secs * FPS)
            slots = sorted({round(x["pts_ns"] * FPS / 1e9) if "pts_ns" in x else i for i, x in enumerate(log)})
            R.check(f"{name}, from {frm:.1f} s: the picture goes on", len(log) >= 0.85 * want,
                    {"shown": len(log), "wanted": want, "position": pos, "gaps": [(a, b) for a, b in zip(slots, slots[1:]) if b - a > 3][:6]})
    print("FAILS", R.fails)
    return 1 if R.fails else 0


if __name__ == "__main__":
    sys.exit(main())
