#!/usr/bin/env python3
"""MCP tools beside the timeline: renders, the project's LUTs, the AI models."""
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


def probe(path):
    r = json.loads(subprocess.run(["ffprobe", "-v", "error", "-show_streams", "-show_format", "-of", "json", path], capture_output=True, text=True).stdout)
    v = [s for s in r["streams"] if s["codec_type"] == "video"][0]
    return {"codec": v["codec_name"], "w": v["width"], "h": v["height"], "fps": v["avg_frame_rate"], "s": float(r["format"]["duration"]), "format": r["format"]["format_name"]}


def main():
    d = tempfile.mkdtemp(prefix="stu.", dir=RUN_DIR)
    audio_fixture.media(d)
    I = audio_fixture.ITEMS
    clips = [_clip(d, I, "p", "V1", "mute.mp4", 0.0, 6.0, 0.0), _clip(d, I, "t", "A1", "tone.wav", 0.0, 6.0, 0.0)]
    prj = os.path.join(d, "stu.gpucs")
    with open(prj, "w") as f:
        json.dump(_project(d, "stu", "25.00", audio_fixture._bin(d, ["tone.wav", "mute.mp4"]), clips, [_track("V1", "video"), _track("A1", "audio")]), f)
    out = os.path.join(d, "out")
    os.makedirs(out)
    mcp_env.remove_autosaves(d)
    E = Instance("R").start().wait_mcp()
    c = McpStdioClient(relay_cmd("--pid", str(E.pid)), env=relay_env(), stderr_path=os.path.join(OUT_DIR, "mcp_studio_relay.stderr.log"))

    def call(name, /, **args):
        r, e, _ = c.call_tool(name, args)
        if not e:
            probs = schema_check.validate(SCHEMAS[name]["outputSchema"], r)
            if probs:
                check(False, f"{name}: result against its schema {probs[:3]}")
        return r, e

    def refused(code, name, /, **args):
        r, e = call(name, **args)
        check(e and r["error"]["code"] == code, f"{name} {args}: {code} ({r.get('error', r)})")
        return r

    try:
        c.initialize(name="test-studio")
        SCHEMAS.update({t["name"]: t for t in c.list_tools()})
        E.load_project(prj, len(clips))
        E.settle()

        # ---- renders
        r, e = call("get_render_settings")
        ch = r["choices"]
        check(not e and any(x["id"] == "cpu" and x["codecs"] for x in ch["devices"]) and "MKV" in ch["formats"] and len(ch["resolutions"]) > 0 and len(ch["timelines"]) == 1,
              f"what can be chosen ({r['settings']})")
        cpu = [x for x in ch["devices"] if x["id"] == "cpu"][0]
        h264 = [x for x in cpu["codecs"] if x.startswith("H.264")][0]
        before = call("get_render_settings")[0]["settings"]
        refused("invalid_argument", "start_render", device="nope")
        refused("invalid_argument", "start_render", device="cpu", codec="Cinepak")
        refused("invalid_argument", "start_render", device="cpu", codec=h264, format="WEBM")
        refused("invalid_argument", "start_render", device="cpu", codec=h264, resolution="123x45")
        refused("invalid_argument", "start_render", device="cpu", codec=h264, framerate="7")
        refused("invalid_argument", "start_render", device="cpu", codec=h264, quality="nope")
        refused("invalid_argument", "start_render", subtitles="burn")
        refused("invalid_argument", "start_render", from_s=4, to_s=2)
        refused("invalid_argument", "start_render", from_s=99)
        refused("invalid_argument", "start_render", folder="relative")
        refused("invalid_argument", "start_render", fileName="../x")
        refused("not_found", "start_render", timelineId="tl_nope")
        refused("conflict", "start_render", expectedRevision=99999)
        after = call("get_render_settings")[0]["settings"]
        check(after == before, f"a refused call leaves the page as it was ({after})")
        refused("invalid_argument", "start_render", device="cpu", codec=h264, folder=os.path.join(d, "not_there"), fileName="a")
        s = dict(device="cpu", codec=h264, format="MKV", framerate="25", bitrate_mbps=2, from_s=1, to_s=3, folder=out, fileName="part.mp4")
        r, e = call("start_render", start=False, **s)
        check(not e and r["started"] is False and r["path"] == os.path.join(out, "part.mkv") and abs(r["length_s"] - 2) < 0.001 and os.listdir(out) == [],
              f"start false: only the page is set ({r})")
        check(E.eval("root.studioCommand('{\"do\":\"renderJobs\"}')") == '{"jobs":[],"active":0}', "... and no render is there")
        r, e = call("start_render", **s)
        check(not e and r["started"] and r["jobId"] > 0, f"started ({r})")
        j = r["jobId"]
        r, e = call("get_render_jobs", jobId=j, wait_s=60)
        job = r["jobs"][0]
        check(not e and job["state"] == "finished" and job["progress"] == 100 and job["bytes"] > 0 and r["active"] == 0, f"waited for its end ({job})")
        v = probe(os.path.join(out, "part.mkv"))
        check(v["codec"] == "h264" and "matroska" in v["format"] and v["fps"] == "25/1" and abs(v["s"] - 2) < 0.1, f"the file is what was asked for ({v})")
        size = os.path.getsize(os.path.join(out, "part.mkv"))
        r = refused("conflict", "start_render", **s)
        check(r["error"]["details"]["reason"] == "exists" and os.path.getsize(os.path.join(out, "part.mkv")) == size, "an existing file is not written over")
        s.pop("from_s"), s.pop("to_s")
        r, e = call("start_render", **{**s, "fileName": "all"})
        check(not e and abs(r["length_s"] - 6) < 0.05, f"without from / to the whole timeline ({r['length_s']})")
        r2, e = call("start_render", **{**s, "fileName": "two"})
        check(not e and r2["queued"] is True, "a second one on the same encoder waits")
        r, e = call("cancel_render", jobId=r2["jobId"])
        r, _ = call("get_render_jobs", wait_s=60)
        check(not e and [x["state"] for x in r["jobs"]] == ["cancelled", "finished", "finished"], f"the waiting one is stopped ({[x['state'] for x in r['jobs']]})")
        refused("conflict", "cancel_render", jobId=r2["jobId"])
        refused("not_found", "cancel_render", jobId=999)
        refused("not_found", "get_render_jobs", jobId=999)

        # ---- LUTs
        cube = os.path.join(d, "warm.cube")
        with open(cube, "w") as f:
            f.write("LUT_3D_SIZE 2\n" + "".join(f"{r} {g} {b * 0.8}\n" for b in (0, 1) for g in (0, 1) for r in (0, 1)))
        check(call("list_luts")[0]["luts"] == [], "no LUTs yet")
        r, e = call("manage_lut", action="import", path=cube)
        check(not e and r["name"] == "warm" and os.path.exists(os.path.join(d, r["file"])), f"imported, copied into the project ({r})")
        lut = r["lutId"]
        refused("invalid_argument", "manage_lut", action="import", path=os.path.join(d, "none.cube"))
        refused("invalid_argument", "manage_lut", action="import", path=prj)
        refused("invalid_argument", "manage_lut", action="rename", lutId=lut, name=" ")
        refused("not_found", "manage_lut", action="rename", lutId="lut99", name="x")
        call("manage_lut", action="rename", lutId=lut, name="Warm look")
        r, _ = call("list_luts")
        check([(x["lutId"], x["name"], x["size"]) for x in r["luts"]] == [(lut, "Warm look", 2)], f"renamed ({r})")
        file = r["luts"][0]["file"]
        refused("conflict", "manage_lut", action="export", lutId=lut, path=cube)
        e = call("manage_lut", action="export", lutId=lut, path=os.path.join(out, "copy.cube"))[1]
        check(not e and open(os.path.join(out, "copy.cube")).read() == open(cube).read(), "exported")
        r, e = call("set_clip_grade", clipId="p", grade={"nodes": [{"id": "n1", "type": "corrector", "params": {"lut": file}}]})
        check(not e, f"a clip uses it ({r.get('warnings')})")
        r = refused("conflict", "manage_lut", action="delete", lutId=lut)
        check(r["error"]["details"]["reason"] == "in_use", "in use: not deleted")
        call("set_clip_grade", clipId="p", grade=None)
        check(not call("manage_lut", action="delete", lutId=lut)[1] and call("list_luts")[0]["luts"] == [], "deleted when nothing uses it")

        # ---- automatic colour: without its model, and what is no picture
        r = refused("conflict", "auto_colour", clipId="p", method="autolut")
        check("manage_ai_model" in r["error"]["message"], "says what to do about the model")
        refused("not_found", "auto_colour", clipId="nope", method="deeplpf")
        refused("invalid_argument", "auto_colour", clipId="t", method="deeplpf")
        refused("invalid_argument", "auto_colour", clipId="p", method="magic")

        # ---- AI models (nothing is downloaded: the question is only opened)
        r, e = call("list_ai_models")
        check(not e and len(r["models"]) == E.eval("AiModels.models.length") and any(x["id"] == "cpu" for x in r["devices"]), f"{len(r['models'])} models, devices {r['devices']}")
        sp = call("list_ai_models", task="speech")[0]["models"]
        check(0 < len(sp) < len(r["models"]) and all(m["task"] == "speech" for m in sp), "only one kind")
        m = [x for x in sp if x["state"] == "absent"][0]["modelId"]
        check(not any(x["modelId"] == m for x in call("list_ai_models", present=True)[0]["models"]), "only those that are here")
        r, e = call("manage_ai_model", modelId=m, action="download")
        Q = "settingsWindow.modelQuestion()"
        wait_until(lambda: E.eval(Q) == "download " + m, 10, "the question")
        check(not e and r["asked"] is True and r["model"]["state"] == "absent" and E.eval(f"AiModels.item('{m}').state") == "absent", "a download only opens the question in Settings")
        subprocess.run(["import", "-window", "root", os.path.join(OUT_DIR, "ai_model_question.png")], env={**os.environ, "DISPLAY": mcp_env.DISPLAY}, timeout=20)
        refused("busy", "manage_ai_model", modelId=m, action="download")
        subprocess.run(["xdotool", "key", "Escape"], env={**os.environ, "DISPLAY": mcp_env.DISPLAY})
        wait_until(lambda: E.eval(Q) == "", 10, "answered")
        check(E.eval(f"AiModels.item('{m}').state") == "absent", "the user said no: nothing happened")
        refused("conflict", "manage_ai_model", modelId=m, action="delete")
        refused("conflict", "manage_ai_model", modelId=m, action="cancel")
        refused("conflict", "manage_ai_model", modelId=m, action="check")
        refused("not_found", "manage_ai_model", modelId="nope", action="check")
        refused("invalid_argument", "manage_ai_model", modelId=m, action="set_device", device="toaster")
        r, e = call("manage_ai_model", modelId=m, action="set_device", device="cpu")
        check(not e and r["model"]["device"] == "cpu", f"runs on the CPU from now on ({r})")
        r, e = call("manage_ai_model", modelId=m, action="set_device", device="all")
        check(not e and r["model"]["device"] == "all", "as chosen for all again")
    finally:
        if E.proc.poll() is None:
            E.kill()
    log(f"{PASSES[0]} passed, {len(FAILS)} failed")
    for f in FAILS:
        log(f"FAIL: {f}")
    return 1 if FAILS else 0


if __name__ == "__main__":
    sys.exit(main())
