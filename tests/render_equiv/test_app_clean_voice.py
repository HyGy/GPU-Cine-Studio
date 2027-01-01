#!/usr/bin/env python3
"""The Clean Voice effect, in the running app.

A small program stands in for the model: it answers with half the sound turned upside down
(x -> -x/2), so what must be heard at every Strength is known to the sample: the original (0), its
negative half (100), a quarter of it (50). The recording is noise, different everywhere: sound from a
wrong place, or late by a sample, does not match.

Run through tests/render_equiv/run_app.sh (RE_TEST_SCRIPT).
"""
import glob
import json
import os
import stat
import subprocess
import sys
import wave

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from clip_common import GcsApi, R, T, settle, snap  # noqa: E402
import test_app_nested as N  # noqa: E402
import test_app_clip_speed as S  # noqa: E402
from test_app_grade_keyframes import ready, undo_count  # noqa: E402

check, wait_until, P, E, J = R.check, R.wait_until, R.P, R.E, json.dumps
RATE, SECONDS = 48000, 260          # longer than two pieces of the worker (120 s)
FILE, MODEL = os.path.join(R.WORK, "noisy sound é.mov"), os.path.join(R.WORK, "model")
PROGRAM = '''#!/usr/bin/env python3
import os, sys, time, wave
import numpy as np
base = os.path.dirname(os.path.abspath(__file__))
open(base + "/runs", "a").write("x")
if os.path.exists(base + "/fail"): sys.exit(3)
while os.path.exists(base + "/hold"): time.sleep(0.02)
out, src = sys.argv[sys.argv.index("-o") + 1], sys.argv[-1]
r = wave.open(src); x = np.frombuffer(r.readframes(r.getnframes()), "<i2").reshape(-1, r.getnchannels())
os.makedirs(out, exist_ok=True)
w = wave.open(os.path.join(out, os.path.basename(src)), "wb"); w.setnchannels(x.shape[1]); w.setsampwidth(2); w.setframerate(48000)
w.writeframes((-(x[:-1440] // 2)).astype("<i2").tobytes()); w.close()
'''


def flag(name, on):
    p = os.path.join(R.WORK, name)
    open(p, "w").close() if on else os.path.exists(p) and os.remove(p)


def runs():
    p = os.path.join(R.WORK, "runs")
    return os.path.getsize(p) if os.path.exists(p) else 0


def media():
    rng = np.random.default_rng(5)
    # up to 4 kHz, so that the export's sound encoder leaves it as it is
    f = np.fft.rfft(rng.standard_normal((RATE * SECONDS, 2)), axis=0)
    f[4000 * SECONDS:] = 0
    x = (np.fft.irfft(f, axis=0) * 8000).clip(-20000, 20000).astype("<i2")
    raw = os.path.join(R.WORK, "x.raw")
    x.tofile(raw)
    subprocess.run(["ffmpeg", "-v", "error", "-y", "-f", "lavfi", "-i", f"color=gray:s=320x180:r=25:d={SECONDS}", "-f", "s16le", "-ar", str(RATE), "-ac", "2",
                    "-i", raw, "-c:v", "libx264", "-preset", "ultrafast", "-c:a", "pcm_s16le", FILE], check=True)
    os.remove(raw)
    with open(MODEL, "w") as f:
        f.write(PROGRAM)
    os.chmod(MODEL, os.stat(MODEL).st_mode & ~stat.S_IXUSR)     # as a download is
    return x.astype(np.float64) / 32768


def pair(cid, start, dur, off, speed=1, fx=None):
    a, b = S.pair(cid, start, dur, off, speed)
    for c in (a, b):
        c.update(itemPath="file://" + FILE, itemName=os.path.basename(FILE))
    if fx is not None:
        b["effects"] = J([voice(fx)])
    return [a, b]


def voice(strength, on=True):
    return {"id": "cv", "type": "cleanvoice", "name": "Clean Voice", "enabled": on, "params": {"strength": strength}}


def export(api, folder, tag, seconds):
    f = export_rows(api, folder, tag, api.eval(f"{P}.clipsArray()"), seconds)
    return f and N.F.sound(f)


def export_rows(api, folder, tag, rows, seconds):
    f = os.path.join(R.WORK, tag + ".mkv")
    pos = R.log_pos()
    st = {"format": "MKV", "codec": "H.264", "resolution": f"{R.W}x{R.H}", "framerate": "25 fps", "bitrate": 5, "gpuEncoder": "cpu", "quality": "", "projectDir": folder}
    jid = api.exec(f"""var te = {E}, s = {J(st)}; s.canvasWidth = te.canvasWidth; s.canvasHeight = te.canvasHeight; s.glTimeline = te.glMode;
        return Backend.renderEngine.startRender({J(f)}, {J(rows)}, {seconds}, s);""")
    if jid < 0:
        return None
    wait_until(lambda: R.jobs_idle(api) is True, 120, "render " + tag)
    check(f"{tag}: render ends well", R.job_result(R.log_tail_since(pos), jid) == "eos", {})
    return f


LATE = []       # samples the export's sound encoder puts in front: measured on the clip without the effect


def gain(s, x, t, media_t, n=19200, room=4000):
    """The sound at t of the timeline against the recording at media_t: (gain, what is left over, samples late)."""
    a = s[int(round(t * RATE)):][:n + 2 * room, 0]
    b = x[int(round(media_t * RATE)) + room:][:n, 0]
    size = 1 << 16
    c = np.fft.irfft(np.fft.rfft(a, size) * np.conj(np.fft.rfft(b, size)), size)[:2 * room]
    d = int(np.abs(c).argmax())
    a = a[d:d + n]
    g = float(a @ b / (b @ b))
    return round(g, 4), round(float(np.sqrt(((a - g * b) ** 2).mean() / (b ** 2).mean())), 4), d - room


def is_gain(tag, s, x, want, places):
    got = {t: gain(s, x, t, m) for t, m in places}
    if not LATE:
        LATE.append(got[places[0][0]][2])
    check(tag, all(abs(g - want) < 0.06 * max(1, abs(want)) and r < 0.35 * abs(want) and abs(d - LATE[0]) <= 2 for g, r, d in got.values()), {"want": want, "late": LATE, "gain, rest, late": got})


def state(api):
    return api.eval(f"CleanVoice.state({J('file://' + FILE)})")


def main():
    x = media()
    api = GcsApi(timeout=90)
    wait_until(lambda: api.eval(f"!!(editingWorkspaceLoader.item && {P})") is True, 60, "workspace")
    api.exec("root.currentWorkspace = 'Effects'; return true;")
    text = lambda: api.eval("(function(){function F(o){if(!o)return null; if(o.objectName==='cleanVoiceText')return o; var c=o.children||[];"  # noqa: E731
                            "for(var i=0;i<c.length;i++){var r=F(c[i]);if(r)return r} return null} var t=F(root.contentItem); return t && t.visible ? t.text : ''})()")
    # --- without the model
    path, _, _ = S.load(api, pair("a", 0, 4, 100) + pair("b", 4, 4, 118))
    folder = os.path.dirname(path)
    api.exec("root.currentWorkspace = 'Effects'; return true;"); ready(api)
    check("nothing is made that nobody asked for", state(api) == "no-model" and runs() == 0, {"state": state(api)})
    u = undo_count(api)
    api.exec(f"{P}.beginUndoableEdit(); {P}.setClipEffects('ba', {J([voice(100)])}, true); {P}.commitUndoableEdit('Add'); {P}.selectOnly('ba'); return true;"); ready(api)
    check("the effect is one undo step", undo_count(api) == u + 1, {})
    snap("clean_voice_no_model.png")
    check("the panel says what is missing", "not downloaded" in text(), {"text": text()})
    check("no model: an export is refused", export(api, folder, "nomodel", 8) is None, {})

    # --- the model comes: held, then failing, then well
    flag("hold", True)
    api.exec(f"CleanVoice.setForTests({J(MODEL)}); CleanVoice.request({J(FILE)}); return true;")
    wait_until(lambda: state(api) == "running" and runs() == 1, 30, "running")
    snap("clean_voice_running.png")
    check("... that it is being made", "Cleaning the sound" in text(), {"text": text()})
    check("while it is made: an export is refused", export(api, folder, "early", 8) is None, {})
    api.exec("CleanVoice.cancelAll(); return true;")
    left = glob.glob(folder + "/.cache/clean-voice/*/*")
    check("cancelled: nothing is left behind", left == [] and state(api) == "", {"left": left, "state": state(api)})
    flag("hold", False); flag("fail", True)
    api.exec(f"CleanVoice.request({J(FILE)}); return true;")
    wait_until(lambda: state(api) == "failed", 30, "failed")
    check("a failure says why and leaves nothing behind", "error" in api.eval(f"CleanVoice.why({J(FILE)})") and glob.glob(folder + "/.cache/clean-voice/*/*") == [], {})
    flag("fail", False)
    n = runs()
    api.exec(f"CleanVoice.retry({J(FILE)}); return true;")
    wait_until(lambda: state(api) == "ready", 90, "ready")
    ready(api)
    made = glob.glob(folder + "/.cache/clean-voice/0/*")
    check("made once, in pieces, one file in the cache", runs() - n == 3 and len(made) == 1 and made[0].endswith(".wav"), {"runs": runs() - n, "files": made})
    with wave.open(made[0]) as w:
        c = np.frombuffer(w.readframes(w.getnframes()), "<i2").reshape(-1, w.getnchannels()) / 32768.0
        d = np.abs(c + x[:len(c)] / 2).max()
        check("the pieces fit together to the sample, to the end", w.getnchannels() == 2 and len(c) == len(x) and d < 3 / 32768, {"frames": [len(c), len(x)], "worst": float(d * 32768)})
    snap("clean_voice_ready.png")
    badge = ("(function(){var l=[];(function F(o){if(!o)return;if(o.objectName==='fxBadge'&&o.visible&&o.width>0)l.push(o);var c=o.children||[];for(var i=0;i<c.length;i++)F(c[i])})(%s);"
             "return l.map(function(b){var p=b.mapToGlobal(b.width/2,b.height/2);return [p.x,p.y]})})()" % P)
    api.exec("root.currentWorkspace = 'Editing'; return true;"); ready(api)
    spots = api.eval(badge)
    subprocess.run(["xdotool", "mousemove", "--sync", str(int(spots[0][0])), str(int(spots[0][1]))], check=False)
    tip = "(function(){var t='';(function F(o){if(!o)return;if(o.objectName==='fxBadge'&&o.visible)t=t||o.tipOpen;var c=o.children||[];for(var i=0;i<c.length;i++)F(c[i])})(%s);return t})()" % P
    wait_until(lambda: api.eval(tip), 5, "the tooltip of the fx mark")
    settle()
    snap("clip_fx_tooltip.png")
    check("the sound clip has the fx mark, its tooltip names the effect", len(spots) == 1 and api.eval(tip) == "Clean Voice", {"marks": spots})
    g = {"type": "grade", "nodes": [{"id": "n1", "type": "corrector", "label": "Warm", "enabled": True, "params": {"temperature": 0.5, "windows": [{"type": "circle", "on": True}]}},
                                    {"id": "n2", "type": "corrector", "enabled": False, "params": {"fx": [{"type": "blur", "enabled": True, "params": {}}]}}, {"id": "n3", "type": "corrector", "enabled": True, "params": {}}]}
    check("the G mark's tooltip: what each node does", api.eval(f"{P}.gradeNames(JSON.stringify([{json.dumps(g)}]))") == "01 Warm: Primaries, Window\n02: Blur (off)", {"text": api.eval(f"{P}.gradeNames(JSON.stringify([{json.dumps(g)}]))")})
    api.exec("root.currentWorkspace = 'Effects'; return true;"); ready(api)
    check("... and nothing when it is there", text() == "", {"text": text()})
    d = lambda p: api.eval(f"{E}.clipEffectParamDebug('ba', 'cv', '{p}', [])")  # noqa: E731
    check("the preview has it, at the clip's place in the recording, without a rebuild", d("location").get("value") == made[0] and int(d("time-offset").get("value", -1)) == 118 * 10**9,
          {"location": d("location"), "offset": d("time-offset")})

    # --- the waveform on the clip (the stand-in halves the sound)
    api.exec("root.currentWorkspace = 'Editing'; return true;"); settle()
    wave_of = lambda cid: api.eval("(function(){function F(o){if(!o)return null; if(o.objectName==='clipWaveform' && o.parent.parent.clipId==='" + cid + "')return o; var c=o.children||[];"  # noqa: E731
                                   "for(var i=0;i<c.length;i++){var r=F(c[i]);if(r)return r} return null} var w=F(root.contentItem); if(!w) return null;"
                                   "var o=w.parent.parent, n=o.waveformData.length, a=0, b=0; for(var i=0;i<n;i++){a+=o.waveformData[i].max; b+=o.heardWaveform[i].max} return {n:n, ratio:b/a, faint:o.cleanWaveformPath!==''}})()")
    sound = os.path.join(R.WORK, "own.wfm")
    api.exec(f"Backend.waveformGenerator.generateWaveform({J(FILE)}, {J(sound)}, 'own'); return true;")
    wait_until(lambda: os.path.exists(sound) and os.path.getsize(sound) >= 16 + 8 * 100 * SECONDS, 60, "waveform of the original")
    api.exec(f"var m={P}.clipsModel; for (var i=0;i<m.count;i++) if (m.get(i).trackId==='A1') m.setProperty(i,'waveformPath',{J(sound)}); return true;")
    wait_until(lambda: (wave_of("ba") or {}).get("faint") is True, 30, "waveform of the cleaned sound")
    w = {c: wave_of(c) for c in ("aa", "ba")}
    check("the waveform shows what is heard", w["ba"]["n"] >= 400 and abs(w["ba"]["ratio"] - 0.5) < 0.05 and w["aa"]["ratio"] == 1 and not w["aa"]["faint"], w)
    # where it stands: the loudest hundredths of a piece at 200 s of the recording, in both files
    peaks = lambda f, side: np.array([abs(p[side]) for p in api.eval(f"Backend.waveformGenerator.loadWaveformSlice({J(f)}, 200, 4)")])  # noqa: E731
    a, b = peaks(sound, "max"), peaks(made[0][:-4] + ".wfm", "min")      # (the stand-in turns it upside down)
    true = np.maximum(x[200 * RATE:204 * RATE].mean(1).reshape(400, 480).max(1), 0)
    fit = [round(float(np.corrcoef(p, true)[0, 1]), 3) for p in (a, b)]
    check("both waveforms stand at their time, late in a recording too", len(a) == len(b) == 400 and fit[0] > 0.6 and fit[1] > 0.99, {"like the sound": fit})
    settle(); snap("clean_voice_waveform.png")
    api.exec("root.currentWorkspace = 'Effects'; return true;"); ready(api)

    # --- what is heard
    s = export(api, folder, "full", 8)
    is_gain("the clip without it: the original", s, x, 1, [(1, 101), (3, 103)])
    is_gain("100: only the cleaned sound, over a joint of two pieces too", s, x, -0.5, [(4.2, 118.2), (5.9, 119.9), (7, 121)])
    api.exec(f"{P}.setClipEffects('ba', {J([voice(50)])}, true); return true;"); ready(api)
    is_gain("50: half and half", export(api, folder, "half", 8), x, 0.25, [(5, 119), (7, 121)])
    api.exec(f"{P}.setClipEffects('ba', {J([voice(100, False)])}, true); return true;"); ready(api)
    is_gain("switched off: the original", export(api, folder, "off", 8), x, 1, [(5, 119)])

    # --- its place in the recording follows every edit
    api.exec(f"{P}.setClipEffects('ba', {J([voice(100)])}, true); {E}.seek(5000); return true;"); ready(api)
    api.tool("split_clips", {"clipIds": ["b"], "at_s": 5.0}, source="ai", client="claude"); ready(api)
    is_gain("split", export(api, folder, "split", 8), x, -0.5, [(4.5, 118.5), (5.2, 119.2), (7, 121)])
    api.tool("undo", {}, source="ai", client="claude"); ready(api)
    r = api.tool("trim_clip", {"clipId": "b", "side": "start", "at_s": 5.0, "ripple": False}, source="ai", client="claude"); ready(api)
    c = [c for c in api.eval(f"{P}.clipsArray()") if c["clipId"] == "ba"][0]
    check("the head trimmed: the preview's sound is from the new place", abs(c["sourceOffset"] - 119) < 1e-6 and int(d("time-offset")["value"]) == 119 * 10**9, {"clip": c["sourceOffset"], "offset": d("time-offset"), "r": str(r)[:300]})
    is_gain("... the export's too", export(api, folder, "trim", c["startTime"] + 3), x, -0.5, [(c["startTime"] + 0.5, 119.5), (c["startTime"] + 2, 121)])

    # --- a clip at 200%, inside a timeline
    level = lambda s, a, b: float(np.sqrt((s[int(a * RATE):int(b * RATE)] ** 2).mean() / (x ** 2).mean()))  # noqa: E731
    rows = N.nested(pair("i", 0.0, 1.5, 118.0, 2, 100) + pair("j", 1.5, 1.5, 30.0, 1, 100), 0.0, 3.0, 0.0)
    N.put(api, rows)
    s = N.F.sound(export_rows(api, folder, "nest", rows, 3))
    check("inside a timeline, at 200%: only the cleaned sound", abs(level(s, 0.3, 1.3) - 0.5) < 0.06, {"level": level(s, 0.3, 1.3)})
    is_gain("inside a timeline: in its place", s, x, -0.5, [(1.7, 30.2), (2.4, 30.9)])

    S.load(api, pair("a", 0, 4, 10, 1, 100) + pair("b", 5, 2, 200, 1, 100)); ready(api)
    folder = api.eval("root.projectDir !== undefined ? root.projectDir : Backend.getSetting('project/location', '')") or folder
    wait_until(lambda: state(api) == "ready", 90, "made again for another project")
    ready(api)
    is_gain("another project makes its own", export(api, folder, "second", 7), x, -0.5, [(1, 11), (5.5, 200.5)])
    print("    folder:", folder, flush=True)


if __name__ == "__main__":
    main()
    sys.exit(1 if R.fails else 0)
