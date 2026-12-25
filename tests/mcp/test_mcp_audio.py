#!/usr/bin/env python3
"""analyze_audio (MCP tool): loudness, clipping, silences and beats of files,
clips and the mix, checked against signals with known answers, ffmpeg's EBU
R128 meter and the app's own export.

Run: tests/mcp/run_mcp_test.sh test_mcp_audio.py [--long]
--long: only the 10 minute file and timeline: speed, progress, cancelling, playback.
"""
import json
import os
import re
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

import mcp_env  # noqa: E402
from mcp_env import Instance, log, relay_cmd, relay_env, wait_until, OUT_DIR, RUN_DIR  # noqa: E402
from mcp_stdio_client import McpStdioClient  # noqa: E402
import audio_fixture  # noqa: E402
import schema_check  # noqa: E402

FAILS = []
PASSES = [0]
P = "root.timelinePanelRef"
ENG = "root.timelineEngineRef"
SCHEMA = {}
SLOWEST = [0.0]


def check(cond, what):
    if cond:
        PASSES[0] += 1
        log(f"  ok   {what}")
    else:
        FAILS.append(what)
        log(f"  FAIL {what}")
    return cond


def near(a, b, tol):
    return a is not None and b is not None and abs(a - b) <= tol


def no_criticals(E, when):
    with open(E.log_path, errors="replace") as f:
        crit = [x for x in f if "CRITICAL" in x or "GLib-GObject-WARNING" in x]
    check(not crit, f"no GLib criticals {when} ({crit[:3]})")


def analyze(c, timeout=60, **args):
    d, e, _ = c.call_tool("analyze_audio", args, timeout=timeout)
    if not e:
        probs = schema_check.validate(SCHEMA["o"], d) if hasattr(schema_check, "validate") else []
        if probs:
            check(False, f"analyze_audio {args}: result against its schema {probs[:3]}")
    return d, e


def edit(c, name, args):
    d, e, _ = c.call_tool(name, args)
    if e:
        check(False, f"{name} {args}: {d}")


def code(d):
    return (d or {}).get("error", {}).get("code")


def ebur128(path):
    r = subprocess.run(["ffmpeg", "-nostats", "-i", path, "-filter_complex", "ebur128=peak=true", "-f", "null", "-"],
                       capture_output=True, text=True).stderr
    r = r[r.rindex("Summary:"):]
    return [float(re.search(p, r).group(1)) for p in (r"I:\s+(-?[\d.]+) LUFS", r"LRA:\s+([\d.]+) LU", r"Peak:\s+(-?[\d.]+) dBFS")]


def engine_idle(E):
    wait_until(lambda: E.eval(f"{ENG} && {ENG}.commitStats().inFlight === false && !{ENG}.isSeeking()"), 30, "engine idle")


def files_section(c, d):
    log("== files of the bin")
    I = audio_fixture.ITEMS
    r, e = analyze(c, binItemId=I["tone.wav"])
    L = r["loudness"]
    # a stereo sine reads its own level
    check(not e and near(L["integrated_LUFS"], -20, 0.5) and near(L["truePeak_dBTP"], -20, 0.3) and r["target"]["kind"] == "bin_item"
          and r["measured"] == "source" and near(r["range"]["duration_s"], 20, 0.001), f"1 kHz at -20 dBFS is -20 LUFS ({L})")
    check(r["clipping"]["total"] == 0 and r["silences"]["total"] == 0 and "beats" not in r and len(L["curve"]["values_LUFS"]) <= 60
          and all(near(v, -20, 0.1) for v in L["curve"]["values_LUFS"]), "no clipping, no silence, a flat curve; beats only when asked for")
    for n in ("moving.wav", "click140.m4a", "clipped.wav"):
        r, _ = analyze(c, binItemId=I[n], include=["loudness"])
        L, ref = r["loudness"], ebur128(os.path.join(d, n))
        check(near(L["integrated_LUFS"], ref[0], 0.3) and near(L["range_LU"], ref[1], 0.6) and near(L["truePeak_dBTP"], ref[2], 0.4),
              f"{n}: same as ffmpeg's meter ({L['integrated_LUFS']}, {L['range_LU']}, {L['truePeak_dBTP']} / {ref})")
    r, _ = analyze(c, binItemId=I["clipped.wav"])
    k, s = r["clipping"], r["silences"]
    check(k["total"] == 1 and near(k["ranges"][0]["start_s"], 2, 0.01) and near(k["ranges"][0]["end_s"], 3, 0.01)
          and k["ranges"][0]["channels"] == ["right"] and near(k["ranges"][0]["peak_dBFS"], 0, 0.01) and "overFullScale" not in k,
          f"the clipped second is found, right channel ({k})")
    check(s["total"] == 1 and near(s["ranges"][0]["start_s"], 5, 0.002) and near(s["ranges"][0]["end_s"], 6.5, 0.002)
          and s["ranges"][0]["start_frame"] == 125 and s["ranges"][0]["start_tc"] == "00:00:05:00" and near(s["totalDuration_s"], 1.5, 0.01),
          f"the gap is found ({s['ranges']})")
    r, _ = analyze(c, binItemId=I["marks.wav"], from_s=5, to_frame=300, include=["silences"], silenceMin_s=0.9)
    s = r["silences"]
    check(s["total"] == 2 and near(s["ranges"][0]["start_s"], 6, 0.002) and near(s["ranges"][1]["start_s"], 11, 0.002)
          and near(s["ranges"][1]["end_s"], 12, 0.002) and near(r["range"]["end_s"], 12, 1e-6), f"range 5 - 12 s of a file, times in the file ({s})")
    p1, _ = analyze(c, binItemId=I["marks.wav"], include=["silences"], limit=1)
    p2, _ = analyze(c, binItemId=I["marks.wav"], include=["silences"], limit=1, offset=p1["silences"]["nextOffset"] or 0)
    check(p1["silences"]["nextOffset"] == 1 and p1["silences"]["total"] == 2 and p2["silences"]["ranges"][0]["start_frame"] == 275
          and p2["silences"]["nextOffset"] is None and p2["cached"], "paging of the lists, the second page from the cache")

    log("== beats")
    for n, bpm, first in (("click97.wav", 97, 0.4), ("click140.m4a", 140, 0.5)):
        r, _ = analyze(c, binItemId=I[n], include=["beats"], limit=500)
        b = r["beats"]
        true = [first + i * 60 / bpm for i in range(200)]
        worst = max((min(abs(t - x) for x in true) for t in b["times_s"]), default=9)
        check(b["reliable"] and near(b["tempo_BPM"], bpm, bpm * 0.01) and worst < 0.03 and b["total"] == len(b["times_s"]) > 50
              and b["frames"][3] == round(b["times_s"][3] * 25) and b["downbeats"] is None,
              f"{n}: {b['tempo_BPM']} BPM, {b['total']} beats, worst {worst * 1000:.0f} ms, confidence {b['confidence']}")
    for n in ("noise.wav", "tone.wav", "moving.wav"):
        r, _ = analyze(c, binItemId=I[n], include=["beats"])
        b = r["beats"]
        check(not b["reliable"] and b["times_s"] == [] and b["tempo_BPM"] is None and b["confidence"] < 0.5, f"{n}: no beats ({b['confidence']})")


def clip_section(c, E):
    log("== clips")
    r, e = analyze(c, clipId="m1")
    s = r["silences"]["ranges"]
    # file gaps 6 - 7 and 11 - 13; the clip starts at 34 with 5 s of the file cut away
    check(not e and [round(x["start_s"], 2) for x in s] == [35, 40] and [round(x["sourceStart_s"], 2) for x in s] == [6, 11]
          and near(s[1]["end_s"], 42, 0.002) and near(s[1]["sourceEnd_s"], 13, 0.002) and s[0]["start_frame"] == 875
          and near(r["range"]["start_s"], 34, 1e-6) and near(r["range"]["sourceStart_s"], 5, 1e-6) and near(r["range"]["duration_s"], 10, 0.001),
          f"trimmed clip: timeline and source times ({s})")
    r, _ = analyze(c, clipId="m1", from_s=36, to_s=41, include=["silences"])
    s = r["silences"]["ranges"]
    check(len(s) == 1 and near(s[0]["start_s"], 40, 0.002) and near(s[0]["end_s"], 41, 0.002) and near(r["range"]["sourceStart_s"], 7, 1e-6),
          f"part of a clip in timeline time ({s})")
    r, _ = analyze(c, clipId="c1", include=["beats"])
    b = r["beats"]
    true = [10 - 2 + 0.4 + i * 60 / 97 for i in range(200)]
    check(b["reliable"] and max(min(abs(t - x) for x in true) for t in b["times_s"]) < 0.03
          and near(b["times_s"][2] - b["sourceTimes_s"][2], 8, 1e-3) and near(b["tempo_BPM"], 97, 0.97), f"beats of a trimmed clip ({b['tempo_BPM']})")
    r, e = analyze(c, clipId="vv", include=["loudness"])
    check(not e and r["target"]["audioClipId"] == "av" and near(r["loudness"]["integrated_LUFS"], -20, 0.5),
          f"the picture of a linked pair gives its sound ({r.get('target')})")
    edit(c, "add_effect", {"clipIds": ["t1"], "effect": {"type": "volume", "params": {"volume": 0.5}}})
    engine_idle(E)
    r, _ = analyze(c, clipId="t1", include=["loudness"])
    m, _ = analyze(c, timeline=True, from_s=5, to_s=8, include=["loudness"])
    check(near(r["loudness"]["integrated_LUFS"], -20, 0.3) and len(r["warnings"]) == 1 and near(m["loudness"]["integrated_LUFS"], -26, 0.3),
          f"a clip is its source, the mix has its effect ({r['loudness']['integrated_LUFS']}, {m['loudness']['integrated_LUFS']}, {r['warnings']})")
    edit(c, "undo", {})
    engine_idle(E)


def lufs(c, a, b):
    r, e = analyze(c, timeline=True, from_s=a, to_s=b, include=["loudness"])
    return None if e else r["loudness"]["integrated_LUFS"]


def export(E, out):
    from_app = f"""
        var te = {ENG};
        var s = {{format: "MKV", codec: "H.264", resolution: "320x180", framerate: "25 fps", bitrate: 5, gpuEncoder: "cpu", quality: "",
                  projectDir: {json.dumps(os.path.dirname(out))}, canvasWidth: te.canvasWidth, canvasHeight: te.canvasHeight, glTimeline: te.glMode}};
        return Backend.renderEngine.startRender({json.dumps(out)}, root.getTimelineClipsForRender(), root.getTimelineDurationForRender(), s);"""
    E.exec(from_app)
    wait_until(lambda: E.eval("Backend.renderEngine.activeJobCount === 0 && Backend.renderEngine.queuedJobCount === 0") is True, 120, "export")


def mix_section(c, E, d):
    log("== the mix of the timeline")
    r, e = analyze(c, timeline=True)
    check(not e and r["measured"] == "mix" and r["target"]["timelineId"] == "tl1" and near(r["range"]["duration_s"], 44, 0.001),
          f"the whole timeline ({r['range']}, {r['analysisTime_s']} s)")
    s = [(round(x["start_s"], 1), round(x["end_s"], 1)) for x in r["silences"]["ranges"]]
    check((8.0, 10.3) in s and (29.0, 30.0) in s and (32.0, 34.0) in s and (35.0, 36.0) in s, f"gaps between and inside clips ({s})")
    o = r["clipping"]["overFullScale"]
    check(o["total"] == 1 and near(o["ranges"][0]["start_s"], 30, 0.01) and near(o["ranges"][0]["end_s"], 32, 0.01)
          and near(o["ranges"][0]["peak_dBFS"], 3.02, 0.1) and o["samples"] > 1000 and near(r["loudness"]["truePeak_dBTP"], 3.02, 0.15),
          f"two tones of -3 dBFS add up to +3 dBFS, seen before the limit ({o})")
    # Without the 2 seconds the export cuts off at full scale.
    edit(c, "set_track", {"trackId": "A3", "muted": True})
    engine_idle(E)
    export(E, os.path.join(d, "mix.mkv"))
    r, _ = analyze(c, timeline=True, to_s=32, curvePoints=32)
    b, e, _ = c.call_tool("import_media", {"paths": [os.path.join(d, "mix.mkv")]})
    items, _, _ = c.call_tool("list_bin_items", {})
    x, e = analyze(c, binItemId=next(i["itemId"] for i in items["items"] if i["name"] == "mix.mkv"), to_s=32, curvePoints=32)
    if check(not e, f"the export measured as a file ({x if e else 'ok'})"):
        mine, his = r["loudness"]["curve"]["values_LUFS"], x["loudness"]["curve"]["values_LUFS"]
        diff = [(i, p, q) for i, (p, q) in enumerate(zip(mine, his)) if (p or -80) > -50 or (q or -80) > -50]
        worst = max(diff, key=lambda t: abs((t[1] or -80) - (t[2] or -80)))
        check(len(diff) > 25 and abs((worst[1] or -80) - (worst[2] or -80)) < 0.5 and r["clipping"]["overFullScale"]["total"] == 0,
              f"the mix is as loud as the exported file in every second (worst {worst}; {r['loudness']['integrated_LUFS']} / {x['loudness']['integrated_LUFS']})")
    r, _ = analyze(c, timeline=True)
    check(near(r["range"]["end_s"], 44, 0.001) and near(r["silences"]["ranges"][-1]["end_s"], 44, 0.001),
          "a muted track is silent, the timeline keeps its length")
    edit(c, "set_track", {"trackId": "A3", "muted": False})
    base = lufs(c, 5, 8)
    edit(c, "set_track", {"trackId": "A1", "volume": 0.5})
    half = lufs(c, 5, 8)
    edit(c, "set_track", {"trackId": "A1", "volume": 1.0})
    edit(c, "set_track", {"trackId": "A1", "pan": -1.0})
    left, _ = analyze(c, timeline=True, from_s=5, to_s=8)
    edit(c, "set_track", {"trackId": "A1", "pan": 0.0})
    edit(c, "set_track", {"trackId": "A3", "solo": True})
    solo = lufs(c, 5, 8)
    edit(c, "set_track", {"trackId": "A3", "solo": False})
    check(near(base, -20, 0.3) and near(half, -26.02, 0.3) and solo is None, f"track volume and solo ({base}, {half}, {solo})")
    check(left["loudness"]["integrated_LUFS"] is not None and near(left["loudness"]["integrated_LUFS"], -23, 0.5), f"pan to one side ({left['loudness']['integrated_LUFS']})")
    # linear crossfade of two different tones: 3 dB less in its middle
    r, _ = analyze(c, timeline=True, from_s=23, to_s=28, include=["loudness"], curvePoints=50)
    v = r["loudness"]["curve"]["values_LUFS"]
    check(r["loudness"]["curve"]["step_s"] == 0.1 and near(v[5], -20, 0.4) and near(v[45], -20.6, 0.8) and near(min(v), -23, 0.7)
          and 23 <= v.index(min(v)) <= 27, f"crossfade ({v[18:32]})")

    log("== a timeline inside a timeline")
    n, e, _ = c.call_tool("create_timeline", {"name": "Outer"})
    engine_idle(E)
    one = next(t for t in c.call_tool("list_timelines", {})[0]["timelines"] if t["id"] == "tl1")["settings"]
    log(f"  {one}")
    edit(c, "set_timeline_settings", {"timelineId": n["id"], "width": 320, "height": 180, "fps": "25"})
    engine_idle(E)
    p, e, _ = c.call_tool("add_clip", {"timelineId": "tl1", "trackId": "V1", "start_s": 1, "inPoint_s": 30, "duration_s": 12})
    if check(not e, f"timeline placed as a clip ({p if e else 'ok'})"):
        engine_idle(E)
        r, e = analyze(c, timeline=True)
        s = r["silences"]["ranges"] if not e else []
        check([round(x["start_s"], 1) for x in s] == [0, 3, 6, 11] and near(r["clipping"]["overFullScale"]["ranges"][0]["peak_dBFS"], 3.02, 0.1),
              f"its mix is heard ({[round(x['start_s'], 2) for x in s]})")
        r, e = analyze(c, clipId=p["audioClipId"])
        s = r["silences"]["ranges"] if not e else []
        check([round(x["sourceStart_s"], 1) for x in s] == [32, 35, 40] and [round(x["start_s"], 1) for x in s] == [3, 6, 11],
              f"and it can be measured as a clip ({[round(x['sourceStart_s'], 2) for x in s]})")
    # Leaving a timeline that shows a timeline clip with sound makes GES complain
    # while the PREVIEW's clip is taken down, also when nothing was measured
    # (known, not of this tool): only what came before counts here.
    no_criticals(E, "until here")
    c.call_tool("switch_timeline", {"timelineId": "tl1"})
    engine_idle(E)


def errors_section(c, d):
    log("== refusals")
    I = audio_fixture.ITEMS
    for args, want, part in (({}, "invalid_argument", "exactly one"), ({"clipId": "t1", "timeline": True}, "invalid_argument", "exactly one"),
                             ({"clipId": "nope"}, "not_found", "nope"), ({"binItemId": "nope"}, "not_found", "nope"),
                             ({"binItemId": I["mute.mp4"]}, "invalid_argument", "no sound"), ({"binItemId": "title_1"}, "invalid_argument", "no sound"),
                             ({"binItemId": "folder_1"}, "invalid_argument", "no sound"), ({"binItemId": I["gone.wav"]}, "invalid_argument", "missing"),
                             ({"clipId": "t1", "from_s": 20}, "invalid_argument", "does not touch"),
                             ({"timeline": True, "from_s": 5, "to_s": 4}, "invalid_argument", "after its start"),
                             ({"timeline": True, "from_s": 500}, "invalid_argument", "behind the end"),
                             ({"timeline": True, "include": ["pitch"]}, "invalid_argument", "include")):
        r, e = analyze(c, **args)
        check(e and code(r) == want and part in r["error"]["message"], f"{args} -> {code(r)}: {(r or {}).get('error', {}).get('message', '')[:90]}")


def cache_section(c, d):
    log("== results are kept")
    root = os.path.join(d, ".cache", "audio-analysis")
    kinds = sorted(os.listdir(root))
    loose = [f for k in kinds for f in os.listdir(os.path.join(root, k)) if not os.path.isdir(os.path.join(root, k, f))]
    check(kinds == ["file", "mix"] and not loose and all(os.listdir(os.path.join(root, k)) == ["0"] for k in kinds), f"folders per kind, numbered ({kinds}, {loose})")
    I = audio_fixture.ITEMS
    a, _ = analyze(c, binItemId=I["tone440.wav"])
    b, _ = analyze(c, binItemId=I["tone440.wav"])
    os.utime(os.path.join(d, "tone440.wav"), (1, 1))
    x, _ = analyze(c, binItemId=I["tone440.wav"])
    m, _ = analyze(c, timeline=True, from_s=25, to_s=29)
    same = {k: v for k, v in a.items() if k not in ("cached", "analysisTime_s", "instance")}
    check(not a["cached"] and b["cached"] and same == {k: b[k] for k in same} and not x["cached"] and not m["cached"],
          "the same answer from the cache; a changed file is measured again")


def long_section(c, E, d):
    log("== 10 minutes")
    I = audio_fixture.ITEMS
    for n in ("long.wav", "long.mp4"):
        for inc in (["loudness", "clipping", "silences"], ["loudness", "clipping", "silences", "beats"]):
            t = time.monotonic()
            r, e = analyze(c, timeout=200, binItemId=I[n], include=inc)
            t = time.monotonic() - t
            check(not e and near(r["range"]["duration_s"], 600, 0.1) and t < 60, f"TIME 10 minute {n}, {len(inc)} measurements: {t:.1f} s")
    check(near(r["beats"]["tempo_BPM"], 120, 1.2) and r["beats"]["total"] > 1100 and len(r["beats"]["times_s"]) == 100, f"beats paged ({r['beats']['total']})")
    log_from = os.path.getsize(E.log_path)
    t = time.monotonic()
    r, e = analyze(c, timeout=250, timeline=True, include=["loudness", "clipping", "silences", "beats"])
    t = time.monotonic() - t
    with open(E.log_path, errors="replace") as f:
        f.seek(log_from)
        built = re.search(r"mix of.*", f.read())
    check(not e and near(r["range"]["duration_s"], 600, 0.01) and t < 200, f"TIME 10 minute timeline, 4 tracks, 240 clips: {t:.1f} s ({built and built.group(0)})")

    log("== progress, cancelling, the preview goes on")
    c.request("tools/call", {"name": "set_playhead", "arguments": {"position_s": 10}})
    engine_idle(E)
    rev = E.eval(f"{P}.undoCount")
    E.exec(f"{ENG}.play(); return true;")
    wait_until(lambda: E.eval(f"{ENG}.position") > 10300, 20, "playing")
    p0, t0 = E.eval(f"{ENG}.position"), time.monotonic()
    got = {}
    worst = 0.0

    def start(rid, args, token=None):
        params = {"name": "analyze_audio", "arguments": args}
        if token:
            params["_meta"] = {"progressToken": token}
        c._send({"jsonrpc": "2.0", "id": rid, "method": "tools/call", "params": params})

    start("mix", {"timeline": True, "from_s": 0.04}, "tok")
    while "mix" not in got and time.monotonic() - t0 < 200:
        q = time.monotonic()
        E.eval("1")
        worst = max(worst, time.monotonic() - q)
        try:
            got["mix"] = c.wait_response("mix", 0.05)
        except Exception:
            pass
    ran = time.monotonic() - t0
    moved = (E.eval(f"{ENG}.position") - p0) / 1000.0
    playing = E.eval(f"{ENG}.playing")
    E.exec(f"{ENG}.pause(); return true;")
    prog = [m["params"] for _, m in c.notifications if m.get("method") == "notifications/progress"]
    v = [p["progress"] for p in prog]
    check(len(v) >= 2 and v == sorted(v) and all(p["progressToken"] == "tok" for p in prog) and 0 <= v[0] <= v[-1] < 1, f"progress ({len(v)}: {v[:3]} ... {v[-2:]})")
    check(playing and near(moved, ran, 0.5), f"playback kept its speed while the mix was measured ({moved:.2f} s in {ran:.2f} s)")
    check(worst < 1.0, f"the window kept answering (longest wait {worst * 1000:.0f} ms)")
    check(E.eval(f"{P}.undoCount") == rev, "nothing was edited")

    start("gone", {"binItemId": I["long.mp4"], "from_s": 1, "include": ["loudness", "beats"]}, "tok2")
    n = len(prog)
    wait_until(lambda: any(m.get("params", {}).get("progressToken") == "tok2" for _, m in c.notifications), 20, "progress of the second call")
    t = time.monotonic()
    c.notify("notifications/cancelled", {"requestId": "gone"})
    r, e = analyze(c, binItemId=I["long.wav"], from_s=0, to_s=2)
    check(not e and time.monotonic() - t < 2, f"cancelled at once, the next call runs ({time.monotonic() - t:.2f} s)")
    r = c.call_tool("get_status")[0]
    start("last", {"binItemId": I["long.mp4"], "from_s": 2, "include": ["loudness", "beats"]})
    time.sleep(0.3)          # running when the window closes


def main():
    longer = "--long" in sys.argv
    d = tempfile.mkdtemp(prefix="audio.", dir=RUN_DIR)
    prj, n = (audio_fixture.make_long if longer else audio_fixture.make)(d)
    mcp_env.remove_autosaves(d)
    factories = os.path.join(OUT_DIR, "mcp_audio_factories.log")
    E = Instance("S", env={"GST_DEBUG": "GST_ELEMENT_FACTORY:4", "GST_DEBUG_FILE": factories, "GST_DEBUG_NO_COLOR": "1"}).start().wait_mcp()
    c = McpStdioClient(relay_cmd("--pid", str(E.pid)), env=relay_env(), stderr_path=os.path.join(OUT_DIR, "mcp_audio_relay.stderr.log"))
    try:
        c.initialize(name="claude-code")
        SCHEMA["o"] = next(t for t in c.list_tools() if t["name"] == "analyze_audio")["outputSchema"]
        E.load_project(prj, n)
        E.settle()
        engine_idle(E)
        if not longer:
            os.remove(os.path.join(d, "gone.wav"))
        if longer:
            long_section(c, E, d)
        else:
            files_section(c, d)
            clip_section(c, E)
            engine_idle(E)
            E.settle()
            # the preview builds its own pipeline after the undo: wait until that is over
            seen = [time.monotonic(), -1]

            def quiet():
                size = os.path.getsize(factories)
                if size != seen[1]:
                    seen[:] = [time.monotonic(), size]
                return time.monotonic() - seen[0] > 2

            wait_until(quiet, 30, "the preview stands still")
            at = os.path.getsize(factories)
            r, _ = analyze(c, binItemId=audio_fixture.ITEMS["av.mp4"], from_s=0.2)
            analyze(c, timeline=True, to_s=43)
            with open(factories, errors="replace") as f:
                f.seek(at)
                made = set(re.findall(r'creating element "([^"]+)"', f.read()))
            bad = [m for m in made if re.search(r"h26|x26|video|^gl|^nv|^va|cuda|sink$", m) and m not in ("appsink",)]
            check(len(made) > 5 and "nlesource" in made and not bad, f"no picture decoder, no GPU element, no sound device ({bad} of {sorted(made)})")
            mix_section(c, E, d)
            errors_section(c, d)
            cache_section(c, d)
        rc = c.close()
        check(rc == 0, f"relay ends ({rc})")
        check(E.quit() == 0, "the app quits cleanly")
        if longer:
            no_criticals(E, "to the end")
    finally:
        if E.proc.poll() is None:
            E.kill()
    log(f"{PASSES[0]} passed, {len(FAILS)} failed")
    for f in FAILS:
        log(f"FAIL: {f}")
    return 1 if FAILS else 0


if __name__ == "__main__":
    sys.exit(main())
