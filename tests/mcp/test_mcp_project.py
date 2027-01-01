#!/usr/bin/env python3
"""MCP tools: clips by numbers, track lock and name, proxies, the Clip Monitor,
timelines to and from files, and the project file."""
import glob
import json
import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

import mcp_env  # noqa: E402
from mcp_env import Instance, log, relay_cmd, relay_env, wait_until, OUT_DIR, RUN_DIR  # noqa: E402
from mcp_stdio_client import McpStdioClient  # noqa: E402
import audio_fixture  # noqa: E402
import schema_check  # noqa: E402
from read_fixture import _clip, _project, _track  # noqa: E402

FAILS, PASSES, SCHEMAS = [], [0], {}
P = "root.timelinePanelRef"


def check(cond, what):
    if cond:
        PASSES[0] += 1
        log(f"  ok   {what}")
    else:
        FAILS.append(what)
        log(f"  FAIL {what}")
    return cond


def main():
    d = tempfile.mkdtemp(prefix="prj.", dir=RUN_DIR)
    audio_fixture.media(d)
    I = audio_fixture.ITEMS
    # av.mp4 is 4 s long or more; v / s: a linked pair, 1 s into its source
    clips = [_clip(d, I, "v", "V1", "av.mp4", 2.0, 2.0, 1.0, linked="s", group="g"), _clip(d, I, "s", "A1", "av.mp4", 2.0, 2.0, 1.0, linked="v", group="g"),
             _clip(d, I, "w", "V1", "mute.mp4", 6.0, 2.0, 0.0), _clip(d, I, "t", "A1", "tone.wav", 6.0, 2.0, 5.0)]
    prj = os.path.join(d, "prj.gpucs")
    with open(prj, "w") as f:
        json.dump(_project(d, "prj", "25.00", audio_fixture._bin(d, ["tone.wav", "mute.mp4", "av.mp4"]), clips,
                           [_track("V1", "video"), _track("V2", "video"), _track("A1", "audio"), _track("A2", "audio")]), f)
    out = os.path.join(d, "out")
    os.makedirs(out)
    mcp_env.remove_autosaves(d)
    E = Instance("R").start().wait_mcp()
    c = McpStdioClient(relay_cmd("--pid", str(E.pid)), env=relay_env(), stderr_path=os.path.join(OUT_DIR, "mcp_project_relay.stderr.log"))

    def call(name, /, **args):
        r, e, _ = c.call_tool(name, args, timeout=130)
        if not e:
            probs = schema_check.validate(SCHEMAS[name]["outputSchema"], r)
            if probs:
                check(False, f"{name}: result against its schema {probs[:3]}")
        return r, e

    def refused(code, name, /, **args):
        r, e = call(name, **args)
        check(e and r["error"]["code"] == code, f"{name} {args}: {code} ({r.get('error', r)})")
        return r

    def at():
        return {x["clipId"]: (x["trackId"], round(x["startTime"], 3), round(x["durationSeconds"], 3), round(x["sourceOffset"], 3))
                for x in json.loads(E.eval(f"JSON.stringify({P}.clipsArray())"))}

    def done(what, r, e, want):
        now = at()
        check(not e and all(now[k] == v for k, v in want.items()), f"{what} ({r if e else {k: now[k] for k in want}})")

    try:
        c.initialize(name="test-project")
        SCHEMAS.update({t["name"]: t for t in c.list_tools()})
        E.load_project(prj, len(clips))
        E.settle()
        first = at()

        # ---- move
        r, e = call("move_clips", clipIds=["v"], start_s=3)
        done("the linked sound comes along", r, e, {"v": ("V1", 3.0, 2.0, 1.0), "s": ("A1", 3.0, 2.0, 1.0)})
        r, e = call("undo")
        check(not e and at() == first, "one undo step")
        r, e = call("move_clips", clipIds=["v"], start_frame=250, trackId="V2")
        done("another track, the sound on the track of the same number", r, e, {"v": ("V2", 10.0, 2.0, 1.0), "s": ("A2", 10.0, 2.0, 1.0)})
        r, e = call("move_clips", clipIds=["v"], trackId="V1", start_s=2)
        check(not e and at() == first, "and back")
        r, e = call("move_clips", clipIds=["w", "t"], start_s=8)
        done("two clips keep their distance", r, e, {"w": ("V1", 8.0, 2.0, 0.0), "t": ("A1", 8.0, 2.0, 5.0)})
        call("undo")
        r, e = call("move_clips", clipIds=["w"], start_s=6)
        check(not e and r["applied"] is False, "the same place: nothing happens")
        r = refused("invalid_argument", "move_clips", clipIds=["v"], start_s=5)
        check("w" in r["error"]["message"], "the clip in the way is named")
        refused("invalid_argument", "move_clips", clipIds=["w", "v"], start_s=1)
        refused("invalid_argument", "move_clips", clipIds=["v"], trackId="A2")
        refused("invalid_argument", "move_clips", clipIds=["v"])
        refused("not_found", "move_clips", clipIds=["nope"], start_s=1)
        refused("not_found", "move_clips", clipIds=["v"], trackId="V9")
        refused("conflict", "move_clips", clipIds=["v"], start_s=3, expectedRevision=99999)
        check(at() == first, "refusals change nothing")

        # ---- trim
        r, e = call("trim_clip", clipId="v", side="start", at_s=1.4, ripple=False)
        done("start to the left, the linked half too", r, e, {"v": ("V1", 1.4, 2.6, 0.4), "s": ("A1", 1.4, 2.6, 0.4)})
        call("undo")
        r, e = call("trim_clip", clipId="t", side="end", at_s=9, ripple=False)
        done("end to the right", r, e, {"t": ("A1", 6.0, 3.0, 5.0), "w": first["w"]})
        call("undo")
        r, e = call("trim_clip", clipId="v", side="end", at_s=3, ripple=True)
        done("ripple: what is behind follows", r, e, {"v": ("V1", 2.0, 1.0, 1.0), "w": ("V1", 5.0, 2.0, 0.0), "t": ("A1", 5.0, 2.0, 5.0)})
        call("undo")
        r, e = call("trim_clip", clipId="v", side="start", at_s=3, ripple=True)
        done("ripple at the start: the clip keeps its place", r, e, {"v": ("V1", 2.0, 1.0, 2.0), "w": ("V1", 5.0, 2.0, 0.0)})
        call("undo")
        refused("invalid_argument", "trim_clip", clipId="v", side="start", at_s=0.5, ripple=False)    # source begins at 1.0
        refused("invalid_argument", "trim_clip", clipId="t", side="start", at_s=3, ripple=False)      # s is in the way
        refused("invalid_argument", "trim_clip", clipId="v", side="start", at_s=4, ripple=False)      # nothing left
        refused("invalid_argument", "trim_clip", clipId="t", side="end", at_s=60, ripple=False)       # source ends
        refused("invalid_argument", "trim_clip", clipId="t", side="end")
        check(at() == first, "refusals change nothing")

        # ---- clips tied by a transition
        r, e = call("move_clips", clipIds=["w", "t"], start_s=4)
        r2, e2 = call("add_transition", clipId="v", toClipId="w", duration_s=0.4)
        check(not e and not e2, f"a transition between v and w ({r2.get('error', '')})")
        joined = at()

        def cut():
            return [round(x["transitionOriginalStartB"], 3) for x in json.loads(E.eval(f"JSON.stringify({P}.clipsArray())")) if x["clipId"] == "v"][0]
        was = cut()
        refused("invalid_argument", "trim_clip", clipId="v", side="end", at_s=3, ripple=False)
        refused("invalid_argument", "trim_clip", clipId="w", side="start", at_s=5, ripple=False)
        check(at() == joined, "an edge with a transition stays")
        r, e = call("move_clips", clipIds=["w"], start_s=joined["w"][1] + 10)
        now = at()
        check(not e and all(abs(now[k][1] - joined[k][1] - 10) < .001 and now[k][2:] == joined[k][2:] for k in ("v", "s", "w")) and abs(cut() - was - 10) < .001,
              f"both sides, their sound and the cut move together ({joined} -> {now}, {was} -> {cut()})")
        for _ in range(3):
            call("undo")
        check(at() == first, "three undo steps back")

        # ---- tracks
        r, e = call("set_track", trackId="V1", name="Interview")
        name = "(function(){for(var i=0;i<%s.tracksModel.count;i++){var t=%s.tracksModel.get(i);if(t.trackId==='V1')return t.name}})()" % (P, P)
        check(not e and r["applied"] and E.eval(name) == "Interview", "renamed")
        r, e = call("set_track", trackId="V1", locked=True)
        check(not e and E.eval(f"{P}.isTrackLocked('V1')") is True, "locked")
        refused("track_locked", "move_clips", clipIds=["v"], start_s=3)
        refused("track_locked", "trim_clip", clipId="v", side="end", at_s=3)
        r, e = call("set_track", trackId="V1", locked=False)
        check(not e and E.eval(f"{P}.isTrackLocked('V1')") is False and at() == first, "unlocked, nothing moved")
        refused("invalid_argument", "set_track", trackId="V1", locked=True, name="x")

        # ---- the Clip Monitor
        r, e = call("get_clip_monitor")
        check(not e and r.get("empty") is True, f"nothing in it yet ({r})")
        refused("not_found", "set_clip_monitor", binItemId="nope")
        refused("not_found", "set_clip_monitor", position_s=1)
        r, e = call("set_clip_monitor", binItemId=I["av.mp4"], in_s=1, out_s=3, position_s=2)
        check(not e and r["binItemId"] == I["av.mp4"] and r["ready"] and abs(r["in_s"] - 1) < .001 and abs(r["out_s"] - 3) < .001, f"opened, marked ({r})")
        check(wait_until(lambda: abs(call("get_clip_monitor")[0]["position_s"] - 2) < .05, 10, "position") is not False, "at 2 s")
        r, e = call("set_clip_monitor", playing=True)
        wait_until(lambda: call("get_clip_monitor")[0]["position_s"] > 2.2, 15, "it plays")
        r, e = call("set_clip_monitor", playing=False, clearMarks=True)
        wait_until(lambda: call("get_clip_monitor")[0]["playing"] is False, 10, "it stands")
        check("in_s" not in call("get_clip_monitor")[0], "marks away")
        refused("invalid_argument", "set_clip_monitor", in_s=3, out_s=1)
        refused("invalid_argument", "set_clip_monitor", in_s=999)
        E.eval("(function(){root.currentWorkspace='Logging'; return true})()")
        wait_until(lambda: E.eval("!!loggingWorkspaceLoader.item"), 20, "Logging")
        check(call("get_clip_monitor")[0]["logging"].get("empty") is True, "Logging's own monitor: empty")
        E.eval("(function(){loggingWorkspaceLoader.item.openItem('%s', 0, 2); return true})()" % I["av.mp4"])
        wait_until(lambda: abs(call("get_clip_monitor")[0]["logging"].get("position_s", 0) - 2) < .1, 15, "its position")
        r = call("get_clip_monitor")[0]["logging"]
        check(r["binItemId"] == I["av.mp4"] and r["visible"] and not r["playing"] and r["tab"] == "Clip Information" and r["duration_s"] > 2, f"... the file, where it stands ({r})")
        E.eval("(function(){root.currentWorkspace='Editing'; return true})()")

        # ---- the size of the preview
        check(call("get_proxies")[0]["previewScale"] == 1, "full size at first")
        for k, text in ((2, "Half 1:2"), (4, "Quarter 1:4"), (1, "Full 1:1")):
            r, e = call("set_preview_scale", scale=k)
            E.settle()
            pic, e2 = call("preview_frame", time_s=2.5)
            check(not e and r["scale"] == k and call("get_proxies")[0]["previewScale"] == k and not e2 and pic["previewScale"] == k, f"preview at {text} ({r}, {str(pic)[:300]})")
        refused("invalid_argument", "set_preview_scale", scale=3)

        # ---- proxies
        r, e = call("get_proxies")
        check(not e and r["sets"] == [] and r["active"] == "" and any(f["format"] == "h264_intra" for f in r["formats"]), f"no proxies yet ({r})")
        refused("invalid_argument", "manage_proxies", action="create", format="nope", resolution="160x90")
        refused("invalid_argument", "manage_proxies", action="create", format="h264_intra", resolution="small")
        refused("not_found", "manage_proxies", action="switch", variant="1x1@h264_intra")
        refused("invalid_argument", "manage_proxies", action="create", format="h264_intra", resolution="160x90", binItemIds=[I["tone.wav"]])
        refused("not_found", "manage_proxies", action="create", format="h264_intra", resolution="160x90", clipIds=["nope"])
        refused("invalid_argument", "manage_proxies", action="cancel", clipIds=["v"])
        check(call("get_proxies")[0]["sets"] == [], "refusals make no set")
        r, e = call("manage_proxies", action="create", format="h264_intra", resolution="160x90", clipIds=["v", "s"])
        check(not e and r["queuedNow"] == 1, f"only the video of one clip ({r})")
        wait_until(lambda: call("get_proxies")[0]["sets"][0]["ready"] == 1, 60, "one proxy made")
        q = call("get_proxies")[0]["sets"][0]
        made = [os.path.basename(p) for p in glob.glob(os.path.join(d, ".cache", "proxies", "*", "*"))]
        check(q["files"] == 2 and q["queued"] + q["generating"] == 0 and len(made) == 1 and made[0].startswith("av-"), f"and nothing else ({made})")
        r, e = call("manage_proxies", action="regenerate", variant="160x90@h264_intra")
        wait_until(lambda: (lambda s: s["ready"] == 1 and s["queued"] + s["generating"] == 0)(call("get_proxies")[0]["sets"][0]), 60, "one made again")
        check(not e and len(glob.glob(os.path.join(d, ".cache", "proxies", "*", "*"))) == 1, "made again: only that one")
        r, e = call("manage_proxies", action="create", format="h264_intra", resolution="160x90", binItemIds=[I["av.mp4"]])
        check(not e and r["queuedNow"] == 0, "a ready one is not made again")
        r, e = call("manage_proxies", action="create", format="h264_intra", resolution="160x90")
        check(not e and r["queuedNow"] == 1, f"without a list: the ones still missing ({r})")
        wait_until(lambda: call("get_proxies")[0]["sets"][0]["ready"] == 2, 90, "proxies made")
        r, e = call("manage_proxies", action="switch", variant="160x90@h264_intra")
        wait_until(lambda: (lambda q: q["active"] == "160x90@h264_intra" and not q["switching"])(call("get_proxies")[0]), 30, "proxy shown")
        r, e = call("manage_proxies", action="switch", variant="")
        wait_until(lambda: (lambda q: q["active"] == "" and not q["switching"])(call("get_proxies")[0]), 30, "original shown")
        r, e = call("manage_proxies", action="cancel")
        check(not e and r["sets"][0]["ready"] == 2, "made, switched there and back; cancel leaves what is ready")


        files = lambda: {p: os.stat(p).st_mtime_ns for p in glob.glob(os.path.join(d, "**", "proxies", "**", "*.*"), recursive=True, include_hidden=True) if os.path.isfile(p)}   # noqa: E731
        old = files()
        check(len(old) == 2, f"two proxy files ({list(old)})")
        refused("not_found", "manage_proxies", action="delete", variant="1x1@h264_intra")
        refused("invalid_argument", "manage_proxies", action="regenerate")
        call("manage_proxies", action="switch", variant="160x90@h264_intra")
        wait_until(lambda: (lambda q: q["active"] != "" and not q["switching"])(call("get_proxies")[0]), 30, "proxy shown again")
        r, e = call("manage_proxies", action="regenerate", variant="160x90@h264_intra")
        check(not e, f"make them again, while they are shown ({r.get('error', '')})")
        wait_until(lambda: len(files()) == 2 and not set(files().items()) & set(old.items()) and call("get_proxies")[0]["sets"][0]["ready"] == 2, 90, "made again")
        check(call("get_proxies")[0]["active"] == "", "the original is shown")
        r, e = call("manage_proxies", action="switch", variant="160x90@h264_intra")
        wait_until(lambda: (lambda q: q["active"] != "" and not q["switching"])(call("get_proxies")[0]), 30, "proxy shown again")
        r, e = call("manage_proxies", action="delete", variant="160x90@h264_intra")
        wait_until(lambda: call("get_proxies")[0]["sets"] == [] and files() == {}, 30, "set and files gone")
        check(call("get_proxies")[0]["active"] == "" and os.path.isfile(os.path.join(d, "av.mp4")), "deleted; the original media stay")

        # ---- timelines to files and back
        E.settle()
        for ext in ("otio", "fcpxml", "gpucst"):
            p = os.path.join(out, "tl." + ext)
            r, e = call("export_timelines", format=ext, path=p)
            check(not e and os.path.getsize(p) > 200, f"{ext} written ({r})")
            size = os.path.getsize(p)
            refused("conflict", "export_timelines", format=ext, path=p)
            r, e = call("import_timelines", path=p, look=True)
            check(not e and len(r["timelines"]) == 1 and os.path.getsize(p) == size, f"what is in it ({r})")
            n = len(call("list_timelines")[0]["timelines"])
            r, e = call("import_timelines", path=p)
            check(not e and len(r["timelineIds"]) == 1 and len(call("list_timelines")[0]["timelines"]) == n + 1 and r["missingFiles"] == [], f"{ext} read ({r})")
            E.settle()
            check(sorted((x[0][0],) + x[1:] for x in at().values()) == sorted((x[0][0],) + x[1:] for x in first.values()), f"{ext}: the same clips")
        refused("invalid_argument", "export_timelines", format="otio", path=os.path.join(out, "x.txt"))
        refused("invalid_argument", "export_timelines", format="otio", path="x.otio")
        refused("not_found", "export_timelines", format="otio", path=os.path.join(out, "x.otio"), timelineIds=["nope"])
        refused("invalid_argument", "import_timelines", path=os.path.join(out, "none.otio"))
        refused("not_found", "import_timelines", path=os.path.join(out, "tl.otio"), keys=["nope"])

        # ---- the project
        r = refused("conflict", "open_project", path=prj)
        check(r["error"]["details"]["reason"] == "unsaved_changes", "unsaved work is not thrown away")
        refused("conflict", "new_project", folder=out, name="Fresh")
        check(os.listdir(out).count("Fresh") == 0, "... and no folder is made")
        r, e = call("save_project")
        check(not e and r["path"] == prj and r["unsavedChanges"] is False and len(json.load(open(prj))["timelines"]) == 4, f"saved ({r})")
        saved = open(prj).read()
        r, e = call("save_project", asFolder=out, asName="Copy")
        check(not e and os.path.isfile(r["path"]) and r["path"].startswith(os.path.join(out, "Copy") + os.sep) and open(prj).read() == saved, f"saved as another ({r})")
        copy = r["path"]
        refused("invalid_argument", "save_project", asFolder=out, asName="Copy")
        refused("invalid_argument", "save_project", asName="X")
        refused("invalid_argument", "save_project", asFolder=out, asName="../X")
        r, e = call("new_project", folder=out, name="Fresh")
        check(not e and r["ready"] and r["project"] == "Fresh" and at() == {}, f"a new project ({r})")
        fresh = r["path"]
        refused("invalid_argument", "new_project", folder=out, name="Fresh")
        refused("invalid_argument", "new_project", folder=os.path.join(out, "none"), name="Z")
        check(E.eval("newProjectWindow.visible") is False, "the settings window was never shown")
        r, e = call("add_track", type="video")
        r, e = call("open_project", path=copy, saveCurrent=True)
        check(not e and r["ready"] and r["path"] == copy and len(at()) == 4 and os.path.isfile(fresh), f"opened, the other one saved first ({r})")
        refused("not_found", "open_project", path=os.path.join(out, "none.gpucs"))
        refused("invalid_argument", "open_project", path=os.path.join(out, "tl.otio"))
    finally:
        if E.proc.poll() is None:
            E.kill()
    log(f"{PASSES[0]} passed, {len(FAILS)} failed")
    for f in FAILS:
        log(f"FAIL: {f}")
    return 1 if FAILS else 0


if __name__ == "__main__":
    sys.exit(main())
