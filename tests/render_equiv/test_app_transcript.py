#!/usr/bin/env python3
"""The Transcript tab of the Clip Monitors (sample lines, no recognition yet):
tabs, transcribing, going to a line, selecting, Set In/Out, Insert, Append,
search, correcting, undo, the Logging workspace.

Run through run_app.sh:  RE_TEST_SCRIPT=$PWD/tests/render_equiv/test_app_transcript.py \\
    tests/render_equiv/run_app.sh transcript
"""
import json
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import test_app_clip_monitor as C  # noqa: E402
from test_app_clip_monitor import SM, CE, P, R, T, GcsApi, check, find, idle, marks, new_clips, clips, playhead, rect, settle, undo, wait_until, xd  # noqa: E402

J = json.dumps
FILE = os.path.join(R.WORK, "talk.mp4")
LINES = "root.transcripts.of(%s)" % J(FILE)


def snap(name):
    subprocess.run(["import", "-window", "root", os.path.join(os.environ.get("GCS_TEST_RESULT_DIR", R.WORK), name)], check=False)
    print("SCREENSHOT", name)


def press(api, name, fx=0.5, root=SM, n=1, keys=()):
    x, y, w, h, vis = rect(api, root, name)
    assert vis, name + " is not visible"
    xd("mousemove", "--sync", int(x + w * fx), int(y + h / 2))
    for k in keys:
        xd("keydown", k)
    xd("click", "--repeat", n, "--delay", 60, 1)
    for k in keys:
        xd("keyup", k)
    settle()


def get(api, name, prop, root=SM):
    return find(api, root, name, "o." + prop)


def menu(api, text):
    press(api, "transcriptMenuButton")
    x, y = api.eval(f"(function(){{{C.FIND} var b=F({SM},'transcriptPanel'); var d=b.data; function G(o){{if(!o)return null; if(o.objectName==='transcriptMenu')return o;"
                    " var c=o.data||o.resources||[]; for(var i=0;i<c.length;i++){var r=G(c[i]); if(r)return r} return null}"
                    f" var m=G(b); for(var i=0;i<m.count;i++){{var it=m.itemAt(i); if(it.text&&it.text.indexOf({J(text)})===0){{var p=it.mapToGlobal(it.width/2,it.height/2);return [p.x,p.y]}}}} return null}})()")
    xd("mousemove", "--sync", int(x), int(y))
    settle()
    xd("click", 1)
    settle()


def main():
    api = GcsApi(timeout=90)
    wait_until(lambda: api.eval(f"!!(editingWorkspaceLoader.item && {P})") is True, 60, "workspace")
    T.load_fixture(api, "tr")
    subprocess.run(["ffmpeg", "-v", "error", "-y", "-f", "lavfi", "-i", "testsrc2=size=640x360:rate=25:duration=40", "-f", "lavfi", "-i", "sine=300:duration=40",
                    "-af", "volume=0.01", "-c:v", "libx264", "-preset", "ultrafast", "-g", "25", "-pix_fmt", "yuv420p", "-c:a", "aac", FILE], check=True)
    api.exec(f"Backend.projectBinModel.addFile({J(FILE)}); return true;")
    wait_until(lambda: api.eval(f"Backend.projectBinModel.itemIdForPath({J(FILE)})") != "", 30, "import")
    item = api.eval(f"Backend.projectBinModel.itemIdForPath({J(FILE)})")
    wait_until(lambda: "25" in str(api.eval(f"Backend.projectBinModel.getItemMetadata({J(item)}).frameRate")), 60, "metadata")
    api.exec("editingWorkspaceLoader.item.fitProjectMonitorTo(800, 450); return true;")
    settle()

    press(api, "infoTab_1")
    check("the tab without a clip says what to do", get(api, "transcriptHint", "text") == "Load a clip into the Clip Monitor." and get(api, "transcriptHint", "visible") is True, {})
    api.exec(f"{SM}.openPath({J(item)}, {J(FILE)}, false); return true;")
    wait_until(lambda: api.eval(f"{CE}.duration") > 0 and api.eval(f"{CE}.isBusy()") is False, 30, "load")
    settle()
    check("a clip without a text: language, model, Transcribe", get(api, "transcribeButton", "visible") is True and get(api, "transcribeButton", "enabled") is True, {})
    snap("transcript_empty.png")
    press(api, "transcribeButton")
    wait_until(lambda: api.eval(f"!!{LINES} && {LINES}.done"), 20, "lines")
    settle()
    L = api.eval(LINES + ".lines")
    check("lines and the silences between them", len(L) > 6 and get(api, "transcriptList", "count") == len(L) + sum(1 for a, b in zip(L, L[1:]) if b["s"] - a["e"] >= 1), {"lines": L})

    # --- one line, several lines
    press(api, "transcriptLine_2", 0.6)
    idle(api)
    at = api.eval(CE + ".position") / 1000
    check("a click goes to the line and marks it as the current one", L[2]["s"] - 0.041 <= at <= L[2]["s"] + 0.041 and get(api, "transcriptPanel", "first") == 2
          and get(api, "transcriptPanel", "current") == 2, {"at": at, "line": L[2], "current": get(api, "transcriptPanel", "current")})
    press(api, "transcriptLine_3", 0.6, keys=("shift",))
    check("Shift+click: two lines, In / Out untouched", [get(api, "transcriptPanel", "from"), get(api, "transcriptPanel", "to")] == [2, 3] and marks(api, item) == [-1, -1], {})
    snap("transcript_lines.png")
    first, end = int(L[2]["s"] * 25 + 0.001), int(-(-(L[3]["e"] * 25 - 0.001) // 1))
    press(api, "transcriptMarks")
    check("Set In/Out: whole frames around the lines", marks(api, item) == [first, end - 1], {"marks": marks(api, item), "want": [first, end - 1]})

    # --- to the timeline
    api.tool("add_track", {"type": "video"}); api.tool("add_track", {"type": "audio"}); settle()
    api.exec(f"{P}.setActiveTrack('V2'); return true;")
    playhead(api, 2.0)
    base, before = T.labels(api)[0], clips(api)
    press(api, "transcriptInsert")
    n = [c for c in new_clips(api, before) if c["track"] == "V2"]
    check("Insert: the lines' part at the playhead, one undo step", len(n) == 1 and abs(n[0]["start"] - 2) < 0.001 and abs(n[0]["off"] - first / 25) < 0.001
          and abs(n[0]["dur"] - (end - first) / 25) < 0.001 and T.labels(api)[0] == base + ["Add clip"], {"new": n, "labels": T.labels(api)[0], "notice": api.eval(f"{P}.lastNotice"), "tracks": api.eval(f"{P}.tracksArray()")})
    undo(api)
    tail = api.eval(f"Math.max.apply(null, {P}.clipsArray().map(function(c){{return c.startTime+c.durationSeconds}}))")
    before = clips(api)
    press(api, "transcriptAppend")
    n = [c for c in new_clips(api, before) if c["track"] == "V2"]
    check("Append: at the end of the timeline", len(n) == 1 and abs(n[0]["start"] - tail) < 0.001 and abs(n[0]["dur"] - (end - first) / 25) < 0.001, {"new": n, "end": tail})
    undo(api)
    check("the timeline's undo takes it back", len(clips(api)) == len(before), {})

    # --- correcting, undo
    press(api, "transcriptLine_1", 0.6, n=2)
    check("a double click opens the line", get(api, "transcriptPanel", "editing") == 1, {})
    xd("key", "ctrl+a"); xd("type", "--delay", 20, "io corrected line")
    settle()
    xd("key", "Return"); settle()
    check("Enter keeps the correction, the line has its mark; I and O were only letters", api.eval(LINES + ".lines[1]")["text"] == "io corrected line"
          and get(api, "transcriptEdited_1", "visible") is True and marks(api, item) == [first, end - 1], {"line": api.eval(LINES + ".lines[1]")})
    press(api, "transcriptLine_0", 0.6, n=2)
    xd("type", "x"); settle(); xd("key", "Escape"); settle()
    check("Esc leaves the line as it was", api.eval(LINES + ".lines[0].text") == L[0]["text"] and get(api, "transcriptPanel", "editing") == -1, {})
    menu(api, "Undo Correct Line")
    check("Undo in the menu: the text is back", api.eval(LINES + ".lines[1]") == L[1], {"line": api.eval(LINES + ".lines[1]")})
    menu(api, "Undo Set In/Out")
    check("the next one: In / Out as before", marks(api, item) == [-1, -1], {"marks": marks(api, item)})
    menu(api, "Delete Transcript")
    gone = api.eval(LINES)
    press(api, "transcriptUndoButton")
    check("Delete, and Undo brings it back", gone is None and api.eval(LINES + ".lines") == L, {})

    # --- search
    press(api, "transcriptSearch")
    xd("type", "--delay", 20, "the"); settle()
    hits = [i for i, l in enumerate(L) if "the" in l["text"].lower()]
    check("search: how many", get(api, "transcriptPanel", "found") == hits, {"found": get(api, "transcriptPanel", "found"), "want": hits})
    xd("key", "Return"); xd("key", "Return"); idle(api)
    check("Enter goes from one to the next", get(api, "transcriptPanel", "first") in hits, {"first": get(api, "transcriptPanel", "first")})
    snap("transcript_search.png")
    xd("key", "Escape"); settle()

    # --- playing: the current line moves on
    press(api, "transcriptLine_0", 0.6); idle(api)
    api.exec(f"{SM}.play(); return true;")
    wait_until(lambda: get(api, "transcriptPanel", "current") == 1, 15, "the next line while playing")
    api.exec(f"{CE}.pause(); return true;"); settle()
    check("playing: the line that is said is marked", True, {})

    # --- Logging: the same text
    api.exec("root.currentWorkspace = 'Logging'; return true;"); settle()
    lw = "root.contentItem"
    press(api, "infoTab_1", root=find_logging(api, lw))
    LP = f"(function(){{{C.FIND} return F({lw},'loggingTranscriptPanel')}})()"
    api.exec(f"{LP}.engine.loadVideo({J(FILE)}, false); return true;")
    wait_until(lambda: api.eval(f"{LP}.engine.duration") > 0 and api.eval(f"{LP}.engine.isBusy()") is False, 30, "load in Logging")
    settle()
    press(api, "transcriptLine_1", 0.6, root=LP); settle()
    wait_until(lambda: abs(api.eval(f"{LP}.engine.position") / 1000 - L[1]["s"]) < 0.1, 10, "the seek in Logging")
    snap("transcript_logging.png")
    check("Logging: the same text, a click goes there; no timeline buttons", get(api, "transcriptInsert", "visible", LP) is False, {})
    print("\nRESULT:", "PASS" if not R.fails else "FAIL " + ", ".join(R.fails))
    return 1 if R.fails else 0


def find_logging(api, lw):
    return f"(function(){{{C.FIND} return F({lw},'loggingInfoTabs')}})()"


if __name__ == "__main__":
    sys.exit(main())
