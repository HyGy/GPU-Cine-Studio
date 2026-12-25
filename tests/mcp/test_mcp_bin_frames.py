#!/usr/bin/env python3
"""get_bin_frames (MCP tool): the right frame at the right time, colours, rotation,
pixel shape, contact sheets, folder pages, refusals; monitors stay untouched and
CPU mode opens nothing of a GPU.

Run: tests/mcp/run_mcp_test.sh test_mcp_bin_frames.py
"""
import base64
import io
import json
import os
import re
import subprocess
import sys
import tempfile
import time

from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

import mcp_env  # noqa: E402
from mcp_env import Instance, log, relay_cmd, relay_env, wait_until, OUT_DIR, RUN_DIR  # noqa: E402
from mcp_stdio_client import McpStdioClient  # noqa: E402
import schema_check  # noqa: E402
from read_fixture import _clip, _project, _src, _track  # noqa: E402

FAILS = []
PASSES = [0]
SKIPS = []
P = "root.timelinePanelRef"
ENG = "root.timelineEngineRef"
SCHEMA = {}
COLOURS = [("red", (255, 0, 0)), ("lime", (0, 255, 0)), ("blue", (0, 0, 255)), ("yellow", (255, 255, 0)), ("magenta", (255, 0, 255)), ("white", (255, 255, 255))]


def check(cond, what):
    if cond:
        PASSES[0] += 1
        log(f"  ok   {what}")
    else:
        FAILS.append(what)
        log(f"  FAIL {what}")
    return cond


def ff(*args):
    return subprocess.run(["ffmpeg", "-v", "error", "-y", *args], capture_output=True, text=True)


def media(d):
    p = lambda n: os.path.join(d, n)   # noqa: E731
    x264 = ["-c:v", "libx264", "-pix_fmt", "yuv420p", "-g", "50"]
    src = []
    for c, _ in COLOURS:
        src += ["-f", "lavfi", "-i", f"color={c}:size=320x180:rate=25:duration=1"]
    r = ff(*src, "-filter_complex", "".join(f"[{i}]" for i in range(6)) + "concat=n=6[v]", "-map", "[v]", *x264, p("steps.mp4"))
    assert r.returncode == 0, r.stderr
    # greys 9 steps apart from frame to frame: one frame off would show
    r = ff("-f", "lavfi", "-i", "color=black:size=320x180:rate=25:duration=2,format=yuv420p,geq=lum='16+8*mod(N,25)':cb=128:cr=128", *x264, "-crf", "5", p("count.mp4"))
    assert r.returncode == 0, r.stderr
    # HD, Rec.709: a wrong matrix turns this green into another one
    r = ff("-f", "lavfi", "-i", "color=0x20C040:size=1920x1080:rate=25:duration=1", "-vf",
           "scale=out_color_matrix=bt709:out_range=tv,format=yuv420p", "-colorspace", "bt709", "-color_primaries", "bt709", "-color_trc", "bt709", *x264, p("hd.mp4"))
    assert r.returncode == 0, r.stderr
    # stored lying, left red, right blue; shown upright
    r = ff("-f", "lavfi", "-i", "color=red:size=320x180:rate=25:duration=1,drawbox=x=160:w=160:h=180:color=blue:t=fill", *x264, p("flat.mp4"))
    assert r.returncode == 0, r.stderr
    r = ff("-display_rotation", "90", "-i", p("flat.mp4"), "-c", "copy", p("rot.mp4"))
    assert r.returncode == 0, r.stderr
    r = ff("-f", "lavfi", "-i", "testsrc=size=180x180:rate=25:duration=1,setsar=2", *x264, p("wide.mp4"))
    assert r.returncode == 0, r.stderr
    r = ff("-f", "lavfi", "-i", "color=0x20C040:size=1920x1080:rate=25:duration=1", "-vf", "scale=out_color_matrix=bt709:out_range=tv,format=yuv420p10le",
           "-colorspace", "bt709", "-color_primaries", "bt709", "-color_trc", "bt709", "-c:v", "libx265", "-x265-params", "log-level=none", "-tag:v", "hvc1", p("ten.mp4"))
    if r.returncode:
        SKIPS.append("10-bit HEVC: this ffmpeg has no libx265")
    # sound longer than the picture
    r = ff("-f", "lavfi", "-i", "color=blue:size=320x180:rate=25:duration=1", "-f", "lavfi", "-i", "anullsrc=r=48000:cl=stereo", "-t", "2.5", *x264, "-c:a", "aac", p("tail.mp4"))
    assert r.returncode == 0, r.stderr
    ff("-f", "lavfi", "-i", "anullsrc=r=48000:cl=stereo", "-t", "2", p("quiet.wav"))
    Image.new("RGB", (400, 300), (200, 100, 50)).save(p("still.png"))
    with open(p("broken.mp4"), "wb") as f:
        f.write(b"this is no video" * 500)


def reference(path, numbers):
    """The middle pixel of these frames as ffmpeg decodes them."""
    r = subprocess.run(["ffmpeg", "-v", "error", "-i", path, "-vf", "crop=2:2,scale=flags=accurate_rnd+full_chroma_int", "-pix_fmt", "rgb24", "-f", "rawvideo", "-"],
                       capture_output=True).stdout
    return [tuple(r[n * 12:n * 12 + 3]) for n in numbers]


def make(d):
    media(d)
    files = [("steps.mp4", 6), ("count.mp4", 2), ("hd.mp4", 1), ("rot.mp4", 1), ("wide.mp4", 1), ("tail.mp4", 2), ("broken.mp4", 1)]
    if os.path.exists(os.path.join(d, "ten.mp4")):
        files.append(("ten.mp4", 1))
    items, ids = [], {}

    def add(n, sec, typ="video", name=None):
        i = f"it_{len(ids) + 1}"
        ids[name or n] = i
        e = _src(d, i, n, typ, typ == "video")
        e["name"] = name or n
        if typ != "image":
            e["duration"] = "00:00:%02d.00" % sec
        return e

    sub = [add("steps.mp4", 6, name=f"more {i}.mp4") for i in range(8)]
    items = [add(n, s) for n, s in files]
    items += [add("quiet.wav", 2, "audio"), add("still.png", 0, "image"), add("gone.mp4", 1),
              {"id": "title_1", "type": "title", "name": "Hello", "titleParams": "{\"text\": \"Hello\"}", "duration": "00:00:05.00"},
              {"id": "folder_1", "type": "folder", "name": "More", "children": sub}]
    clips = [_clip(d, ids, "v1", "V1", "steps.mp4", 0.0, 4.0, 0.0)]
    p = os.path.join(d, "frames.gpucs")
    with open(p, "w") as f:
        json.dump(_project(d, "frames", "25.00", items, clips, [_track("V1", "video"), _track("A1", "audio")]), f, indent=2)
    return p, 1, ids


def at(img, x=0.5, y=0.5):
    return img.getpixel((int(img.width * x), int(img.height * y)))


def close(a, b, tol=14):
    return all(abs(p - q) <= tol for p, q in zip(a, b))


def main():
    d = tempfile.mkdtemp(prefix="frames.", dir=RUN_DIR)
    prj, n, I = make(d)
    mcp_env.remove_autosaves(d)
    import shutil
    shutil.copy(os.path.join(d, "flat.mp4"), os.path.join(d, "gone.mp4"))
    factories = os.path.join(OUT_DIR, "mcp_frames_factories.log")
    E = Instance("B", env={"GST_DEBUG": "GST_ELEMENT_FACTORY:4", "GST_DEBUG_FILE": factories, "GST_DEBUG_NO_COLOR": "1"}).start().wait_mcp()
    c = McpStdioClient(relay_cmd("--pid", str(E.pid)), env=relay_env(), stderr_path=os.path.join(OUT_DIR, "mcp_frames_relay.stderr.log"))

    def frames(keep=None, **args):
        r, e, raw = c.call_tool("get_bin_frames", args, timeout=60)
        imgs = [Image.open(io.BytesIO(base64.b64decode(x["data"]))).convert("RGB") for x in raw["result"].get("content", []) if x.get("type") == "image"]
        if keep:
            for i, im in enumerate(imgs):
                im.save(os.path.join(OUT_DIR, f"{keep}{i}.png"))
        if not e:
            probs = schema_check.validate(SCHEMA["o"], r)
            if probs:
                check(False, f"result against its schema {probs[:3]}")
        return r, e, imgs

    def refused(want, part, **args):
        r, e, _ = frames(**args)
        got = r["error"] if e else {}
        check(e and got["code"] == want and part in got["message"], f"{args} -> {got.get('code')}: {got.get('message', '')[:120]}")

    try:
        c.initialize(name="claude-code")
        SCHEMA["o"] = next(t for t in c.list_tools() if t["name"] == "get_bin_frames")["outputSchema"]
        E.load_project(prj, n)
        E.settle()
        wait_until(lambda: E.eval(f"{ENG} && {ENG}.commitStats().inFlight === false && !{ENG}.isSeeking()"), 30, "engine idle")
        os.remove(os.path.join(d, "gone.mp4"))
        cpu = E.eval("Backend.cpuMode === true")
        pos, undo = E.eval(f"{ENG}.position"), E.eval(f"{P}.undoCount")
        # The app itself first looks at every file of a bin it opens (thumbnails,
        # lengths), with elements of its own choice: wait until that is over.
        quiet = [time.monotonic(), -1]

        def still():
            n = os.path.getsize(factories)
            if n != quiet[1]:
                quiet[:] = [time.monotonic(), n]
            return time.monotonic() - quiet[0] > 3

        wait_until(still, 60, "the app has looked at the files")
        mark = os.path.getsize(factories)

        log("== one file")
        r, e, im = frames(keep="sheet", binItemId=I["steps.mp4"])
        check(not e and r["layout"] == "sheet" and len(im) == 1 and [p["time_s"] for p in r["pictures"]] == [0.48, 1.48, 2.48, 3.48, 4.48, 5.48]
              and r["duration_s"] == 6 and im[0].size == (r["sheet"]["width"], r["sheet"]["height"]) and max(im[0].size) <= 1280,
              f"6 pictures spread over the length on one sheet ({r.get('sheet')}, {r.get('time_ms')} ms, {r.get('decoder')})")
        cols, rows = r["sheet"]["columns"], r["sheet"]["rows"]
        got = [at(im[0], (i % cols + 0.5) / cols, (i // cols + 0.4) / rows) for i in range(6)]
        check(all(close(g, w) for g, (_, w) in zip(got, COLOURS)), f"in reading order, right colours ({got})")
        strip = im[0].crop((0, int(im[0].height / rows * 0.93), im[0].width // cols, im[0].height // rows - 6)).convert("L")
        check(max(strip.getdata()) > 180, "the time is written under a picture")
        r, e, im = frames(binItemId=I["steps.mp4"], layout="separate", times=[{"time_s": 5.6}, {"time_frame": 25}, {"time_tc": "00:00:00:24"}, {"time_s": 60}], maxDimension=160)
        p = r["pictures"]
        check(not e and len(im) == 4 and [close(at(i), COLOURS[k][1]) for i, k in zip(im, (5, 1, 0, 5))] == [True] * 4
              and [x["time_frame"] for x in p] == [140, 25, 24, 149] and p[3].get("clamped") and "clamped" not in p[0] and im[0].size == (160, 90)
              and [x["image"] for x in p] == [0, 1, 2, 3], f"asked times, any order; the frame at a cut; behind the end ({[at(i) for i in im]}, {p})")
        r, e, im = frames(binItemId=I["count.mp4"], layout="separate", format="png", times=[{"time_frame": f} for f in (0, 1, 7, 20, 33, 48, 49)])
        got = [at(i)[0] for i in im]
        want = [v[0] for v in reference(os.path.join(d, "count.mp4"), (0, 1, 7, 20, 33, 48, 49))]
        check(not e and len(set(want)) == 7 and all(abs(a - b) <= 4 for a, b in zip(got, want)), f"exact to the frame ({got} / {want})")
        r, e, im = frames(binItemId=I["tail.mp4"], layout="separate", times=[{"time_s": 2.2}])
        check(not e and close(at(im[0]), (0, 0, 255)) and r["pictures"][0].get("clamped"), "the sound goes on after the picture: the last picture")

        log("== as the source looks")
        for n_ in ("hd.mp4", "ten.mp4"):
            if n_ in I:
                r, e, im = frames(binItemId=I[n_], layout="separate", count=1, format="png")
                check(not e and im[0].size == (768, 432) and r["pictures"][0]["sourceWidth"] == 1920 and close(at(im[0]), reference(os.path.join(d, n_), (0,))[0], 4)
                      and close(at(im[0]), (0x20, 0xC0, 0x40), 8),
                      f"{n_}: colour matrix and range ({im and at(im[0])}, ffmpeg {reference(os.path.join(d, n_), (0,))[0]}, {r.get('decoder')})")
        r, e, im = frames(keep="rot", binItemId=I["rot.mp4"], layout="separate", count=1)
        ref = ff("-i", os.path.join(d, "rot.mp4"), "-frames:v", "1", os.path.join(d, "rot.png"))
        want = Image.open(os.path.join(d, "rot.png")).convert("RGB")
        check(not e and im[0].size == want.size == (180, 320) and close(at(im[0], y=0.1), at(want, y=0.1)) and close(at(im[0], y=0.9), at(want, y=0.9)),
              f"turned upright, the same way as ffmpeg does ({im and im[0].size}, {im and at(im[0], y=0.1)})")
        r, e, im = frames(binItemId=I["wide.mp4"], layout="separate", count=1)
        check(not e and im[0].size == (360, 180), f"pixels that are not square ({im and im[0].size})")
        r, e, im = frames(binItemId=I["still.png"], layout="separate")
        check(not e and len(im) == 1 and im[0].size == (400, 300) and close(at(im[0]), (200, 100, 50)) and "time_s" not in r["pictures"][0], "a still picture: one, without a time")

        log("== several files")
        r, e, im = frames(keep="folder", folderId="root", limit=5)
        check(not e and len(r["pictures"]) == 5 and len(im) == 1 and r["nextOffset"] == 5 and r["withoutPicture"] == 2, f"the bin in pages ({r.get('total')} items)")
        seen, off = [], 0
        while off is not None and len(seen) < 100:
            r, e, im = frames(folderId="root", offset=off, limit=7)
            seen += r["pictures"]
            off = r["nextOffset"]
        errs = {p["name"]: p["error"] for p in seen if "error" in p}
        check(len(seen) == r["total"] == len(I) - 1 and len({p["binItemId"] for p in seen}) == len(seen) and set(errs) == {"gone.mp4", "broken.mp4"},
              f"every item once; files that cannot be read say why ({errs})")
        r, _, _ = frames(folderId="root", recursive=False, limit=24)
        r2, _, im = frames(folderId="folder_1", layout="separate")
        check(r["total"] == len(I) - 9 and r2["total"] == 8 and len(im) == 8 and r2["pictures"][0]["name"] == "more 0.mp4"
              and all(close(at(i), COLOURS[3][1]) or close(at(i), COLOURS[2][1]) for i in im), f"one folder, without sub-folders ({r['total']}, {r2['total']})")
        r, e, im = frames(binItemIds=[I["still.png"], I["quiet.wav"], "nope", "title_1", I["steps.mp4"]], layout="separate")
        p = r["pictures"]
        check(not e and len(im) == 2 and ["error" in x for x in p] == [False, True, True, True, False] and p[4]["image"] == 1
              and "sound" in p[1]["error"] and "no such" in p[2]["error"] and "title" in p[3]["error"], f"a list of items ({[x.get('error') for x in p]})")

        log("== refusals")
        refused("invalid_argument", "exactly one")
        refused("invalid_argument", "exactly one", binItemId=I["steps.mp4"], folderId="root")
        refused("not_found", "nope", binItemId="nope")
        refused("not_found", "nope", folderId="nope")
        refused("invalid_argument", "only sound", binItemId=I["quiet.wav"])
        refused("invalid_argument", "title", binItemId="title_1")
        refused("invalid_argument", "folder", binItemId="folder_1")
        refused("invalid_argument", "missing", binItemId=I["gone.mp4"])
        refused("engine_error", "broken.mp4", binItemId=I["broken.mp4"])
        refused("invalid_argument", "only one", binItemId=I["steps.mp4"], count=2, times=[{"time_s": 1}])
        refused("invalid_argument", "one binItemId", folderId="root", count=2)
        refused("invalid_argument", "times", binItemId=I["steps.mp4"], times=[{"time_s": 1}] * 13)
        refused("invalid_argument", "needs one", binItemId=I["steps.mp4"], times=[{}])
        refused("invalid_argument", "behind the last", folderId="root", offset=500)

        log("== nothing else is touched")
        check(E.eval(f"{ENG}.position") == pos and E.eval(f"{P}.undoCount") == undo, "playhead and undo history")
        with open(factories, errors="replace") as f:
            f.seek(mark)
            made = set(re.findall(r'creating element "([^"]+)"', f.read()))
        gpu = [m for m in made if re.search(r"^gl|^nv|^va|cuda|^vulkan|^qsv", m)]
        if cpu:
            check("videoflip" in made and not gpu, f"CPU mode: nothing of a GPU ({gpu})")
        else:
            log(f"  GPU elements used: {gpu}")
        check("playbin" not in made and not [m for m in made if m.endswith("sink") and m != "appsink"], "no monitor, no sound device")
        t = time.monotonic()
        E.eval("1")
        check(time.monotonic() - t < 0.5, "the window answers")
        check(c.close() == 0, "relay ends")
        check(E.quit() == 0, "the app quits cleanly")
        with open(E.log_path, errors="replace") as f:
            bad = [x for x in f if "CRITICAL" in x or "TypeError" in x]
        check(not bad, f"nothing bad in the log ({bad[:3]})")
    finally:
        if E.proc.poll() is None:
            E.kill()
    log(f"{PASSES[0]} passed, {len(FAILS)} failed")
    for s in SKIPS:
        log(f"SKIPPED: {s}")
    for f in FAILS:
        log(f"FAIL: {f}")
    return 1 if FAILS else 0


if __name__ == "__main__":
    sys.exit(main())
