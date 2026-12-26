#!/usr/bin/env python3
"""transcribe, get_transcript, search_transcripts and the subtitle track tools,
with tests/render_equiv/speech_stub.py in place of the speech model.

Run: tests/mcp/run_mcp_test.sh test_mcp_subtitles.py
"""
import json
import os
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
STUB = os.path.join(HERE, "..", "render_equiv", "speech_stub.py")


def check(cond, what):
    if cond:
        PASSES[0] += 1
        log(f"  ok   {what}")
    else:
        FAILS.append(what)
        log(f"  FAIL {what}")
    return cond


def main():
    d = tempfile.mkdtemp(prefix="subs.", dir=RUN_DIR)
    audio_fixture.media(d)
    I = audio_fixture.ITEMS
    clips = [_clip(d, I, "p", "V1", "mute.mp4", 0.0, 6.0, 0.0), _clip(d, I, "t", "A1", "tone.wav", 1.0, 12.0, 0.0), _clip(d, I, "u", "A1", "tone440.wav", 14.0, 4.0, 0.0)]
    prj = os.path.join(d, "subs.gpucs")
    with open(prj, "w") as f:
        json.dump(_project(d, "subs", "25.00", audio_fixture._bin(d, ["tone.wav", "tone440.wav", "loud.wav", "mute.mp4"]), clips, [_track("V1", "video"), _track("A1", "audio")]), f)
    mcp_env.remove_autosaves(d)
    E = Instance("R").start().wait_mcp()
    c = McpStdioClient(relay_cmd("--pid", str(E.pid)), env=relay_env(), stderr_path=os.path.join(OUT_DIR, "mcp_subs_relay.stderr.log"))
    tone, other = I["tone.wav"], I["tone440.wav"]

    def call(name, /, **args):
        r, e, _ = c.call_tool(name, args)
        if not e:
            probs = schema_check.validate(SCHEMAS[name]["outputSchema"], r)
            if probs:
                check(False, f"{name}: result against its schema {probs[:3]}")
        return r, e

    def raw():
        return E.eval(f"{P}.serializeTimelineState()")

    def refused(want, part, name, /, **args):
        was, undo = raw(), E.eval(f"{P}.undoCount")
        r, e = call(name, **args)
        got = r["error"] if e else {}
        check(e and got["code"] == want and part in got["message"] and raw() == was and E.eval(f"{P}.undoCount") == undo,
              f"refused, nothing changed: {name} {str(args)[:120]} -> {got.get('code')}: {got.get('message', r)}")

    def lines(**a):
        r, _ = call("get_subtitles", **a)
        return r["tracks"][-1].get("lines") if r["tracks"] else None

    try:
        c.initialize(name="claude-code")
        for t in c.list_tools():
            SCHEMAS[t["name"]] = t
        E.load_project(prj, 3)
        E.settle()

        log("== transcripts")
        r, e = call("get_transcript")
        check(not e and sorted((x["name"], x["status"]) for x in r["files"]) == [("loud.wav", "none"), ("tone.wav", "none"), ("tone440.wav", "none")]
              and r["withText"] == 0, f"the files with sound, none has a text ({r})")
        r, e = call("transcribe", what="timeline")
        check(e and r["error"]["code"] == "not_available" and "Settings > AI > Models" in r["error"]["message"], f"no model: said, not downloaded ({r.get('error')})")
        E.exec(f"Speech.setForTests({json.dumps(os.path.abspath(STUB))}); root.transcripts.testing = true; return true;")
        r, e = call("transcribe", itemIds=[tone])
        check(not e and r["started"] == 1 and r["model"] == "whisper-large-v3", f"started and back at once ({r})")
        r, e = call("get_transcript", itemId=tone, wait_s=30)
        text = r.get("text", [])
        check(not e and r["status"] == "ready" and r["complete"] and text[0]["text"].startswith("Good morning") and text[0]["start_s"] == 0.6,
              f"waited for and read ({len(text)} lines)")
        r, e = call("get_transcript", itemId=tone, from_s=5, limit=2)
        check([x["text"] for x in r["text"]] == [x["text"] for x in text if x["end_s"] > 5][:2] and r["next_from_s"] > 5, "a part of it, and where it goes on")
        r, e = call("transcribe", itemIds=[tone])
        check(not e and r["started"] == 0, "one that has a text is left out")
        r, e = call("search_transcripts", query="THE  valley")
        h = r["hits"][0]
        check(r["total"] >= 1 and h["itemId"] == tone and "valley" in h["text"] and h["onTimeline"][0]["trackId"] == "A1"
              and abs(h["onTimeline"][0]["start_s"] - h["start_s"] - 1) < 1e-6, f"search: in the file and on the timeline ({h})")
        r, _ = call("search_transcripts", query="valley hours two", allWords=True)
        check(r["total"] >= 1 and r["filesWithoutTranscript"] == 2, "all words in any order")
        check(call("search_transcripts", query="xylophone")[0]["total"] == 0, "nothing found")
        refused("not_found", "nope", "get_transcript", itemId="nope")
        refused("not_found", "nope", "transcribe", itemIds=["nope"])
        refused("invalid_argument", "No speech model", "transcribe", model="gpt", what="bin")

        log("== subtitles")
        check(call("get_subtitles")[0]["tracks"] == [], "no track at first")
        before = raw()
        r, e = call("create_subtitles")
        check(not e and r["applied"] and r["trackId"] == "S1" and r["undoLabel"] == "AI: Create Subtitles" and len(r["filesWithoutTranscript"]) == 1, f"made from the transcripts ({r})")
        l = lines()
        check(abs(l[0]["start_s"] - 1.6) < 0.03 and l[0]["text"] == text[0]["text"] and all(x["end_s"] <= 13.001 for x in l), f"where the words are heard ({l[0]})")
        call("undo")
        check(raw() == before, "undo")
        call("redo")
        check(lines() == l, "redo")
        undo = E.eval(f"{P}.undoCount")
        r, e = call("edit_subtitles", trackId="S1", set=[{"id": l[0]["id"], "text": "Jó reggelt!"}, {"start_s": 20, "end_s": 21.5, "text": "Vége"}], remove=[l[1]["id"]],
                    name="Magyar", look={"size": 7, "place": "top"})
        now = lines()
        t = call("get_subtitles")[0]["tracks"][0]
        check(not e and now[0]["text"] == "Jó reggelt!" and now[0]["corrected"] and now[-1]["text"] == "Vége" and l[1]["id"] not in [x["id"] for x in now]
              and t["name"] == "Magyar" and t["look"]["size"] == 7 and t["look"]["place"] == "top" and t["look"]["colour"] == "#ffffff", f"several changes at once ({now[0]}, {t['look']})")
        check(E.eval(f"{P}.undoCount") == undo + 1, "one undo step")
        r, e = call("edit_subtitles", trackId="S1", name="Magyar")
        check(not e and r["applied"] is False and E.eval(f"{P}.undoCount") == undo + 1, "nothing new: no undo step")
        E.exec(f"var i = {P}.findClipRowById('t'); {P}.clipsModel.setProperty(i, 'startTime', 2); {P}.checkAllClipNeighbors(); {P}.updateTimelineEngine(); return true;")
        E.settle()
        r, e = call("edit_subtitles", trackId="S1", update=True)
        up = lines()
        check(not e and abs(up[0]["start_s"] - now[0]["start_s"] - 1) < 0.001 and up[0]["text"] == "Jó reggelt!" and up[-1] == now[-1]
              and l[1]["id"] not in [x["id"] for x in up] and r["correctedLinesLost"] == 0, f"update after a clip moved ({up[0]})")
        r, e = call("create_subtitles", name="English", lines=[{"start_s": 1, "end_s": 2, "text": "One"}, {"start_s": 2, "end_s": 3.2, "text": "Two\nrows"}])
        tr = call("get_subtitles")[0]["tracks"]
        check(not e and [(x["name"], x["visible"], x["lineCount"], "lines" in x) for x in tr] == [("Magyar", False, len(up), False), ("English", True, 2, False)]
              and [x["text"] for x in lines(trackId="S2")] == ["One", "Two\nrows"], "a second one from given lines is the one shown")
        call("edit_subtitles", trackId="S1", visible=True)
        check([x["visible"] for x in call("get_subtitles")[0]["tracks"]] == [True, False], "showing one hides the other")
        refused("not_found", "S9", "edit_subtitles", trackId="S9", name="x")
        refused("not_found", "L99", "edit_subtitles", trackId="S2", remove=["L99"])
        refused("invalid_argument", "begins before", "edit_subtitles", trackId="S2", name="x", set=[{"start_s": 1.5, "end_s": 4, "text": "over"}])
        refused("invalid_argument", "begins before", "create_subtitles", lines=[{"start_s": 1, "end_s": 3, "text": "a"}, {"start_s": 2, "end_s": 4, "text": "b"}])
        refused("invalid_argument", "needs start_s", "edit_subtitles", trackId="S2", set=[{"text": "a"}])
        refused("invalid_argument", "#rrggbb", "edit_subtitles", trackId="S2", look={"colour": "red"})
        refused("invalid_argument", "no text", "create_subtitles", lines=[{"start_s": 1, "end_s": 3, "text": " "}])
        refused("invalid_argument", "empty", "search_transcripts", query=" ")
        refused("conflict", "", "edit_subtitles", trackId="S2", name="x", expectedRevision=1)
        E.exec(f"{P}.subtitles.setLocked('S2', true); return true;")
        refused("track_locked", "locked", "edit_subtitles", trackId="S2", remove=["L1"])
        call("delete_subtitle_track", trackId="S2")
        r, e = call("delete_subtitle_track", trackId="S1")
        check(not e and r["applied"] and call("get_subtitles")[0]["tracks"] == [], "deleted")

        check(c.close() == 0, "relay ends")
        check(E.quit() == 0, "the app quits cleanly")
        with open(E.log_path, errors="replace") as f:
            bad = [x for x in f if any(w in x for w in ("TypeError", "ReferenceError", "CRITICAL", "args failed"))]
        check(not bad, f"nothing bad in the log ({bad[:3]})")
    finally:
        if E.proc.poll() is None:
            E.kill()
    log(f"{PASSES[0]} passed, {len(FAILS)} failed")
    for f in FAILS:
        log(f"FAIL: {f}")
    return 1 if FAILS else 0


if __name__ == "__main__":
    sys.exit(main())
