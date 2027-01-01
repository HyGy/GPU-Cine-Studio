#!/usr/bin/env python3
"""The Transcript tab of the Clip Monitors with a stand-in for
the recogniser (speech_stub.py): tabs, transcribing, its failures, the files in
the project, subtitles, going to a line, selecting, Set In / Out, Insert,
Append, search, correcting, undo, the Logging workspace.

Run through run_app.sh:  RE_TEST_SCRIPT=$PWD/tests/render_equiv/test_app_transcript.py \\
    tests/render_equiv/run_app.sh transcript
"""
import glob
import json
import os
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import test_app_clip_monitor as C  # noqa: E402
from test_app_clip_monitor import SM, CE, P, R, T, GcsApi, check, find, idle, marks, new_clips, clips, playhead, rect, settle, undo, wait_until, xd  # noqa: E402

J = json.dumps
FILE = os.path.join(R.WORK, "talk.mp4")
W = "editingWorkspaceLoader.item"
LINES = "root.transcripts.of(%s)" % J(FILE)


def mode(m):
    for d in (R.WORK, os.path.join(R.WORK, "sub")):         # (beside the media)
        os.makedirs(d, exist_ok=True)
        with open(os.path.join(d, "speech_stub.mode"), "w") as f:
            f.write(m)


def files():
    return glob.glob(os.path.join(PROJECT[0], "transcripts", "*", "*"))


PROJECT = [""]
LG = f"(function(){{{C.FIND} return F(root.contentItem,'loggingTranscriptPanel')}})()"


def snap(name):
    subprocess.run(["import", "-window", "root", os.path.join(os.environ.get("GCS_TEST_RESULT_DIR", R.WORK), name)], check=False)
    print("SCREENSHOT", name)


def press(api, name, fx=0.5, root=W, n=1, keys=()):
    x, y, w, h, vis = rect(api, root, name)
    assert vis, name + " is not visible"
    xd("mousemove", "--sync", int(x + w * fx), int(y + h / 2))
    for k in keys:
        xd("keydown", k)
    xd("click", "--repeat", n, "--delay", 60, 1)
    for k in keys:
        xd("keyup", k)
    settle()


def get(api, name, prop, root=W):
    return find(api, root, name, "o." + prop)


def menu(api, text):
    press(api, "transcriptMenuButton")
    x, y = api.eval(f"(function(){{{C.FIND} var b=F({W},'transcriptPanel'); var d=b.data; function G(o){{if(!o)return null; if(o.objectName==='transcriptMenu')return o;"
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
    PROJECT[0] = api.eval("Backend.getSetting('project/location', '')")
    settle()

    api.exec(f"Speech.setForTests({J(os.path.join(HERE, 'speech_stub.py'))}); return true;")
    press(api, "monitorTabTranscript", root=W)
    # (the panel is the one of both Clip Monitors; here it does what it does in Logging, too)
    api.exec(f"(function(){{{C.FIND} F({W},'transcriptPanel').editable = true}})(); return true;"); settle()
    check("the tab without a clip says what to do", get(api, "transcriptHint", "text") == "Click a clip on the timeline, or a file in the Project Bin." and get(api, "transcriptHint", "visible") is True, {})
    api.exec(f"{SM}.openPath({J(item)}, {J(FILE)}, false); return true;")
    wait_until(lambda: api.eval(f"{CE}.duration") > 0 and api.eval(f"{CE}.isBusy()") is False, 30, "load")
    settle()
    title = lambda: find(api, W, "transcriptMonitorTitle", "o.visible ? o.text : ''")  # noqa: E731
    check("a file of the bin: its picture is in the Project Monitor's place, with its name", title() == "Transcript Monitor: talk.mp4" and get(api, "transcriptOf", "text") == "Project Bin: talk.mp4"
          and api.eval(f"{SM}.visible && {SM}.big && {SM}.width > 700") is True, {"title": title(), "w": api.eval(f"{SM}.width")})
    check("a clip without a text; the model is not there: the button leads to it", get(api, "transcribeButton", "text") == "Get the Model...", {})
    press(api, "transcribeButton")
    check("Settings > AI > Models opens, with the speech models", api.eval("settingsWindow.visible") is True and api.eval("root.transcripts.models.map(function(m){return m.id})") ==
          ["whisper-large-v3", "whisper-large-v3-turbo", "whisper-small", "buzzasr", "tinyasr"], {})
    # (the last cards: the page may end before the first of them is at its top)
    wait_until(lambda: api.eval(f"(function(){{{C.FIND} var p=F(settingsWindow.contentItem,'aiModelsPage'), c=F(p,'aiModel_whisper-large-v3'), y=c.mapToItem(p,0,0).y;"
                                " return y >= -1 && y + c.height <= p.height + 1})()") is True, 10, "the page goes to the speech models")
    snap("transcript_models.png")
    api.exec("settingsWindow.close(); root.transcripts.testing = true; return true;"); settle()
    check("with a model: Transcribe", get(api, "transcribeButton", "text") == "Transcribe" and get(api, "transcribeButton", "enabled") is True, {})
    names = api.eval("root.transcripts.languages.map(function(l){return l.name})")
    check("languages: detect first, all with a name", len(names) == 101 and names[0] == "Detect automatically" and "Hungarian" in names and "C" not in names
          and "" not in names and len(set(names)) == 101, {"names": names})
    snap("transcript_empty.png")
    api.exec("root.transcripts.setModel('buzzasr'); root.transcripts.setLanguage('fi'); return true;"); settle()
    check("BuzzASR: its languages, no detection; the makers' numbers against it are said", api.eval("root.transcripts.languages.length") == 102
          and api.eval("root.transcripts.modelItem.modelId") == "buzzasr-fi" and "plain Whisper" in get(api, "transcriptNote", "text"), {"note": get(api, "transcriptNote", "text")})
    api.exec("root.transcripts.setLanguage('hu'); return true;"); settle()
    check("... Hungarian: nothing against it", api.eval("root.transcripts.modelItem.modelId") == "buzzasr-hu" and get(api, "transcriptNote", "text") == "", {})
    snap("transcript_buzzasr.png")
    api.exec("root.transcripts.setModel('tinyasr'); return true;"); settle()
    codes = api.eval("root.transcripts.languages.map(function(l){return l.code})")
    check("TinyASR: its languages, each once; the pack for the chosen one", len(codes) == len(set(codes)) == 94 and "" not in codes
          and api.eval("root.transcripts.language") == "hu" and api.eval("root.transcripts.modelItem.modelId") == "tinyasr-hu-fi-et"
          and get(api, "transcriptNote", "text") == "", {"n": len(codes)})
    api.exec("root.transcripts.setLanguage('fi'); return true;"); settle()
    check("... Finnish: the same pack, and the name says the language", api.eval("root.transcripts.modelItem.modelId") == "tinyasr-hu-fi-et"
          and api.eval("root.transcripts.modelName(root.transcripts.modelItem, 'fi', '')") == "TinyASR, Finnish", {})
    api.exec("root.transcripts.setLanguage('hu'); return true;"); settle()
    api.exec("root.transcripts.setModel('whisper-large-v3'); return true;"); settle()
    check("back to Whisper: its own language choice", api.eval("root.transcripts.language") == "", {})

    # --- what can go wrong
    mode("silent")
    press(api, "transcribeButton")
    wait_until(lambda: get(api, "transcriptNote", "text") == "No speech was found.", 20, "the note")
    check("no speech: said, no text is made", api.eval(LINES) is None and files() == [], {"files": files()})
    mode("broken")
    press(api, "transcribeButton")
    wait_until(lambda: api.eval("Speech.running") == "", 20, "the crash")
    settle()
    t = api.eval(LINES)
    check("the recogniser crashed: said, the ready lines stay", len(t["lines"]) == 3 and t["done"] is False
          and "stopped unexpectedly" in get(api, "transcriptNoteBelow", "text"), {"note": get(api, "transcriptNoteBelow", "text")})
    menu(api, "Delete Transcript")
    mode("slow")
    press(api, "transcribeButton")
    wait_until(lambda: get(api, "transcriptList", "count") >= 3, 20, "three lines")
    settle()
    snap("transcript_working.png")
    check("lines appear while it works", get(api, "transcriptCancel", "visible") is True, {})
    press(api, "transcriptCancel")
    check("Cancel: at once, the ready lines stay", api.eval("Speech.running") == "" and len(api.eval(LINES + ".lines")) == 3, {})
    menu(api, "Delete Transcript")
    mode("nogpu")
    api.exec(f"root.transcripts.steps = new Map(); root.transcripts.transcribe({J(FILE)}); return true;")
    wait_until(lambda: api.eval("Speech.running") == "", 20, "the end")
    settle()
    t, gpu = api.eval(LINES), api.eval("AiWorker.usesGpu")
    check("the GPU failed: once more on the processor, nothing twice, said", t["done"] and [x["s"] for x in t["lines"]] == sorted({x["s"] for x in t["lines"]})
          and get(api, "transcriptNoteBelow", "text") == ("Ran on the CPU: no memory" if gpu else ""), {"gpu": gpu, "note": get(api, "transcriptNoteBelow", "text")})
    menu(api, "Delete Transcript")
    check("deleted: its file is gone too", files() == [], {"files": files()})
    api.exec("root.transcripts.steps = new Map(); root.transcripts.revision++; return true;")
    mode("")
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
    press(api, "transcriptOut")
    check("Set Out alone: the end of the last line", marks(api, item) == [-1, end - 1], {"marks": marks(api, item), "want": end - 1})
    press(api, "transcriptIn")
    check("Set In alone: the start of the first line, Out stays", marks(api, item) == [first, end - 1], {"marks": marks(api, item)})
    press(api, "transcriptLine_0", 0.6); press(api, "transcriptIn")
    check("an earlier In: a part over several texts", marks(api, item) == [int(L[0]["s"] * 25 + 0.001), end - 1], {"marks": marks(api, item)})
    press(api, "transcriptLine_4", 0.6); press(api, "transcriptIn")
    check("In after Out: Out goes, as with I and O", marks(api, item) == [int(L[4]["s"] * 25 + 0.001), -1], {"marks": marks(api, item)})
    for _ in range(4):
        api.exec(f"root.transcripts.undo({J(FILE)}); return true;")
    check("each of them can be undone", marks(api, item) == [-1, -1], {"marks": marks(api, item)})
    press(api, "transcriptLine_2", 0.6); press(api, "transcriptLine_3", 0.6, keys=("shift",))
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
    check("... the file's text and picture stay for the next line", title() != "" and get(api, "transcriptPanel", "file") == FILE, {"title": title()})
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

    # --- the files
    f = files()
    saved = json.load(open(f[0])) if len(f) == 1 else {}
    check("one file in the project's folder, not in .cache", len(f) == 1 and "/transcripts/000/talk_" in f[0] and ".cache" not in f[0] and saved["file"] == FILE
          and [x["text"] for x in saved["lines"]] == [x["text"] for x in L], {"files": f})
    api.exec(f"root.transcripts.setLine({J(FILE)}, 1, 'by hand'); root.transcripts.open(Backend.getSetting('project/location','')); return true;")
    check("opened again: the text with its correction", api.eval(LINES + ".lines[1]")["text"] == "by hand" and api.eval(LINES + ".lines[1].edited") is True, {})
    srt = os.path.join(R.WORK, "talk.srt")
    api.exec(f"root.transcripts.saveSubtitles({J(FILE)}, {J(srt)}); return true;"); settle()
    body = open(srt).read()
    check("Save as .srt", body.startswith("1\n00:00:00,600 --> ") and "\nby hand\n" in body and get(api, "transcriptNoteBelow", "text") == "Saved: " + srt, {"srt": body[:200]})
    open(srt, "w").write("1\n00:00:01,000 --> 00:00:04,000\nfrom a file\n\n2\n00:00:03,000 --> 00:00:06,000\n[laughs] second\n")
    api.exec(f"root.transcripts.loadSubtitles({J(FILE)}, {J(srt)}); return true;"); settle()
    check("Load Subtitles: overlapping lines meet", [[x["s"], x["e"], x["text"]] for x in api.eval(LINES + ".lines")] == [[1, 3, "from a file"], [3, 6, "[laughs] second"]], {})
    api.exec(f"root.transcripts.loadSubtitles({J(FILE)}, {J(FILE)}); return true;"); settle()
    check("not a subtitle file: said, the text stays", len(api.eval(LINES + ".lines")) == 2 and get(api, "transcriptNoteBelow", "text") != "", {"note": get(api, "transcriptNoteBelow", "text")})
    menu(api, "Undo Load Subtitles")
    check("Undo: the text from before", api.eval(LINES + ".lines[1].text") == "by hand", {})
    api.exec(f"root.transcripts.setLine({J(FILE)}, 1, {J(L[1]['text'])}); return true;"); settle()

    # --- the same clip with other models: every text stays, one is in use
    names = lambda: api.eval(f"root.transcripts.versions({J(FILE)}).map(function(v){{return (v.on ? '* ' : '') + v.name}})")  # noqa: E731
    was = names()
    check("one text: its model and language in the list", len(was) == 1 and was[0].startswith("* Whisper large v3, "), {"names": was})
    press(api, "transcriptAnother")
    check("+: choosing how, with a way back", get(api, "transcriptBack", "visible") is True and get(api, "transcribeButton", "visible") is True
          and get(api, "transcriptList", "visible") is False, {})
    snap("transcript_another.png")
    press(api, "transcriptBack")
    check("Back: the text again", get(api, "transcriptList", "visible") is True, {})
    press(api, "transcriptAnother")
    api.exec("root.transcripts.setModel('buzzasr'); root.transcripts.setLanguage('hu'); return true;"); settle()
    press(api, "transcribeButton")
    wait_until(lambda: api.eval("Speech.running") == "" and api.eval(f"{LINES}.done") is True, 20, "the second text")
    settle()
    check("a second text beside the first one, the new one in use", names() == [was[0][2:], "* BuzzASR Hungarian"]
          and get(api, "transcriptVersion", "currentIndex") == 1 and get(api, "transcriptVersion", "displayText") == "BuzzASR Hungarian", {"names": names()})
    api.exec(f"root.transcripts.setLine({J(FILE)}, 0, 'only here'); return true;"); settle()
    snap("transcript_versions.png")
    press(api, "transcriptVersion"); xd("key", "Up"); xd("key", "Return"); settle()
    check("the first one chosen: its own lines, the other one stays", names() == ["* " + was[0][2:], "BuzzASR Hungarian \u270e"]
          and api.eval(LINES + ".lines[0].text") == L[0]["text"] and get(api, "transcriptLine_0", "body") == L[0]["text"], {"names": names()})
    api.exec("root.transcripts.open(Backend.getSetting('project/location','')); return true;"); settle()
    check("after opening the project again: both, the same one in use; one file", names() == ["* " + was[0][2:], "BuzzASR Hungarian \u270e"] and len(files()) == 1, {"names": names()})
    api.exec(f"root.transcripts.ask([{J(FILE)}], true); return true;")
    wait_until(lambda: api.eval("Speech.running") == "" and api.eval(f"{LINES}.done") is True, 20, "again")
    check("again with the same model: the corrected one is not lost", names() == [was[0][2:], "BuzzASR Hungarian \u270e", "* BuzzASR Hungarian"], {"names": names()})
    api.exec(f"root.transcripts.ask([{J(FILE)}], true); return true;")
    wait_until(lambda: api.eval("Speech.running") == "" and api.eval(f"{LINES}.done") is True, 20, "again")
    check("... one without corrections is replaced", len(names()) == 3, {"names": names()})
    # Transcribe Again: this text's own model, whatever is chosen for new ones
    end = lambda: wait_until(lambda: api.eval("Speech.running") == "" and api.eval(f"{LINES}.done") is True, 20, "again")  # noqa: E731
    api.exec("root.transcripts.setModel('whisper-small'); return true;"); settle()
    mode("bits8"); press(api, "transcriptAgain"); end(); settle()
    check("Transcribe Again: the same model in the same place, 8-bit is said", names()[2] == "* BuzzASR Hungarian, 8-bit" and len(names()) == 3, {"names": names()})
    mode("bits16"); menu(api, "Transcribe Again"); end(); settle()
    check("... once more from the menu, now with the whole model", names()[2] == "* BuzzASR Hungarian, 16-bit" and len(names()) == 3, {"names": names()})
    snap("transcript_again.png")
    menu(api, "Undo Transcribe Again")
    check("Undo: the text from before", names()[2] == "* BuzzASR Hungarian, 8-bit", {"names": names()})
    menu(api, "Undo Transcribe Again")
    mode("silent")
    api.exec(f"root.transcripts.setModel('whisper-small'); root.transcripts.ask([{J(FILE)}], true); return true;")
    wait_until(lambda: api.eval("Speech.running") == "" and "No speech" in api.eval(f"root.transcripts.note({J(FILE)})"), 20, "no speech")
    settle()
    check("a run that found nothing: the texts are as before", len(names()) == 3 and names()[2] == "* BuzzASR Hungarian", {"names": names()})
    mode("")
    menu(api, "Delete Transcript")
    check("Delete: only the one in use, the newest of the others comes", names() == [was[0][2:], "* BuzzASR Hungarian \u270e"], {"names": names()})
    api.exec(f"root.transcripts.remove({J(FILE)}); root.transcripts.setModel('whisper-large-v3'); return true;"); settle()
    check("one left", names() == was and api.eval(LINES + ".lines[0].text") == L[0]["text"], {"names": names()})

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

    # --- Transcribe in the menus; several files wait for each other
    more = [os.path.join(R.WORK, "sub", n) for n in ("a.mp4", "b.mp4")]
    os.makedirs(os.path.dirname(more[0]), exist_ok=True)
    for m in more:
        shutil.copy(FILE, m)
    api.exec(f"Backend.projectBinModel.importFolderTree({J(os.path.dirname(more[0]))}); return true;")
    ids = lambda: [api.eval(f"Backend.projectBinModel.itemIdForPath({J(m)})") for m in more]  # noqa: E731
    wait_until(lambda: "" not in ids(), 30, "the folder")
    wait_until(lambda: all("25" in str(api.eval(f"Backend.projectBinModel.getItemMetadata({J(i)}).frameRate")) for i in ids()), 60, "metadata")
    folder = api.eval(f"Backend.projectBinModel.parentFolderId({J(ids()[0])})")
    check("the files of a folder", sorted(api.eval(f"{W}.filesOfFolder({J(folder)})")) == more, {"got": api.eval(f"{W}.filesOfFolder({J(folder)})")})
    mode("slow")
    api.exec(f"{SM}.setInfoCollapsed(true); {W}.transcribe({W}.filesOfFolder({J(folder)})); return true;"); settle()
    check("Transcribe Folder: one runs, the other waits, Logging has it open", api.eval("Speech.running") in more and len(api.eval("root.transcripts.queue")) == 1
          and api.eval("root.currentWorkspace") == "Logging" and api.eval(f"[{LG}.visible, {LG}.file]") == [True, more[0]], {"queue": api.eval("root.transcripts.queue"), "shown": api.eval(f"[{LG}.visible, {LG}.file]")})
    mark = lambda f: api.eval(f"(function(){{{C.FIND} var l=[]; (function G(o){{ if(!o) return; if(o.objectName==='loggingHasTranscript' && o.visible) l.push([o.file, o.text]); var c=o.children||[]; for(var i=0;i<c.length;i++) G(c[i]) }})(root.contentItem); return l}})()")  # noqa: E731
    wait_until(lambda: len(mark(0)) >= 2, 15, "the marks in the bin")
    x, y, w, h, _ = rect(api, "root.contentItem", "loggingBinTabs")
    xd("mousemove", "--sync", int(x + w / 2), int(y + 200)); xd("click", "--repeat", 10, 5)      # to the end of the list
    wait_until(lambda: len(mark(0)) == 3, 15, "the marks in the bin")
    m = dict(mark(0))
    check("the bin's marks: one works, one waits, one has it", m[api.eval("Speech.running")].endswith("%") and m[api.eval("root.transcripts.queue[0].file")] == "\u2026t" and m[FILE] == "\u201ct\u201d", {"marks": m})
    snap("transcript_bin_marks.png")
    api.exec("root.currentWorkspace = 'Editing'; return true;"); settle()
    api.exec(f"{SM}.setInfoCollapsed(false); return true;"); press(api, "monitorTabTranscript", root=W)
    waits = api.eval("root.transcripts.queue[0].file")
    api.exec(f"{SM}.openPath(Backend.projectBinModel.itemIdForPath({J(waits)}), {J(waits)}, false); return true;")
    wait_until(lambda: get(api, "transcriptLeaveQueue", "visible") is True, 20, "the waiting clip says so")
    check("a waiting clip: said, can be taken out", "Waiting" in get(api, "transcriptHint", "text"), {"hint": get(api, "transcriptHint", "text")})
    snap("transcript_waiting.png")
    jobs = lambda: api.eval("(function(){var j=root.transcripts.jobs,a=[]; for(var i=0;i<j.count;i++) a.push([j.get(i).name,j.get(i).state,j.get(i).device]); return a})()")  # noqa: E731
    now, dev = jobs(), api.eval("Speech.device")
    check("the queue's list: one waits, one works on the chosen device", [j[1] for j in now[:2]] == ["waiting", "working"] and dev != "" and now[1][2] == dev and (dev == "the CPU") == (api.eval("AiModels.cpuMode") is True), {"jobs": now[:3], "device": dev})
    api.exec(f"{SM}.openPath(Backend.projectBinModel.itemIdForPath(Speech.running), Speech.running, false); return true;")
    wait_until(lambda: get(api, "transcriptStage", "visible") is True, 20, "the running clip")
    check("the tab says what it runs on", get(api, "transcriptStage", "text").startswith("Transcribing on " + dev), {"text": get(api, "transcriptStage", "text")})
    snap("transcript_device.png")
    api.exec("root.showTranscriptJobs(); return true;")
    wait_until(lambda: find(api, "root.contentItem", "transcriptJobsPanel", "o.visible") is True, 20, "Render > Transcript Queue"); settle()
    left = api.eval(f"{W}.filesWithoutText()")
    check("the button for all: the files with sound that have no text and do not wait", [os.path.basename(f) for f in left] == ["pic_a.mp4"] and find(api, "root.contentItem", "transcribeAllButton", "o.text").endswith("(1)"), {"files": left})
    snap("transcript_queue.png")
    api.exec("root.currentWorkspace = 'Editing'; return true;"); settle()
    mode("")
    api.exec("root.transcripts.cancel(); return true;")
    wait_until(lambda: api.eval(f"!!root.transcripts.of({J(waits)}) && root.transcripts.of({J(waits)}).done"), 20, "the next one starts by itself")
    settle()
    check("the list says what became of them", [j[1] for j in jobs()[:2]] == ["done", "stopped"], {"jobs": jobs()[:3]})
    check("after the first one the next", api.eval("Speech.running") == "" and api.eval("root.transcripts.queue") == [], {})
    check("a file has a text or not", [api.eval(f"Speech.has({J(f)})") for f in (waits, FILE, FILE + "x")] == [True, True, False], {})
    # a timeline clip: the used part of its file is shown
    before = clips(api)
    playhead(api, 2.0)
    api.exec(f"{P}.setActiveTrack('V2'); {SM}.openPath({J(item)}, {J(FILE)}, false); return true;")
    wait_until(lambda: api.eval(f"{CE}.isBusy()") is False, 30, "load"); settle()
    press(api, "transcriptLine_2", 0.6); press(api, "transcriptInsert")
    n = [c for c in new_clips(api, before) if c["track"] == "V2"][0]
    api.exec(f"{W}.transcribeClips({J(n['id'])}, []); return true;")
    wait_until(lambda: api.eval(f"{LG}.engine.currentFile") == FILE and api.eval(f"{LG}.engine.duration") > 0 and abs(api.eval(f"{LG}.engine.position") / 1000 - n["off"]) < 0.1, 20, "its place in Logging"); settle()
    check("Transcribe on a timeline clip: its file in Logging at the clip's start, the text is there already", api.eval("Speech.running") == ""
          and api.eval("root.currentWorkspace") == "Logging" and api.eval(f"[{LG}.visible, {LG}.file, {LG}.engine.playing]") == [True, FILE, False] and api.eval(LINES + ".lines[1].text") == L[1]["text"], {})
    snap("transcript_timeline_clip.png")
    api.exec(f"root.currentWorkspace = 'Editing'; return true;"); press(api, "monitorTabTranscript", root=W)
    marked = api.eval(f"(function(){{{C.FIND} return " + json.dumps([c["id"] for c in clips(api)]) + f".map(function(id) {{ var o = F({P}, 'timelineClip_' + id);"
                      # (a clip has a label for the picture and one for the sound, one of them is shown)
                      " function seen(x) { if (!x) return false; if (x.objectName === 'clipHasTranscript' && x.visible) return true;"
                      " var c = x.children || []; for (var i = 0; i < c.length; i++) if (seen(c[i])) return true; return false }"
                      " return [id, o ? o.hasText : null, seen(o)]})})()")
    mine = {c["id"] for c in new_clips(api, before)}
    check("clips on the timeline with a transcript have the mark, the others not", len(marked) > len(mine) and all(m[1] is (m[0] in mine) and m[2] is (m[0] in mine) for m in marked), {"marked": marked, "mine": sorted(mine)})
    spot = api.eval(f"(function(){{{C.FIND} var o = F({P}, 'timelineClip_{n['id']}');"
                    " function seen(x) { if (!x) return null; if (x.objectName === 'clipHasTranscript' && x.visible) return x;"
                    " var c = x.children || []; for (var i = 0; i < c.length; i++) { var r = seen(c[i]); if (r) return r } return null }"
                    " var m = seen(o), q = m.mapToGlobal(m.width / 2, m.height / 2); return [q.x, q.y, m.tipOpen] })()")
    xd("mousemove", "--sync", int(spot[0]), int(spot[1]))
    tip = lambda: api.eval(f"(function(){{{C.FIND} var o = F({P}, 'timelineClip_{n['id']}'), t = ''; (function g(x) {{ if (!x) return; if (x.objectName === 'clipHasTranscript' && x.visible) t = x.tipOpen; var c = x.children || []; for (var i = 0; i < c.length; i++) g(c[i]) }})(o); return t}})()")  # noqa: E731
    wait_until(lambda: tip() != "", 5, "the mark's tooltip")
    names = api.eval(f"root.transcripts.versions({J(FILE)}).map(function(v){{return v.name}})")
    check("the mark's tooltip: the transcripts there are", spot[2] == "" and len(names) > 0 and all(x in tip() for x in names), {"tip": tip(), "names": names})
    snap("transcript_mark_tooltip.png")
    xd("mousemove", "--sync", 5, 5)
    # --- over the pictures (the clip on V2 starts at 2 s, with the third line)
    ROOT = "root.contentItem"
    over = lambda name: api.eval(f"(function(){{{C.FIND} var o=F({ROOT},'{name}'); return o.visible ? o.text : ''}})()")  # noqa: E731
    playhead(api, 3.0)
    check("off at first: nothing over the pictures", over("projectMonitorTranscript") == "" and over("clipMonitorTranscript") == "", {})
    press(api, "transcriptOnMonitors", 0.1); settle()
    api.exec(f"{SM}.openPath({J(item)}, {J(FILE)}, false); return true;")
    wait_until(lambda: api.eval(f"{CE}.isBusy()") is False, 30, "load"); settle()
    press(api, "transcriptLine_1", 0.6); idle(api)
    check("Show on Monitors: the line said there, on both", over("projectMonitorTranscript") == L[2]["text"] and over("clipMonitorTranscript") == L[1]["text"],
          {"project": over("projectMonitorTranscript"), "clip": over("clipMonitorTranscript")})
    snap("transcript_on_monitors.png")
    pic = lambda name: api.eval(f"(function(){{{C.FIND} var o=F({ROOT},'{name}'), b=o.box; return [o.width/o.height, b.y/o.height, (b.y+b.height)/o.height, b.height/o.height, o.look.font]}})()")  # noqa: E731
    a, b = pic("projectMonitorTranscript"), pic("clipMonitorTranscript")
    check("the same place and size on both pictures: 6 % above the bottom, letters 5 % high in one or two lines", all(abs(v[0] - 16 / 9) < 0.02 and abs(v[2] - 0.94) < 0.01 for v in (a, b)) and 0.055 < b[3] < 0.1 and 0.12 < a[3] < 0.18, {"project": a, "clip": b})
    api.exec("root.transcripts.setLook({place: 'top', distance: 10, size: 8, font: 'DejaVu Serif'}); return true;"); settle()
    a = pic("projectMonitorTranscript")
    check("Settings: another place, size and font", abs(a[1] - 0.10) < 0.01 and 0.19 < a[3] < 0.36 and a[4] == "DejaVu Serif", {"project": a})
    api.exec("settingsWindow.show(); return true;"); settle()
    press(api, "settingsTranscriptTab", root="settingsWindow.contentItem")
    snap("settings_transcript.png")
    press(api, "transcriptLook_place", root="settingsWindow.contentItem"); xd("key", "End"); xd("key", "Return"); settle()
    check("the page's own list changes it", api.eval("root.transcripts.look.place") == "bottom" and api.eval("JSON.parse(Backend.getSetting('transcript/look','{}')).size") == 8, {})
    api.exec("settingsWindow.close(); root.transcripts.setLook(root.transcripts.defaultLook); return true;"); settle()
    sound = [c["track"] for c in new_clips(api, before) if c["track"] != "V2"][0]
    at = f"{P}.trackIndexById[{J(sound)}]"
    api.exec(f"{P}.setTrackMuted({at}, true); return true;"); settle()
    quiet = over("projectMonitorTranscript")
    api.exec(f"{P}.setTrackMuted({at}, false); return true;"); settle()
    check("a muted track says nothing", quiet == "" and over("projectMonitorTranscript") == L[2]["text"], {"muted": quiet})
    undo(api); undo(api)
    playhead(api, 2.0 + n["dur"] + 1)
    check("beside the clip: nothing", over("projectMonitorTranscript") == "", {"text": over("projectMonitorTranscript")})
    playhead(api, 3.0)
    api.exec("root.transcripts.setOnMonitors(false); return true;"); settle()
    check("off again", over("projectMonitorTranscript") == "" and over("clipMonitorTranscript") == "", {})
    api.exec(f"var m={P}.clipContextMenu; {P}.menuClipId={J(n['id'])}; m.popup(); return true;"); settle()
    m = api.eval(f"(function(){{var m={P}.clipContextMenu; for(var i=0;i<m.count;i++) if(m.itemAt(i).objectName==='menuTranscribe') return m.itemAt(i).enabled; return null}})()")
    check("the clip menu has Transcribe", m is True, {"enabled": m})
    api.exec(f"{P}.clipContextMenu.close(); {P}.selectedClipId={J(n['id'])}; return true;"); settle()
    m = api.eval("(function(){for(var i=0;i<timelineMenu.count;i++){var it=timelineMenu.itemAt(i); if(it.objectName==='menuTranscribeSelected') return it.enabled} return null})()")
    check("the Timeline menu too", m is True, {"enabled": m})
    undo(api)
    api.exec(f"{SM}.openPath({J(item)}, {J(FILE)}, false); return true;"); settle()

    # --- Editing only reads and uses it
    api.exec(f"(function(){{{C.FIND} F({W},'transcriptPanel').editable = false}})(); return true;"); settle()
    api.exec(f"root.transcripts.steps = new Map(); root.transcripts.setLine({J(FILE)}, 0, 'changed in Logging'); return true;"); settle()
    shown = {k: get(api, k, "visible") for k in ("transcriptSearch", "transcriptIn", "transcriptInsert", "transcriptEditInLogging", "transcriptVersion", "transcriptAgain", "transcriptAnother")}
    check("Editing: search, In / Out, Insert and the way to Logging; nothing that makes a text", shown == {"transcriptSearch": True, "transcriptIn": True, "transcriptInsert": True,
          "transcriptEditInLogging": True, "transcriptVersion": False, "transcriptAgain": False, "transcriptAnother": False}, shown)
    press(api, "transcriptLine_1", 0.6, n=2)
    check("a double click does not open the line; a correction made in Logging is not undone here", get(api, "transcriptPanel", "editing") == -1 and get(api, "transcriptPanel", "canUndo") is False, {})
    snap("transcript_editing.png")
    press(api, "transcriptMenuButton"); snap("transcript_editing_menu.png"); xd("key", "Escape"); settle()
    press(api, "transcriptLine_2", 0.6); press(api, "transcriptEditInLogging")
    wait_until(lambda: api.eval(f"{LG}.current") == 2, 20, "the line in Logging")
    check("Edit in Logging: the same file at the same line, paused", api.eval("root.currentWorkspace") == "Logging" and api.eval(f"[{LG}.file, {LG}.engine.playing, {LG}.editable]") == [FILE, False, True], {})
    press(api, "transcriptLine_1", 0.6, n=2, root=LG)
    check("there a double click opens it", api.eval(f"{LG}.editing") == 1, {})
    xd("key", "Escape"); settle()
    pic = [a for a in api.eval(f"{W}.filesOfFolder('')") if a not in more + [FILE]][0]
    api.exec(f"root.currentWorkspace = 'Editing'; {SM}.openPath(Backend.projectBinModel.itemIdForPath({J(pic)}), {J(pic)}, false); return true;"); settle()
    check("a clip without a text: only the way to Logging", get(api, "transcribeInLogging", "visible") is True and get(api, "transcribeButton", "visible") is False and get(api, "transcriptLoadButton", "visible") is False, {})
    top = lambda n, r=W: rect(api, r, n)[1]  # noqa: E731
    check("the hint is at the top of its place, not in the middle", 0 <= top("transcriptHint") - top("transcriptPanel") < 30, {"y": [top("transcriptHint"), top("transcriptPanel")]})
    # the tab is about the clip that is selected on the timeline, and its part of the file
    at = api.eval(LINES + ".lines")[1]["s"]
    api.exec(f"{P}.setActiveTrack('V2'); {P}.insertAtPlayhead({{sourceItemId: {J(item)}, itemName: 'said', itemPath: {J(FILE)}, sourceOffset: {at}, durationSeconds: 6}}, true); return true;"); idle(api)
    cid, off, dur = api.eval(f"(function(){{var m={P}.clipsModel; for(var i=0;i<m.count;i++){{var c=m.get(i); if(c.itemPath==={J(FILE)}) return [c.clipId,c.sourceOffset,c.durationSeconds]}} return null}})()")
    # a clip of the timeline: its part of the text, on the Project Monitor
    api.exec(f"{P}.selectOnly({J(cid)}); return true;"); settle()
    want = [ln["s"] for ln in api.eval(LINES + ".lines") if ln["e"] > off and ln["s"] < off + dur]
    got = api.eval(f"(function(){{{C.FIND} var p=F({W},'transcriptPanel'), o=[]; for(var i=0;i<p.text.lines.length;i++) if(p.inRange(p.text.lines[i])) o.push(p.text.lines[i].s); return [p.file, p.visible, o]}})()")
    check("a clip selected on the timeline: the text of its part, the Project Monitor is back", got == [FILE, True, want] and title() == "" and api.eval(f"{SM}.visible") is False
          and get(api, "transcriptOf", "text") == "Timeline, V2: talk.mp4", {"got": got, "want": want, "of": get(api, "transcriptOf", "text")})
    check("no In / Out, Insert or Append there", [get(api, k, "visible") for k in ("transcriptMarks", "transcriptInsert", "transcriptAppend")] == [False] * 3, {})
    start = api.eval(f"{P}.clipsModel.get({P}.findClipRowById({J(cid)})).startTime")
    pos = lambda: api.eval(f"{W}.timelineEngine.position") / 1000  # noqa: E731
    press(api, "transcriptLine_2", 0.5); idle(api); settle()
    check("a click on a line: the playhead goes to where it is said, the line is the current one", 0 <= pos() - (start + L[2]["s"] - off) < 0.05 and get(api, "transcriptPanel", "current") == 2, {"at": pos(), "want": start + L[2]["s"] - off, "current": get(api, "transcriptPanel", "current")})
    check("heard once: no mark", get(api, "transcriptPlaces_2", "visible") is False, {})
    snap("transcript_follow.png")
    api.exec(f"{P}.insertAtPlayhead({{sourceItemId: {J(item)}, itemName: 'again', itemPath: {J(FILE)}, sourceOffset: {L[2]['s']}, durationSeconds: 2}}, true); {P}.selectOnly({J(cid)}); return true;"); idle(api); settle()
    second = api.eval(f"Math.max.apply(null, {P}.clipsArray().filter(function(c){{return c.itemPath==={J(FILE)}}}).map(function(c){{return c.startTime}}))")
    check("heard twice: marked", find(api, W, "transcriptLine_2", "o.places.length") == 2 and get(api, "transcriptPlaces_2", "visible") is True and get(api, "transcriptPlaces_1", "visible") is False, {})
    press(api, "transcriptPlaces_2"); snap("transcript_places.png"); xd("key", "Down"); xd("key", "Down"); xd("key", "Return"); idle(api); settle()
    check("the list of the places: the second one is selected, the playhead is there", abs(pos() - second) < 0.05 and api.eval(f"{P}.selectedClipId") != cid, {"at": pos(), "want": second})
    # a file of the bin again; the timeline takes the picture back
    api.exec(f"{W}.revealInBin({J(item)}); return true;"); settle()
    check("a file chosen in the bin: the whole text, the Transcript Monitor", title() == "Transcript Monitor: talk.mp4" and get(api, "transcriptPanel", "rangeEnd") == -1, {"title": title()})
    press(api, "transcriptLine_1", 0.5); idle(api)
    was = pos()
    xd("key", "Right"); settle(); idle(api)
    check("the arrow keys move this picture, not the timeline", pos() == was and api.eval(f"{CE}.position") / 1000 > L[1]["s"] + 0.03, {"pos": [was, pos()], "clip": api.eval(f"{CE}.position")})
    snap("transcript_file.png")
    x, y, w, h, _ = rect(api, P, "timelineRuler")
    xd("mousemove", "--sync", int(x + 300), int(y + h - 6)); xd("click", 1); idle(api); settle()
    check("a click on the ruler: the Project Monitor is back, the text stays", title() == "" and get(api, "transcriptPanel", "file") == FILE and get(api, "transcriptInsert", "visible") is True, {"title": title()})
    press(api, "transcriptLine_2", 0.5); idle(api)
    check("a line brings the file's picture back", title() != "", {})
    # what is said, over this picture too: after a click on a line and while it plays
    api.exec("root.transcripts.setOnMonitors(true); return true;"); settle()
    press(api, "transcriptLine_1", 0.5); idle(api); settle()

    def drawn():
        """the box behind the letters is on the screen: [the overlay's own words, how dark the place is]"""
        o = api.eval(f"(function(){{{C.FIND} var o=F({ROOT},'clipMonitorTranscript'), b=o.box, p=o.mapToGlobal(b.x,b.y); return [o.visible?o.text:'', p.x, p.y, b.width, b.height, o.width, o.height]}})()")
        if o[3] < 1:
            return o, None
        raw = lambda: subprocess.run(["import", "-window", "root", "-crop", f"{int(o[3])}x{int(o[4])}+{int(o[1])}+{int(o[2])}", "rgb:-"], capture_output=True, check=True).stdout  # noqa: E731
        with_ = raw()
        api.exec("root.transcripts.setOnMonitors(false); return true;"); settle()
        without = raw()
        api.exec("root.transcripts.setOnMonitors(true); return true;"); settle()
        return o, sum(abs(a - b) for a, b in zip(with_, without)) / max(1, len(with_))
    o, diff = drawn()
    snap("transcript_monitor_text.png")
    check("Show on Monitors: the line is on the Transcript Monitor's picture", title() != "" and o[0] == L[1]["text"] and diff is not None and diff > 10, {"overlay": o, "diff": diff})
    at = lambda t, frame: api.eval(f"root.transcripts.textAt({J(FILE)}, {t}, {frame})")  # noqa: E731
    check("a line that starts within the picture is shown on it", at(L[1]["s"] - 0.02, 0.04) == L[1]["text"] and at(L[1]["s"] - 0.02, 0) != L[1]["text"], {})
    press(api, "transcriptLine_0", 0.5); idle(api); xd("key", "space")
    wait_until(lambda: over("clipMonitorTranscript") == L[1]["text"], 20, "the next line comes while it plays")
    snap("transcript_monitor_playing.png")
    xd("key", "space"); settle()
    check("... also while it plays", title() != "", {})
    api.exec("root.transcripts.setOnMonitors(false); return true;"); settle()
    press(api, "transcriptMonitorButton")
    check("the tab's switch: the Project Monitor", title() == "", {})
    press(api, "transcriptMonitorButton")
    on = title()
    press(api, "transcriptMonitorButton"); off_ = title()
    check("the tab's own switch: there and back", on != "" and off_ == "", {"on": on, "off": off_})
    press(api, "transcriptLine_2", 0.5); press(api, "monitorTabClip")
    check("another tab: the monitor is in its own place", title() == "" and api.eval(f"{SM}.visible && !{SM}.big") is True, {})
    press(api, "monitorTabTranscript")
    api.exec(f"{SM}.openPath(Backend.projectBinModel.itemIdForPath({J(pic)}), {J(pic)}, false); return true;"); settle()
    press(api, "transcribeInLogging")
    check("... which opens it, nothing starts by itself", api.eval("root.currentWorkspace") == "Logging" and api.eval(f"{LG}.file") == pic and api.eval("Speech.running") == "", {})
    api.exec(f"root.transcripts.undo({J(FILE)}); root.currentWorkspace = 'Editing'; return true;"); settle()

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
    press(api, "transcriptOnMonitors", 0.1, root=f"(function(){{{C.FIND} return F({lw},'loggingInfoTabs').parent}})()"); settle()
    check("Show on Monitors in Logging", over("loggingMonitorTranscript") == L[1]["text"], {"text": over("loggingMonitorTranscript")})
    api.exec(f"{LP}.engine.play(); return true;")
    try:
        wait_until(lambda: over("loggingMonitorTranscript") == L[2]["text"], 15, "the next line on the picture while playing")
    except Exception:
        print("LOGGING PLAYER", api.eval(f"[{LP}.engine.position, {LP}.engine.currentPosition(), {LP}.engine.playing, {LP}.engine.isBusy()]"))
        raise
    api.exec(f"{LP}.engine.pause(); return true;"); settle()
    snap("transcript_logging.png")
    check("Logging: the same text, a click goes there; no timeline buttons", get(api, "transcriptInsert", "visible", LP) is False, {})
    print("\nRESULT:", "PASS" if not R.fails else "FAIL " + ", ".join(R.fails))
    return 1 if R.fails else 0


def find_logging(api, lw):
    return f"(function(){{{C.FIND} return F({lw},'loggingInfoTabs')}})()"


if __name__ == "__main__":
    sys.exit(main())
