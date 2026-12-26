#!/usr/bin/env python3
"""Edit > Find in Transcripts...: what is said in every file of the Project Bin.

  1  Ctrl+Shift+F opens it; capitals and accents do not matter, the found words are lit;
     words in any order; how many lines, how many files have no transcript yet
  2  a click on a line: its file is in the Clip Monitor there, with its Transcript, and
     selected in the bin; the timecode button takes the playhead to where it is heard
  3  the arrow keys walk the lines; a text that changes is searched again

Run through run_app.sh, see tests/manifest.py ("transcript-search").
"""
import json
import os
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from test_app_clip_monitor import SM, CE, E, P, R, T, GcsApi, check, find, idle, rect, settle, snap, wait_until, xd  # noqa: E402

J = json.dumps
W = "transcriptSearchWindow"
WC = W + ".contentItem"
M = "Backend.projectBinModel"
SRT = {
    "one.mp4": "1\n00:00:01,000 --> 00:00:02,500\nJó reggelt a hegyről\n\n2\n00:00:04,000 --> 00:00:06,000\nItt a patak & a híd\n",
    "two.mp4": "1\n00:00:03,000 --> 00:00:05,000\nA PATAK mellett reggelizünk\n",
}


def press(api, name, root=WC):
    x, y, w, h, vis = rect(api, root, name)
    assert vis, name + " is not visible"
    xd("mousemove", "--sync", int(x + w / 2), int(y + h / 2))
    xd("click", 1)
    settle()


def ask(api, words):
    api.exec(f"var f=(function(){{function F(o){{if(o.objectName==='transcriptSearchField')return o;for(var i=0;i<o.children.length;i++){{var r=F(o.children[i]);if(r)return r}}return null}}return F({WC})}})(); f.forceActiveFocus(); f.selectAll(); return true;")
    settle()
    xd("type", "--delay", 15, words)
    wait_until(lambda: find(api, WC, "transcriptSearchField", "o.text") == words, 10, "typed")
    # (searched 200 ms after the last letter)
    wait_until(lambda: api.eval(f"JSON.stringify({W}.result) === {P}.transcriptCommand(JSON.stringify({{'do':'search',query:{J(words)},allWords:false,limit:500}})) || {W}.result.hits.length") is not False, 5, "searched")
    import time
    time.sleep(0.4)


def hits(api):
    return [(h["name"], h["start_s"]) for h in api.eval(W + ".result.hits")]


def main():
    api = GcsApi(timeout=90)
    wait_until(lambda: api.eval(f"!!(editingWorkspaceLoader.item && {P})") is True, 60, "workspace")
    T.load_fixture(api, "ts")
    item = {}
    for name, srt in SRT.items():
        f = os.path.join(R.WORK, name)
        subprocess.run(["ffmpeg", "-v", "error", "-y", "-f", "lavfi", "-i", "testsrc2=size=640x360:rate=25:duration=10", "-f", "lavfi", "-i", "sine=300:duration=10",
                        "-af", "volume=0.01", "-c:v", "libx264", "-preset", "ultrafast", "-pix_fmt", "yuv420p", "-c:a", "aac", f], check=True)
        open(f + ".srt", "w").write(srt)
        api.exec(f"{M}.addFile({J(f)}); return true;")
        wait_until(lambda: api.eval(f"{M}.itemIdForPath({J(f)})") != "", 30, "import")
        wait_until(lambda: api.eval(f"{M}.itemHasAudio({M}.itemIdForPath({J(f)}))") is True, 30, "its sound is known")
        api.exec(f"root.transcripts.loadSubtitles({J(f)}, {J(f + '.srt')}); return true;")
        item[name] = api.eval(f"{M}.itemIdForPath({J(f)})")
    settle()

    xd("key", "ctrl+shift+f")
    wait_until(lambda: api.eval(W + ".visible && " + W + ".active") is True, 10, "the window opens with Ctrl+Shift+F")
    check("nothing asked, nothing found", hits(api) == [], {})
    ask(api, "patak")
    check("found in both files, capitals do not matter", sorted(hits(api)) == [("one.mp4", 4), ("two.mp4", 3)], {"hits": hits(api)})
    count = find(api, WC, "transcriptSearchCount", "o.text")
    check("how many, and how many files have no text", count.startswith("2 lines") and "no transcript yet" in count, {"text": count})
    one = [h[0] for h in hits(api)].index("one.mp4")
    lit = api.eval(f"{W}.lit({W}.result.hits[{one}].text)")
    check("the word is lit, the rest is plain text", lit == 'Itt a <b><font color="#ffd479">patak</font></b> &amp; a híd', {"lit": lit})
    snap("transcript_search.png")
    ask(api, "hegyrol")
    check("accents do not matter", hits(api) == [("one.mp4", 1)], {"hits": hits(api)})
    ask(api, "hegyrol jo")
    check("as they follow each other", hits(api) == [], {"text": find(api, WC, "transcriptSearchCount", "o.text")})
    press(api, "transcriptSearchAllWords")
    check("all words in any order", hits(api) == [("one.mp4", 1)], {"hits": hits(api)})
    press(api, "transcriptSearchAllWords")

    ask(api, "patak")
    press(api, f"transcriptHit_{one}")
    wait_until(lambda: api.eval(f"{CE}.isBusy()") is False and abs(api.eval(f"{CE}.position") - 4000) < 60, 15, "the Clip Monitor is there")
    check("the file is in the Clip Monitor at the line, paused", api.eval(f"{CE}.currentFile").endswith("one.mp4") and api.eval(f"{CE}.playing") is False, {"file": api.eval(f"{CE}.currentFile"), "ms": api.eval(f"{CE}.position")})
    check("its Transcript is open", find(api, SM, "transcriptPanel", "o.visible && o.file.indexOf('one.mp4') > 0") is True, {})
    check("the window stays open", api.eval(W + ".visible") is True, {})
    api.exec(f"{W}.requestActivate(); return true;"); settle()
    xd("key", "Up" if one else "Down")
    wait_until(lambda: api.eval(f"{CE}.isBusy()") is False and api.eval(f"{CE}.currentFile").endswith("two.mp4") and abs(api.eval(f"{CE}.position") - 3000) < 60, 15, "the arrow key takes the next one")
    check("the arrow keys walk the lines", True, {})

    # where the timeline has it
    n0 = api.eval(f"{P}.clipsModel.count")
    tail = api.eval(f"Math.max.apply(null, {P}.clipsArray().map(function(c){{return c.startTime+c.durationSeconds}}))")
    api.exec(f"{SM}.openPath({J(item['two.mp4'])}, {J(os.path.join(R.WORK, 'two.mp4'))}, false); return true;")
    wait_until(lambda: api.eval(f"{CE}.isBusy()") is False and api.eval(f"{CE}.duration") > 0, 15, "load"); settle()
    api.exec(f"{SM}.insertAtPlayhead(null, true); return true;")
    wait_until(lambda: api.eval(f"{P}.clipsModel.count") > n0, 15, "on the timeline"); idle(api)
    api.exec(f"{W}.find(); return true;"); settle()
    two = [h[0] for h in hits(api)].index("two.mp4")
    place = api.eval(f"{W}.result.hits[{two}].onTimeline")
    check("the line knows where it is heard", len(place) == 1 and abs(place[0]["start_s"] - tail - 3) < 0.05, {"onTimeline": place})
    press(api, f"transcriptHitPlace_{two}_0")
    wait_until(lambda: abs(api.eval(f"{E}.position") / 1000 - place[0]["start_s"]) < 0.06, 15, "the playhead goes there")
    check("the button takes the playhead there", True, {"s": place[0]["start_s"]})

    api.exec(f"root.transcripts.remove({J(os.path.join(R.WORK, 'one.mp4'))}); return true;")
    wait_until(lambda: [h[0] for h in hits(api)] == ["two.mp4"], 5, "searched again")
    check("a text that changes is searched again", True, {})
    api.exec(f"{W}.requestActivate(); return true;"); settle()
    xd("key", "Escape"); settle()
    check("Esc closes it", api.eval(W + ".visible") is False, {})
    print("\nRESULT:", "PASS" if not R.fails else "FAIL " + ", ".join(R.fails))
    return 1 if R.fails else 0


if __name__ == "__main__":
    sys.exit(main())
