#!/usr/bin/env python3
"""Render tab: which timeline is exported, and which part of it.

  1  every frame of a From - to export is the same frame of the whole export: starting inside a
     dissolve, over a cut, at 0, up to the end; the frame count and the sound position are exact
  2  a timeline that is not active is exported with its own size, clips and muted / hidden tracks
  3  the controls: timecodes, playhead button, errors, lists following the chosen timeline

Run through tests/ui/run_ui_test.sh (via the render_equiv wrapper).
"""
import json
import os
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.append(os.path.join(HERE, "..", "ui"))
sys.path.insert(0, HERE)
import numpy as np  # noqa: E402
from gcs_api import GcsApi, settle  # noqa: E402
import compare  # noqa: E402
import test_app_render as R  # noqa: E402
import test_app_timelines as T  # noqa: E402
import test_app_history as H  # noqa: E402

P, S, RS = T.P, "root.timelineStoreRef", T.RS
check, wait_until = R.check, R.wait_until
OUT = os.path.join(R.WORK, "range")
FPS = 25


def export(api, name, frames=None, timeline=""):
    """frames = (first, last) or None; returns the file."""
    out = os.path.join(OUT, name + ".mp4")
    if os.path.exists(out):
        os.remove(out)
    api.exec(f"{RS}.chooseTimeline({json.dumps(timeline)}); {RS}.rangeOn = {json.dumps(frames is not None)};"
             + (f"{RS}.rangeFrom = {frames[0] / FPS}; {RS}.rangeTo = {frames[1] / FPS};" if frames else "") + "return true;")
    api.exec(f"{RS}.setOutputForTests({json.dumps(OUT)}, '{name}.mp4'); {RS}.doStartRender({json.dumps(out)}); return true;")
    wait_until(lambda: R.jobs_idle(api) is True, 120, f"export {name}")
    st = api.eval("(function(){var m=renderWorkspaceLoader.item.jobsPanel.jobsModel;for(var i=0;i<m.count;i++)"
                  f"if(m.get(i).filename==='{name}.mp4')return [m.get(i).status, m.get(i).timelineName, m.get(i).resolution, m.get(i).bitrate];return null}})()")
    return out, st


def video(path, w, h):
    raw = path + ".rgba"
    compare.decode(path, w, h, raw)
    a = np.fromfile(raw, np.uint8).reshape(-1, h, w, 4)[..., :3].astype(np.int16)
    os.remove(raw)
    return a


def sound(path):
    raw = subprocess.run(["ffmpeg", "-v", "error", "-i", path, "-vn", "-ac", "1", "-ar", "48000", "-f", "s16le", "-"],
                         capture_output=True).stdout
    return np.frombuffer(raw, np.int16).astype(np.float64)


def packets(path):
    r = subprocess.run(["ffprobe", "-v", "error", "-select_streams", "v:0", "-show_entries", "packet=pts_time,duration_time",
                        "-of", "csv=p=0", path], capture_output=True, text=True).stdout.split()
    pts = sorted(float(x.split(",")[0]) for x in r)
    return [len(pts)] + pts[:2] + pts[-2:]


def noisy_clip(api):
    """c3 / c4 get a sound that can be located: quiet noise, no two parts alike."""
    f = os.path.join(R.WORK, "noise.mp4")
    subprocess.run(["ffmpeg", "-v", "error", "-y", "-i", os.path.join(R.MEDIA, "pic.mp4"), "-f", "lavfi", "-i",
                    "anoisesrc=r=48000:a=0.05:d=4:seed=7", "-map", "0:v", "-map", "1:a", "-c:v", "copy", "-c:a", "aac", "-ac", "2", "-t", "4", f], check=True)
    api.exec(f"var m={P}.clipsModel; for(var i=0;i<m.count;i++) if(/^c[34]$/.test(m.get(i).clipId)) m.setProperty(i,'itemPath',{json.dumps('file://' + f)});"
             f"editingWorkspaceLoader.item.updateTimelineEngine(); return true;")
    settle()


def psnr(a, b):
    e = np.mean((a - b).astype(np.float64) ** 2)
    return 99.0 if e == 0 else 10 * np.log10(255 ** 2 / e)


def check_range(api, full, name, first, last):
    out, st = export(api, name, (first, last))
    v = video(out, R.W, R.H) if os.path.exists(out) else np.zeros((0,))
    n = last - first + 1
    same = [round(psnr(v[k], full[first + k]), 1) for k in range(min(len(v), n))]
    # where the picture moves the next frame must fit worse, or the comparison proves nothing
    off = [(same[k], round(psnr(v[k], full[first + k + 1]), 1)) for k in range(min(len(v), n))
           if first + k + 1 < len(full) and psnr(full[first + k], full[first + k + 1]) < 35]
    check(f"{name}: frames {first} - {last} are those of the whole export", st and st[0] == "Finished" and len(v) == n
          and min(same) > 38 and off and all(s > o + 1 for s, o in off),
          {"job": st, "frames": len(v), "packets": packets(out), "want": n, "psnr_min": min(same, default=None), "next_frame_max": max((o for _s, o in off), default=None),
           "worst": same.index(min(same)) if same else None})
    return out


def check_ranges(api):
    f, st = export(api, "whole")
    full = video(f, R.W, R.H)
    check("whole timeline: all frames", st[0] == "Finished" and len(full) == 11 * FPS, {"job": st, "frames": len(full), "packets": packets(f)})
    check_range(api, full, "from_dissolve", 80, 97)
    check_range(api, full, "over_cut", 170, 180)
    check_range(api, full, "at_start", 0, 24)
    out = check_range(api, full, "to_end", 210, 274)
    a, b = sound(f), sound(out)
    ref = a[int(210 / FPS * 48000):][:len(b)]
    n = min(len(ref), len(b), 96000)
    ref, b = ref[:n], b[:n]
    c = np.fft.irfft(np.fft.rfft(ref, 2 * n) * np.conj(np.fft.rfft(b, 2 * n)))
    lag = int(np.argmax(c))
    lag = lag - 2 * n if lag > n else lag
    lv = float(np.sqrt(np.mean(b ** 2))) if n else 0
    check("to_end: the sound is at the right place", n > 40000 and lv > 50 and abs(lag) < 48 * 5, {"samples": n, "rms": lv, "lag_ms": lag / 48})


def check_other_timeline(api, n1, n2):
    api.exec(f"return {S}.setSettings('tl2', {{width: 320, height: 180, rescale: true}});")
    settle()
    T.switch(api, "tl2", n2)
    T.wait_canvas(api, 320, 180)
    ref_f, st = export(api, "short_active")
    ref = video(ref_f, 320, 180)
    T.switch(api, "tl1", n1)
    T.wait_canvas(api, R.W, R.H)
    out, st = export(api, "short_other", None, "tl2")
    v = video(out, 320, 180) if os.path.exists(out) else np.zeros((0,))
    diff = max((int(np.abs(a - b).max()) for a, b in zip(v, ref)), default=None)
    check("a timeline that is not active exports the same file content as when it is active",
          st and st[0] == "Finished" and st[1] == "Short" and st[2].startswith("320x180") and len(v) == len(ref) == 200 and diff == 0,
          {"job": st, "frames": [len(v), len(ref)], "max_diff": diff,
           "differs": [[i, int(np.abs(a - b).max()), round(psnr(a, b), 1)] for i, (a, b) in enumerate(zip(v, ref)) if (a != b).any()][:12], "active": api.eval(f"{S}.activeId")})
    got = api.eval("(function(){var it=" + S + ".items.get('tl2');it.state.tracks.forEach(function(t){if(t.trackId==='V1')t.hidden=true});"
                   "var r=root.getTimelineClipsForRender('tl2').length;it.state.tracks.forEach(function(t){t.hidden=false});"
                   "return [r, root.getTimelineClipsForRender('tl2').length]})()")
    check("its hidden track is left out", got == [0, n2], {"clips": got})


def check_controls(api, n1):
    api.exec(f"{RS}.chooseTimeline(''); {RS}.rangeOn = true; {E_SEEK} return true;")
    settle()
    wait_until(lambda: abs(api.eval(f"{T.E}.position") - 2000) < 45, 20, "playhead at 2 s")
    r = api.eval(f"[{RS}.toTimecode({RS}.exportPlayhead()), {RS}.toTimecode({RS}.rangeTo), {RS}.fromTimecode('00:00:03:05'),"
                 f" {RS}.fromTimecode('1:20'), {RS}.fromTimecode('7'), {RS}.fromTimecode('x')]")
    check("timecodes and playhead", r[0] == "00:00:02:00" and r[1] == "00:00:10:24" and abs(r[2] - 3.2) < 1e-6 and r[3:] == [80, 7, -1], {"got": r})
    errs = []
    for a, b in ((5, 4), (20, 30), (1, 2)):
        api.exec(f"{RS}.rangeFrom = {a}; {RS}.rangeTo = {b}; return true;")
        errs.append(api.eval(f"{RS}.rangeError"))
    check("a wrong range is named, a good one is not", errs[0] != "" and errs[1] != "" and errs[2] == "", {"errors": errs})
    api.exec(f"{RS}.chooseTimeline('tl2'); return true;")
    a = [api.eval(f"{RS}.resolutionTextForTests()"), api.eval(f"{RS}.toTimecode({RS}.exportLength)")]
    api.exec(f"{S}.rename('tl2', 'Day two'); return true;")
    settle()
    labels = api.eval(f"{RS}.timelineChoices.map(function(c) {{ return c.label }})")
    H.snap("render_range.png") if os.environ.get("RE_SCREENSHOT") else None
    check("the lists follow the chosen timeline and its name", a[0].startswith("320x180") and a[1] == "00:00:08:00"
          and labels == ["Active timeline (Timeline 1)", "Timeline 1", "Day two"], {"lists": a, "labels": labels})
    api.exec(f"{S}.remove('tl2'); return true;")
    settle()
    check("the chosen timeline deleted: back to the active one", api.eval(f"{RS}.exportTimelineId") == "", {})


E_SEEK = f"{T.E}.seek(2000);"


def main():
    api, t_end = None, time.time() + 90
    while api is None:
        try:
            api = GcsApi(timeout=90)
        except (FileNotFoundError, ConnectionRefusedError):
            if time.time() > t_end:
                raise
            time.sleep(0.5)
    wait_until(lambda: api.eval(f"!!(editingWorkspaceLoader.item && {P})") is True, 60, "workspace")
    _path, n1, n2 = T.load_fixture(api, "range")
    os.makedirs(OUT, exist_ok=True)
    noisy_clip(api)
    api.exec("root.currentWorkspace = 'Render'; return true;")
    wait_until(lambda: api.eval(f"!!{RS}") is True, 60, "render workspace")
    api.eval(f"{RS}.selectCpuEncoderForTests()")
    print("bitrate before", api.eval(f"{RS}.findMaxVideoBitrateMbps()"))
    api.exec(f"{RS}.setBitrateForTests(50); return true;")     # else it follows the clips' metadata as that arrives
    check_ranges(api)
    check_other_timeline(api, n1, n2)
    api.exec("root.currentWorkspace = 'Render'; return true;")
    check_controls(api, n1)
    print("\nRESULT:", "PASS" if not R.fails else "FAIL " + ", ".join(R.fails))
    return 1 if R.fails else 0


if __name__ == "__main__":
    sys.exit(main())
