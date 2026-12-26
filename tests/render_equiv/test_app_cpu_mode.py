#!/usr/bin/env python3
"""CPU chosen in the top bar: nothing uses the GPU but the window itself.

  1  switched to CPU with a project open: CPU timeline, software decoders, the same picture;
     no hardware decoder / encoder and no GL element is made but those that show the picture
  2  a project opened, played and shown in the Clip Monitor in this mode: the same
  3  switched back: the GPU timeline again

GStreamer's own log says which elements were made: GST_DEBUG / GST_DEBUG_FILE come from tests/manifest.py.
"""
import json
import os
import re
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.append(os.path.join(HERE, "..", "ui"))
sys.path.insert(0, HERE)
from gcs_api import GcsApi, settle  # noqa: E402
import test_app_render as R  # noqa: E402
import test_app_timelines as T  # noqa: E402
import test_app_clip_monitor as C  # noqa: E402

P, E = T.P, T.E
check, wait_until = R.check, R.wait_until
LOG = os.environ["GST_DEBUG_FILE"]
DISPLAY = {"glshader", "glupload", "glcolorconvert", "gloverlaycompositor", "qml6glsink", "glsinkbin"}
GPU = re.compile(r"^(nv|cuda|gl|gcc(?!audio)|vulkan|vk|msdk|qsv|(va(?!lve)[a-z0-9]*(dec|enc|postproc|compositor|decodebin)$))")


def made(since):
    """Names of the elements made after this place of the log."""
    with open(LOG, errors="replace") as f:
        f.seek(since)
        return re.findall(r'creating element "([^"]+)"', f.read())


def gpu(names):
    # effects have one element for both, "gcc..." on the CPU path is told apart by its GL neighbours
    return sorted({n for n in names if GPU.match(n) and n not in DISPLAY and not n.startswith("gcc")})


def rest(api):
    wait_until(lambda: api.eval(f"!{E}.playing && {E}.commitStats().inFlight === false") is True, 30, "commit")
    settle()


def main():
    import numpy as np
    from PIL import Image
    api, t_end = None, time.time() + 90
    while api is None:
        try:
            api = GcsApi(timeout=90)
        except (FileNotFoundError, ConnectionRefusedError):
            if time.time() > t_end:
                raise
            time.sleep(0.5)
    wait_until(lambda: api.eval(f"!!(editingWorkspaceLoader.item && {P})") is True, 60, "workspace")
    was = api.eval("Backend.preferredDecoder")
    T.load_fixture(api, "one")
    check("GPU timeline at first", api.eval(f"[{E}.glMode, Backend.cpuMode]") == [True, False], {"decoder": was})
    work = os.path.dirname(LOG)

    def picture(name):
        path = os.path.join(work, name + ".rgba")
        info = R.grab(api, 200, path)       # graded clip
        a = np.fromfile(path, np.uint8).reshape(info["height"], -1, 4)[:, :, :3]
        Image.fromarray(a).save(os.path.join(work, name + ".png"))
        return a.astype(float)

    rest(api)
    before = picture("gpu")
    at = -1
    while at != os.path.getsize(LOG):       # thumbnails and waveforms are still being made at first
        at = os.path.getsize(LOG)
        time.sleep(1)
    api.exec('Backend.preferredDecoder = "cpu"; return true;')
    wait_until(lambda: api.eval(f"{E}.glMode === false && Backend.cpuMode") is True, 20, "CPU timeline")
    rest(api)
    after, names = picture("cpu"), made(at)
    check("switched to CPU: software decoders, no GPU element", not gpu(names) and "avdec_h264" in names,
          {"gpu": gpu(names), "made": len(names)})
    # (the median: sharp colour edges of 4:2:0 files are scaled up in another way)
    d = float(np.median(np.abs(before - after))) if before.shape == after.shape else -1
    check("the same picture", 0 <= d <= 2 and after.std() > 10, {"median difference": d})

    at = os.path.getsize(LOG)
    T.load_fixture(api, "two")
    rest(api)
    api.exec(f"{E}.play(); return true;")
    wait_until(lambda: api.eval(f"{E}.position > 3500") is True, 30, "playing through the transition")
    api.exec(f"{E}.pause(); return true;")
    api.exec("editingWorkspaceLoader.item.revealInBin('item_pic_a.mp4');"
             f"{C.SM}.showItem('item_pic_a.mp4'); return true;")
    wait_until(lambda: api.eval(f"{C.CE}.duration > 0 && !{C.CE}.isBusy()") is True, 30, "Clip Monitor")
    names = made(at)
    check("a project opened and played: the same", not gpu(names) and "avdec_h264" in names, {"gpu": gpu(names), "made": len(names)})

    api.exec(f"Backend.preferredDecoder = {json.dumps(was)}; return true;")
    wait_until(lambda: api.eval(f"{E}.glMode && !Backend.cpuMode") is True, 20, "GPU timeline")
    rest(api)
    d = float(np.abs(before - picture("gpu-again")).mean())
    check("switched back: the GPU timeline and its picture", d < 0.5, {"mean difference": d})
    print("\nRESULT:", "PASS" if not R.fails else "FAIL " + ", ".join(R.fails))
    return 1 if R.fails else 0


if __name__ == "__main__":
    sys.exit(main())
