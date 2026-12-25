#!/usr/bin/env python3
"""add_transition / set_transition / remove_transition (MCP tools) against the
rules of the timeline: the right clip slides, in and out points stay, what is
behind follows the Ripple setting, the linked sound goes along, nothing is
overwritten, locked tracks refuse, one undo step.

Run: tests/mcp/run_mcp_test.sh test_mcp_transitions.py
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

FAILS = []
PASSES = [0]
P = "root.timelinePanelRef"
ENG = "root.timelineEngineRef"
SCHEMAS = {}


def check(cond, what):
    if cond:
        PASSES[0] += 1
        log(f"  ok   {what}")
    else:
        FAILS.append(what)
        log(f"  FAIL {what}")
    return cond


def make(d):
    """25 fps. V1: a [0,4) b [4,8) c [8,12), then d [14,18) after a gap, e [18,18.08) f [18.08,20)
    A1: the sound of a b c. A2: x [0,3) y [3,6). V2: g [0,4) h [4,8)."""
    audio_fixture.media(d)
    I = audio_fixture.ITEMS
    C = lambda *a, **k: _clip(d, I, *a, **k)   # noqa: E731
    clips = []
    for i, n in enumerate("abc"):
        clips += [C(n, "V1", "av.mp4", 4.0 * i, 4.0, 1.0, n + "s", "l" + n), C(n + "s", "A1", "av.mp4", 4.0 * i, 4.0, 1.0, n, "l" + n)]
    clips += [C("d", "V1", "mute.mp4", 14.0, 4.0, 0.0), C("e", "V1", "mute.mp4", 18.0, 0.04, 0.0), C("f", "V1", "mute.mp4", 18.04, 2.0, 0.0),
              C("x", "A2", "tone.wav", 0.0, 3.0, 0.0), C("y", "A2", "tone440.wav", 3.0, 3.0, 0.0),
              C("g", "V2", "mute.mp4", 0.0, 4.0, 0.0), C("h", "V2", "mute.mp4", 4.0, 4.0, 0.0)]
    p = os.path.join(d, "trans.gpucs")
    with open(p, "w") as f:
        json.dump(_project(d, "trans", "25.00", audio_fixture._bin(d, ["tone.wav", "tone440.wav", "av.mp4", "mute.mp4"]), clips,
                           [_track("V2", "video"), _track("V1", "video"), _track("A1", "audio"), _track("A2", "audio")]), f, indent=2)
    return p, len(clips)


def state(E):
    s = json.loads(E.eval(f"{P}.serializeTimelineState()"))
    return {c["clipId"]: c for c in s["clips"]}


def starts(E, *ids):
    s = state(E)
    return [round(s[i]["startTime"], 3) for i in ids]


def cuts(s):
    return {i: (round(c["sourceOffset"], 4), round(c["durationSeconds"], 4)) for i, c in s.items()}


def marks(s):
    return {i: (c["startTime"], c["durationSeconds"], c.get("hasTransition", False), c["transitionDuration"] if c.get("hasTransition") else 0,
                c.get("transitionType") if c.get("hasTransition") else "", c.get("transitionBorder", 0), c.get("transitionInvert", False))
            for i, c in s.items()}


def places(s):
    return {i: (round(m[0], 6), round(m[1], 6), *m[2:5]) for i, m in marks(s).items()}


def idle(E):
    wait_until(lambda: E.eval(f"{ENG} && {ENG}.commitStats().inFlight === false && !{ENG}.isSeeking()"), 30, "engine idle")


def main():
    d = tempfile.mkdtemp(prefix="trans.", dir=RUN_DIR)
    prj, n = make(d)
    mcp_env.remove_autosaves(d)
    E = Instance("R").start().wait_mcp()
    c = McpStdioClient(relay_cmd("--pid", str(E.pid)), env=relay_env(), stderr_path=os.path.join(OUT_DIR, "mcp_trans_relay.stderr.log"))

    def call(name, **args):
        r, e, _ = c.call_tool(name, args)
        if not e:
            probs = schema_check.validate(SCHEMAS[name]["outputSchema"], r)
            if probs:
                check(False, f"{name}: result against its schema {probs[:3]}")
        idle(E)
        return r, e

    def refused(want, part, name, **args):
        was, undo = marks(state(E)), E.eval(f"{P}.undoCount")
        r, e = call(name, **args)
        got = r["error"] if e else {}
        check(e and got["code"] == want and part in got["message"] and marks(state(E)) == was and E.eval(f"{P}.undoCount") == undo,
              f"refused, nothing changed: {name} {args} -> {got.get('code')}: {got.get('message', r)}")

    def ripple(mode):
        E.exec(f"{P}.rippleEditEnabled = {str(mode != 'off').lower()}; {P}.rippleAllTracks = {str(mode == 'all').lower()}; return true;")

    try:
        c.initialize(name="claude-code")
        for t in c.list_tools():
            SCHEMAS[t["name"]] = t
        E.load_project(prj, n)
        E.settle()
        idle(E)
        ripple("off")
        E.exec('Backend.setSetting("editing/defaultTransitionDuration", 1.0); return true;')
        orig = state(E)
        nicks = E.eval(f"{P}.availableTransitionTypes.map(function(t) {{ return t.nick }})")
        types = SCHEMAS["add_transition"]["inputSchema"]["properties"]["type"]["enum"]
        check(set(nicks) | {"dissolve"} == set(types) == set(SCHEMAS["set_transition"]["inputSchema"]["properties"]["type"]["enum"]),
              f"the schema knows the types of the UI ({len(types)})")

        log("== add")
        undo = E.eval(f"{P}.undoCount")
        r, e = call("add_transition", clipId="a")
        t = r.get("transition", {})
        check(not e and r["applied"] and t["type"] == "dissolve" and t["duration_s"] == 1 and t["duration_frames"] == 25 and t["start_s"] == 3
              and t["end_s"] == 4 and t["toClipId"] == "b" and r["linkedTransition"]["transitionId"] == "as" and r["linkedTransition"]["type"] == "crossfade"
              and r["linkedTransition"]["toClipId"] == "bs" and r["undoLabel"].startswith("AI: "), f"default length, with the linked sound ({t})")
        check(sorted((m["clipId"], m["oldStart_s"], m["start_s"]) for m in r["moved"]) == [("b", 4, 3), ("bs", 4, 3)] and r["ripple"] == "off"
              and starts(E, "a", "b", "bs", "c", "d") == [0, 3, 3, 8, 14], f"the right clip slides, Ripple off: the rest stays ({r['moved']})")
        check(cuts(state(E)) == cuts(orig) and E.eval(f"{P}.undoCount") == undo + 1, "in and out points stay; one undo step")
        done = marks(state(E))
        call("undo")
        check(marks(state(E))["b"][0] == 4 and not state(E)["a"].get("hasTransition"), "undo")
        call("redo")
        check(marks(state(E)) == done, "redo")
        call("undo")
        ripple("track")
        undo = E.eval(f"{P}.undoCount")
        r, e = call("add_transition", clipId="a", toClipId="b", type="clock-cw12", duration_frames=10, border=20000, invert=True)
        t = r.get("transition", {})
        s = state(E)
        check(not e and (t["type"], t["border"], t["invert"], t["duration_s"]) == ("clock-cw12", 20000, True, 0.4)
              and s["as"]["transitionType"] == "crossfade" and round(s["as"]["transitionDuration"], 3) == 0.4, f"a wipe with length, border, direction ({t})")
        check(starts(E, "b", "c", "cs", "d", "f") == [3.6, 7.6, 7.6, 13.6, 17.64] and starts(E, "y", "h") == [3, 4]
              and {"b", "bs", "c", "cs", "d", "e", "f"} == {m["clipId"] for m in r["moved"]} and r["ripple"] == "track", "Ripple: the track behind it follows")
        check(E.eval(f"{P}.undoCount") == undo + 1, "one undo step")
        lt, _, _ = c.call_tool("list_transitions", {"trackId": "V1"})
        check([(x["transitionId"], x["type"], x["border"], x["invert"], x["duration_s"]) for x in lt["transitions"]] == [("a", "clock-cw12", 20000, True, 0.4)],
              "list_transitions agrees")

        log("== change")
        undo = E.eval(f"{P}.undoCount")
        was = marks(state(E))
        r, e = call("set_transition", clipId="a", duration_s=0.8, type="bar-wipe-lr", border=0, invert=False)
        t = r.get("transition", {})
        check(not e and (t["type"], t["border"], t["invert"], t["duration_s"]) == ("bar-wipe-lr", 0, False, 0.8) and starts(E, "b", "bs", "c") == [3.2, 3.2, 7.2]
              and round(state(E)["as"]["transitionDuration"], 3) == 0.8 and E.eval(f"{P}.undoCount") == undo + 1 and cuts(state(E)) == cuts(orig),
              f"length, type and look in one undo step ({t})")
        call("undo")
        check(marks(state(E)) == was, "undo")
        call("redo")
        r, e = call("set_transition", clipId="a", border=65536)
        check(not e and r["transition"]["border"] == 65536 and r["transition"]["type"] == "bar-wipe-lr" and r["moved"] == [], "only the border: nothing moves")
        undo = E.eval(f"{P}.undoCount")
        r, e = call("set_transition", clipId="a", border=65536, duration_s=0.8)
        check(not e and r["applied"] is False and E.eval(f"{P}.undoCount") == undo, "nothing new: no undo step")
        r, e = call("set_transition", clipId="a", type="dissolve")
        check(not e and r["transition"]["type"] == "dissolve" and "border" not in r["transition"], "back to a dissolve")
        r, e = call("set_transition", clipId="a", duration_s=30)
        check(not e and r["transition"]["duration_frames"] == 99 and "shortened" in str(r["warnings"]), f"too long is shortened, and said ({r.get('warnings')})")
        call("undo")

        log("== remove")
        ripple("off")
        r, e = call("remove_transition", clipId="a")
        got = "Ripple" in str(r) if e else False
        check(e and got and state(E)["a"]["hasTransition"], f"no room to go back without Ripple: refused with the reason ({r.get('error', {}).get('message')})")
        r, e = call("remove_transition", clipId="a")
        check(e, "and the same a second time")
        r, e = call("set_transition", clipId="a", duration_s=0.2, type="barnvee-u")
        check(e and state(E)["a"]["transitionType"] == "dissolve", "a shorter one that has no room changes nothing, not even the type")
        ripple("track")
        r, e = call("remove_transition", clipId="a")
        check(not e and "transition" not in r and places(state(E)) == places(orig), f"with Ripple everything is as it was ({len(r.get('moved', []))} moved)")
        done = marks(state(E))
        call("undo")
        check(state(E)["a"]["hasTransition"], "undo")
        call("redo")
        check(marks(state(E)) == done, "redo")

        log("== an audio track, Ripple on all tracks")
        r, e = call("add_transition", clipId="x", duration_s=0.4)
        check(not e and r["transition"]["type"] == "crossfade" and starts(E, "y", "b") == [2.6, 4], "a crossfade of two sounds")
        refused("invalid_argument", "always a crossfade", "set_transition", clipId="x", type="iris-rect")
        call("undo")
        refused("invalid_argument", "always a crossfade", "add_transition", clipId="x", type="iris-rect")
        ripple("all")
        r, e = call("add_transition", clipId="b", duration_s=0.48)
        check((not e and r["ripple"] == "all" and starts(E, "c", "d") == [7.52, 13.52]) or (e and "Cannot" in r["error"]["message"]),
              f"Ripple on all tracks ({r.get('error', {}).get('message', 'moved ' + str([m['clipId'] for m in r.get('moved', [])]))})")
        if not e:
            call("undo")

        log("== refusals")
        ripple("off")
        refused("not_found", "nope", "add_transition", clipId="nope")
        refused("not_found", "nope", "add_transition", clipId="a", toClipId="nope")
        refused("invalid_argument", "The clip after a is b, not c", "add_transition", clipId="a", toClipId="c")
        refused("invalid_argument", "gap of 2 s", "add_transition", clipId="c")
        refused("invalid_argument", "No clip follows f", "add_transition", clipId="f")
        refused("invalid_argument", "too short", "add_transition", clipId="d", toClipId="e")
        refused("invalid_argument", "border and invert are for wipes", "add_transition", clipId="a", border=100)
        refused("invalid_argument", "only one", "add_transition", clipId="a", duration_s=1, duration_frames=20)
        refused("invalid_argument", "type", "add_transition", clipId="a", type="swirl")
        refused("invalid_argument", "border", "add_transition", clipId="a", type="iris-rect", border=70000)
        refused("not_found", "no transition", "set_transition", clipId="a", type="iris-rect")
        refused("not_found", "no transition", "remove_transition", clipId="a")
        refused("conflict", "", "add_transition", clipId="a", expectedRevision=1)
        call("add_transition", clipId="a", duration_s=0.4)
        refused("invalid_argument", "already has", "add_transition", clipId="a")
        refused("invalid_argument", "Nothing to change", "set_transition", clipId="a")
        refused("invalid_argument", "border and invert are for wipes", "set_transition", clipId="a", invert=True)
        E.exec(f"{P}.setTrackLocked('A1', true); return true;")
        locked = E.eval(f"{P}.isClipLocked('a')")
        if check(locked is True, "track of the linked sound locked"):
            refused("track_locked", "locked", "set_transition", clipId="a", duration_s=0.8)
            refused("track_locked", "locked", "set_transition", clipId="a", type="iris-rect")
            refused("track_locked", "locked", "remove_transition", clipId="a")
            E.exec(f"{P}.setTrackLocked('A1', false); return true;")
            ripple("track")
            call("remove_transition", clipId="a")
            E.exec(f"{P}.setTrackLocked('A1', true); return true;")
            refused("track_locked", "locked", "add_transition", clipId="a")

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
