#!/usr/bin/env python3
"""Subtitle tracks on the timeline: made from the transcripts, edited with the
mouse, updated after a cut, undone, saved, shown on the Project Monitor."""
import json
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import test_app_clip_monitor as C  # noqa: E402
import numpy as np  # noqa: E402
import test_app_render_range as RR  # noqa: E402
from test_app_transcript import FILE, J, P, R, T, GcsApi, check, clips, find, mode, playhead, rect, settle, snap, undo, wait_until, xd  # noqa: E402

E = T.E if hasattr(T, "E") else P + ".timelineEngine"
S = P + ".subtitles"
MON = "editingWorkspaceLoader.item.projectMonitor"
PAUSE = [0.3, 0.2, 2.4, 0.3, 4.2, 0.2]


def said():
    """What speech_stub.py says about the 40 s file."""
    import re
    src = open(os.path.join(HERE, "speech_stub.py")).read()
    sentences = eval(re.search(r"SENTENCES = (\[.*?\])\n\n", src, re.S).group(1))  # our own file
    out, t, i = [], 0.6, 0
    while t < 38:
        s = sentences[i % len(sentences)]
        d = min(40 - t, 0.8 + len(s) * 0.055)
        out.append((t, t + d, s))
        t += d + PAUSE[i % 6]
        i += 1
    return out


def tracks(api):
    return api.eval(S + ".records()")


def lines(api, i=0):
    return [(round(x["s"], 3), round(x["e"], 3), x["text"]) for x in tracks(api)[i]["lines"]]


def box(api, name):
    return rect(api, P, name)


def drag(x0, y0, x1, y1):
    xd("mousemove", "--sync", int(x0), int(y0)); xd("mousedown", 1)
    for k in range(1, 9):
        xd("mousemove", "--sync", int(x0 + (x1 - x0) * k / 8), int(y0 + (y1 - y0) * k / 8))
    xd("mouseup", 1)
    settle()


def shown(api):
    return find(api, MON, "projectMonitorSubtitles", "[o.visible, o.text]")


def check_render(api):
    """S2 (2 rows at the top, 4 - 6 s) in a render of 3 - 6 s: in the picture, as a file, or not at all."""
    api.exec("root.currentWorkspace = 'Render'; return true;"); settle()
    ws = "root.contentItem"
    os.makedirs(RR.OUT, exist_ok=True)
    wait_until(lambda: api.eval(f"!!{RR.RS}") is True, 60, "render workspace")
    api.eval(f"{RR.RS}.selectCpuEncoderForTests()")
    api.exec(f"{RR.RS}.setBitrateForTests(50); return true;"); settle()
    check("Render has the choice; nothing is burnt in unasked", find(api, ws, "renderSubtitleCombo", "[o.visible, o.displayText]") == [True, "None"]
          and api.eval(RR.RS + ".subtitleTrack.id") == "S2", {})
    first, last, n = 75, 149, 75
    plain, st0 = RR.export(api, "sub_none", (first, last))
    api.exec(RR.RS + ".subtitleChoice = 'burn'; return true;"); settle()
    snap("subtitles_render.png")
    burnt, st1 = RR.export(api, "sub_burn", (first, last))
    a, b = RR.video(plain, R.W, R.H), RR.video(burnt, R.W, R.H)
    diff = np.abs(a - b).max(axis=3) if a.shape == b.shape else np.zeros((n, 1, 1))
    per = [int((d > 60).sum()) for d in diff]
    check("burnt in: only while the line is shown, to the frame", st0[0] == st1[0] == "Finished" and len(a) == len(b) == n
          and max(per[:25]) == 0 and min(per[25:]) > 200, {"jobs": [st0, st1], "frames": [len(a), len(b)], "changed": per[20:30], "last": per[-3:]})
    ys, xs = np.where(diff[40] > 60)
    want = find(api, MON, "projectMonitorSubtitles", "[o.box.x / o.width, o.box.y / o.height, (o.box.x + o.box.width) / o.width, (o.box.y + o.box.height) / o.height]")
    got = [xs.min() / R.W, ys.min() / R.H, (xs.max() + 1) / R.W, (ys.max() + 1) / R.H] if len(xs) else [0, 0, 0, 0]
    check("... at the place and in the size the monitor shows", all(abs(g - w) < 0.02 for g, w in zip(got, want)), {"monitor": want, "video": got})
    api.exec(RR.RS + ".subtitleChoice = 'srt'; return true;")
    f, st = RR.export(api, "sub_file", (first, last))
    srt = f[:-4] + ".srt"
    text = open(srt).read() if os.path.exists(srt) else ""
    c = RR.video(f, R.W, R.H)
    check("a file beside the video, its times begin with the video; the picture is clean", text == "1\n00:00:01,000 --> 00:00:03,000\nKét\nsor\n\n"
          and np.abs(a - c).max() < 60, {"srt": text, "job": st})
    api.exec(f"{RR.RS}.setOutputForTests({J(RR.OUT)}, 'sub_new.mp4'); return true;")
    os.rename(srt, os.path.join(RR.OUT, "sub_new.srt"))
    api.exec(f"{RR.RS}.startRenderCheckingOverwrite({J(os.path.join(RR.OUT, 'sub_new.mp4'))}); return true;"); settle()
    check("an .srt that is there already is asked about", api.eval(f"[{RR.RS}.overwriteDialog.visible, {RR.RS}.overwriteDialog.alsoSrt]") == [True, True], {})
    api.exec(f"{RR.RS}.overwriteDialog.visible = false; {RR.RS}.subtitleChoice = 'none'; {RR.RS}.rangeOn = false; root.currentWorkspace = 'Editing'; return true;"); settle()


def tool_state(api):
    return api.eval(f"JSON.parse({P}.serializeTimelineState())")


def main():
    api = GcsApi(timeout=90)
    wait_until(lambda: api.eval(f"!!(editingWorkspaceLoader.item && {P})") is True, 60, "workspace")
    path, _, _ = T.load_fixture(api, "sub")
    import subprocess
    subprocess.run(["ffmpeg", "-v", "error", "-y", "-f", "lavfi", "-i", "testsrc2=size=640x360:rate=25:duration=40", "-f", "lavfi", "-i", "sine=300:duration=40",
                    "-af", "volume=0.01", "-c:v", "libx264", "-preset", "ultrafast", "-g", "25", "-pix_fmt", "yuv420p", "-c:a", "aac", FILE], check=True)
    api.exec(f"Backend.projectBinModel.addFile({J(FILE)}); return true;")
    wait_until(lambda: api.eval(f"Backend.projectBinModel.itemIdForPath({J(FILE)})") != "", 30, "import")
    item = api.eval(f"Backend.projectBinModel.itemIdForPath({J(FILE)})")
    wait_until(lambda: "25" in str(api.eval(f"Backend.projectBinModel.getItemMetadata({J(item)}).frameRate")), 60, "metadata")
    fps = api.eval(P + ".projectFps()")
    fr = lambda t: round(round(t * fps) / fps, 3)  # noqa: E731
    api.exec(f"Speech.setForTests({J(os.path.join(HERE, 'speech_stub.py'))}); root.transcripts.testing = true; return true;")
    check("a timeline has no subtitle track and its state does not mention one", tracks(api) == [] and "subtitles" not in tool_state(api)
          and find(api, P, "subtitleTracks", "o.visible") is False, {})
    # the file from 0 s at 12 s of the timeline
    ids = api.exec(f"var r = {P}.placeBinClip({{sourceItemId: {J(item)}, itemName: 'talk.mp4', itemPath: {J(FILE)}, videoTrackId: 'V1', audioTrackId: 'A1',"
                   f" startTime: 12, durationSeconds: 20, sourceOffset: 0}}); {P}.updateTimelineEngine(); return r;")
    settle()
    v, a = ids["videoClipId"], ids["audioClipId"]
    api.exec(f"{S}.createFromMenu(); return true;"); settle()
    check("without a transcript: said, nothing is made", tracks(api) == [] and "transcript" in api.eval(P + ".lastNotice"), {"notice": api.eval(P + ".lastNotice")})
    mode("")
    api.exec(f"root.transcripts.transcribe({J(FILE)}); return true;")
    wait_until(lambda: api.eval(f"!!root.transcripts.of({J(FILE)}) && Speech.running === ''") is True, 30, "transcript"); settle()

    # --- made from the transcript
    clips_before = api.eval(P + ".serializeTimelineState()")
    api.exec("root.timelinePanelRef.subtitles.createFromMenu(); return true;"); settle()
    want = [(fr(12 + s), fr(12 + min(e, 20)), t) for s, e, t in said() if s < 20 and (min(e, 20) - s) >= (e - s) / 2]
    got = lines(api)
    # (a long sentence is cut in two)
    joined = []
    for s, e, t in got:
        if joined and abs(joined[-1][1] - s) < 1e-3 and any(w[2].startswith(joined[-1][2] + " " + t) for w in want):
            joined[-1] = (joined[-1][0], e, joined[-1][2] + " " + t)
        else:
            joined.append((s, e, t))
    check("the lines are where the words are heard", joined == want, {"got": got, "want": want})
    check("no line is longer than two rows of text", all(len(x[2]) <= 84 for x in got), {})
    playhead(api, want[0][0] + 0.5)
    check("the Project Monitor shows the line at the playhead", shown(api) == [True, want[0][2]], {"shown": shown(api)})
    api.exec(P + ".zoomToFit(); return true;"); settle()
    snap("subtitles_track.png")
    playhead(api, want[2][1] + 1)
    check("... and nothing in a silence", shown(api)[0] is False, {"shown": shown(api)})

    # --- undo without touching the clips
    commits = api.eval(E + ".commitStats().issued") if api.eval(f"'issued' in {E}.commitStats()") else None
    undo(api)
    check("undo takes the track away, the timeline is the same as before", api.eval(P + ".serializeTimelineState()") == clips_before, {})
    api.exec(P + ".redo(); return true;"); settle()
    check("redo brings it back", lines(api) == got, {"lines": lines(api)[:2]})
    if commits is not None:
        check("neither builds the picture anew", api.eval(E + ".commitStats().issued") == commits, {})

    # --- the mouse
    pps = api.eval(P + ".pixelsPerSecond")
    L = tracks(api)[0]["lines"]
    b = box(api, "subtitle_S1_" + L[1]["id"])
    xd("mousemove", "--sync", int(b[0] + b[2] / 2), int(b[1] + b[3] / 2)); xd("click", 1); settle()
    check("a click selects the line and no clip", api.eval(S + ".selected") == [L[1]["id"]] and api.eval(P + ".selectedClipIds") == [], {})
    x = b[0] + b[2] - 2                       # the right edge as far as the next one
    drag(x, b[1] + b[3] / 2, x + 400, b[1] + b[3] / 2)
    now = tracks(api)[0]["lines"]
    check("the right edge stops at the next line", abs(now[1]["e"] - L[2]["s"]) < 1e-6 and now[1]["s"] == L[1]["s"], {"line": now[1], "next": L[2]})
    undo(api)
    check("one drag is one undo step", tracks(api)[0]["lines"] == L, {})
    last = L[-1]
    b = box(api, "subtitle_S1_" + last["id"])
    drag(b[0] + b[2] / 2, b[1] + b[3] / 2, b[0] + b[2] / 2 + 30, b[1] + b[3] / 2)
    now = tracks(api)[0]["lines"][-1]
    check("a drag moves a line and keeps its length", now["s"] > last["s"] and abs((now["e"] - now["s"]) - (last["e"] - last["s"])) < 1e-6
          and abs(now["ds"] - (now["s"] - last["s"])) < 1e-6 and abs(now["s"] * fps - round(now["s"] * fps)) < 1e-6, {"was": last, "now": now, "pps": pps})
    moved = now["ds"]

    # --- the words: double click, Enter
    b = box(api, "subtitle_S1_" + L[0]["id"])
    xd("mousemove", "--sync", int(b[0] + b[2] / 2), int(b[1] + b[3] / 2)); xd("click", "--repeat", 2, "--delay", 60, 1); settle()
    snap("subtitles_edit.png")
    xd("key", "ctrl+a"); xd("type", "--delay", 15, "Hello from the pass"); xd("key", "Return"); settle()
    check("double click, typing and Enter change the words", tracks(api)[0]["lines"][0]["text"] == "Hello from the pass" and tracks(api)[0]["lines"][0]["edited"] is True,
          {"line": tracks(api)[0]["lines"][0]})
    check("... the transcript itself stays", api.eval(f"root.transcripts.of({J(FILE)}).lines[0].text") == said()[0][2], {})
    xd("mousemove", "--sync", int(b[0] + b[2] / 2), int(b[1] + b[3] / 2)); xd("click", "--repeat", 2, "--delay", 60, 1); settle()
    xd("type", "--delay", 15, "zzz"); xd("key", "Escape"); settle()
    check("Esc leaves it", tracks(api)[0]["lines"][0]["text"] == "Hello from the pass", {"line": tracks(api)[0]["lines"][0]})
    # a new line in an empty place
    n = len(tracks(api)[0]["lines"])
    x0 = b[0] - (L[0]["s"] - 3) * pps
    xd("mousemove", "--sync", int(x0), int(b[1] + b[3] / 2)); xd("click", "--repeat", 2, "--delay", 60, 1); settle()
    xd("type", "--delay", 15, "My own"); xd("key", "Return"); settle()
    own = tracks(api)[0]["lines"][0]
    check("double click on an empty place: a new line of 2 s", len(tracks(api)[0]["lines"]) == n + 1 and own["text"] == "My own" and own["key"] == ""
          and abs(own["s"] - 3) < 0.15 and abs(own["e"] - own["s"] - 2) < 1e-6, {"line": own})

    # --- S and Delete act on the selected line
    second = tracks(api)[0]["lines"][2]
    api.exec(f"{S}.select('S1', [{J(second['id'])}]); return true;")
    playhead(api, fr((second["s"] + second["e"]) / 2))
    before = api.eval(P + ".clipsModel.count")
    api.exec("root.runAction('split'); return true;"); settle()
    now = tracks(api)[0]["lines"]
    check("Split cuts the selected line, no clip", now[2]["e"] == now[3]["s"] and (now[2]["text"] + " " + now[3]["text"]) == second["text"]
          and api.eval(P + ".clipsModel.count") == before, {"parts": now[2:4]})
    undo(api)
    gone = tracks(api)[0]["lines"][3]
    api.exec(f"{S}.select('S1', [{J(gone['id'])}]); root.runAction('delete_clip'); return true;"); settle()
    check("Delete deletes the selected line, no clip", gone["id"] not in [x["id"] for x in tracks(api)[0]["lines"]] and api.eval(P + ".clipsModel.count") == before
          and tracks(api)[0]["gone"] == [gone["key"]], {"gone": tracks(api)[0]["gone"]})

    # --- after an edit of the clips: Update
    was = {x["key"]: x for x in tracks(api)[0]["lines"] if x["key"]}
    for cid in (v, a):
        api.exec(f"var i = {P}.findClipRowById({J(cid)}); {P}.clipsModel.setProperty(i, 'startTime', 14); return true;")
    api.exec(f"{P}.checkAllClipNeighbors(); {P}.updateTimelineEngine(); return true;"); settle()
    check("the lines stay until they are asked to follow", {x["key"]: x for x in tracks(api)[0]["lines"] if x["key"]} == was, {})
    api.exec(S + ".updateFromMenu('S1'); return true;"); settle()
    now = {x["key"]: x for x in tracks(api)[0]["lines"] if x["key"]}
    check("Update: every line follows its words; corrected words, a moved line and a deleted one stay so", set(now) == set(was)
          and all(abs(now[k]["s"] - was[k]["s"] - 2) < 1e-6 and now[k]["text"] == was[k]["text"] for k in was) and gone["key"] not in now
          and now[last["key"]]["ds"] == moved, {"was": list(was.values())[:2], "now": list(now.values())[:2]})
    check("... the user's own line stays where it is", [x for x in tracks(api)[0]["lines"] if x["key"] == ""] == [own], {})

    # --- a second track: one of them is shown
    srt = os.path.join(R.WORK, "extra.srt")
    with open(srt, "w") as f:
        f.write("1\n00:00:01,000 --> 00:00:02,400\nMásodik nyelv\n\n2\n00:00:04,000 --> 00:00:06,000\nKét\nsor\n")
    api.exec(f"{S}.load({J(srt)}); return true;"); settle()
    t = tracks(api)
    check("an .srt becomes a track of its own; only the new one is shown", [x["name"] for x in t] == ["", "extra"] and [x["hidden"] for x in t] == [True, False]
          and lines(api, 1) == [(1.0, 2.4, "Második nyelv"), (4.0, 6.0, "Két\nsor")], {"tracks": [dict(x, lines=len(x["lines"])) for x in t]})
    playhead(api, 5)
    check("the monitor shows the new one", shown(api) == [True, "Két\nsor"], {"shown": shown(api)})
    api.exec(f"{S}.setLook('S2', {{ place: 'top', size: 9, colour: '#ffe14a' }}); return true;"); settle()
    snap("subtitles_two.png")
    out = os.path.join(R.WORK, "out.srt")
    api.exec(f"{S}.save('S2', {J(out)}); return true;")
    check("saved as .srt", "00:00:04,000 --> 00:00:06,000\nKét\nsor" in open(out).read(), {"file": open(out).read()})
    check_render(api)
    api.exec(S + ".setLocked('S1', true); return true;"); settle()
    n = tracks(api)[0]
    api.exec(f"{S}.removeLines('S1', [{J(n['lines'][0]['id'])}]); {S}.updateFromMenu('S1'); return true;"); settle()
    check("a locked track is not edited", tracks(api)[0] == n, {})
    api.exec(S + ".setHidden('S1', false); return true;"); settle()
    check("showing one hides the other", [x["hidden"] for x in tracks(api)] == [False, True], {})

    # --- saved, and per timeline
    all_ = tracks(api)
    api.exec("root.timelineStoreRef.switchTo('tl2', null); return true;"); settle()
    check("the other timeline has none", tracks(api) == [], {"tracks": tracks(api)})
    api.exec("root.timelineStoreRef.switchTo('tl1', null); return true;"); settle()
    check("back: they are there", tracks(api) == all_, {})
    undo(api)
    check("... with the history", [x["hidden"] for x in tracks(api)] == [True, False], {"undo": api.eval(P + ".undoCount")})
    api.exec(P + ".redo(); return true;"); settle()
    api.exec("root.saveProject(); return true;"); settle()
    text = open(path).read()
    check("the project file has them", "Második nyelv" in text and "My own" in text, {})
    api.exec(f"root.loadProject({J(path)}); return true;")
    wait_until(lambda: api.eval(f"!loadingDialog.visible && {S}.tracks.length === 2") is True, 60, "load"); settle()
    check("opened again: the same", tracks(api) == all_, {"now": [dict(x, lines=len(x["lines"])) for x in tracks(api)]})
    api.exec(S + ".removeTrack('S2'); " + S + ".removeTrack('S1'); return true;"); settle()
    check("both deleted: no trace in the timeline", "subtitles" not in tool_state(api) and find(api, P, "subtitleTracks", "o.visible") is False, {})
    print("\nRESULT:", "PASS" if not R.fails else "FAIL " + ", ".join(R.fails))
    return 1 if R.fails else 0


if __name__ == "__main__":
    sys.exit(main())
