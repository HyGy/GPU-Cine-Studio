#!/usr/bin/env python3
"""Drives the program in the container of try_packages.sh from outside."""
import json
import os
import subprocess
import sys
import time

import numpy  # noqa: F401  (before tests/ui is on the path: it has an inspect.py)

kind, out, box = sys.argv[1:4]
sock = os.path.join(out, kind + ".sock")
os.environ["GCS_TEST_API_SOCKET"] = os.environ["GCS_API_SOCKET"] = sock
os.environ["GCS_RENDER_EQUIV_OUT"] = os.environ["RE_APP_WORK"] = os.environ["GCS_RENDER_TAP"] = out
os.environ["GCS_RENDER_TAP_FRAMES"] = "12"
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [os.path.join(HERE, "..", "ui"), os.path.join(HERE, "..", "render_equiv")]
t = time.time()
while not os.path.exists(sock) and time.time() - t < 600:
    time.sleep(1)
time.sleep(6)
from gcs_api import GcsApi, settle  # noqa: E402

fails = []


def check(name, ok, more=""):
    print("ok  " if ok else "FAIL", name, more, flush=True)
    if not ok:
        fails.append(name)


api = GcsApi(socket_path=sock, timeout=60)
media = os.environ["RE_MEDIA"]
names = [n for n in ("pic.mp4", "bars.mp4") if os.path.exists(os.path.join(media, n))]


def snap(n):
    subprocess.run(["docker", "exec", "-u", "tester", "-e", "DISPLAY=:50", box, "import", "-window", "root", f"/out/{n}.png"])


import test_app_timelines as T  # noqa: E402

# the project is written outside, but its place must be the same inside: /out/proj
path, n1, n2 = T.make_project(os.path.join(out, "proj"))
subprocess.run(["chmod", "-R", "a+rwX", os.path.join(out, "proj")])
inside = "/out/" + os.path.relpath(path, out)
api.exec("codecMissingDialog.close(); return true;")
api.exec(f"root.loadProject({json.dumps(inside)}); return true;")
P, E = "root.timelinePanelRef", "root.timelineEngineRef"
try:
    api.wait_for(f"!!(root.isProjectOpen && {P} && !loadingDialog.visible && {P}.clipsModel.count === {n1})", 60)
    check("a project opens", True)
except Exception as e:  # noqa: BLE001
    check("a project opens", False, str(e)[:200]); snap("failed"); sys.exit(1)
for w in ("Logging", "Effects", "Colour", "Render", "Editing"):
    api.exec(f"root.currentWorkspace = '{w}'; return true;"); settle(); snap("page_" + w)
a = api.eval(f"{E}.position")
api.exec(f"{E}.play(); return true;"); time.sleep(4)
b = api.eval(f"{E}.position")
api.exec(f"{E}.pause(); return true;"); settle()
check("it plays", b != a, f"{a} -> {b}")
snap("played")
for enc, name in (("x264enc", "render.mp4"), ("x264enc", "render.mkv")):
    T.R.start_render(api, "/out/" + name, enc)
    f = os.path.join(out, name)
    r = subprocess.run(["ffprobe", "-v", "error", "-show_entries", "stream=codec_name:format=duration", "-of", "csv=p=0", f], capture_output=True, text=True)
    err = subprocess.run(["ffmpeg", "-v", "error", "-i", f, "-f", "null", "-"], capture_output=True, text=True).stderr
    check("it renders " + name, r.returncode == 0 and "h264" in r.stdout and not err, r.stdout.replace("\n", " ") + r.stderr + err[:200])
check("speech recognition is there", api.eval("Speech.available") is True)
check("clips with another speed can be played", api.eval(f"{E}.speedMissing(true)") == "", api.eval(f"{E}.speedMissing(true)"))
print("PASS" if not fails else "FAIL " + ", ".join(fails))
