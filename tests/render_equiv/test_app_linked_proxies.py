#!/usr/bin/env python3
"""A linked timeline plays from the ready proxies of its own project.

The "proxy" of bars.mp4 in the other project is a plain magenta picture, so it
is seen which file plays. The other project's .cache is only read; a proxy of
another version of the source is not used; the render takes the originals.

Run through tests/render_equiv/run_app.sh (RE_TEST_SCRIPT).
"""
import json
import os
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import test_app_render as R  # noqa: E402
import test_app_timeline_file as F  # noqa: E402
import test_app_timelines as T  # noqa: E402
from clip_common import snap  # noqa: E402
from gcs_api import GcsApi, settle  # noqa: E402

check, wait_until, P, E = R.check, R.wait_until, R.P, R.E
S, J = "root.timelineStoreRef", json.dumps
SET = "320x180@h264_intra"


def main():
    api = GcsApi(timeout=90)
    wait_until(lambda: api.eval(f"!!(editingWorkspaceLoader.item && {P})") is True, 60, "workspace")
    intro, _, _ = T.make_project(os.path.join(R.WORK, "lprox/intro"))
    path, _, _ = T.make_project(os.path.join(R.WORK, "lprox/film"))
    bars = os.path.join(R.MEDIA, "bars.mp4")
    cache = os.path.join(os.path.dirname(intro), ".cache")
    os.makedirs(os.path.join(cache, "proxies"), exist_ok=True)
    subprocess.run(["ffmpeg", "-v", "error", "-y", "-f", "lavfi", "-i", "color=magenta:s=320x180:r=25:d=4", "-c:v", "libx264", "-g", "1",
                    "-pix_fmt", "yuv420p", os.path.join(cache, "proxies", "bars.mp4")], check=True)
    reg = os.path.join(cache, "cache_registry.json")

    def registry(size):
        with open(reg, "w") as f:
            json.dump({"version": 3, "items": {"item_bars.mp4": {"sourcePath": bars, "sourceSize": size, "proxies": {
                SET: {"status": "ready", "path": "proxies/bars.mp4", "progress": 100, "format": "h264_intra"}}}}}, f)
    registry(os.path.getsize(bars))
    before = {n: os.stat(os.path.join(d, n)).st_mtime_ns for d, _, fs in os.walk(cache) for n in fs}

    # this project: only the linked timeline's name for now; proxies on, the originals active
    with open(path) as f:
        proj = json.load(f)
    proj["projectSettings"]["proxy"]["enabled"] = True
    proj["timelines"]["active"] = "tl2"
    proj["timelines"]["items"][1]["state"]["clips"] = []
    proj["projectBin"]["sourceFiles"] = []
    with open(path, "w") as f:
        json.dump(proj, f)
    F.open_project(api, path, 2)
    r = api.eval(f"{S}.addLink({J(intro)}, 'tl1')")
    api.tool("add_clip", {"timelineId": "lnk1", "trackId": "V1", "start_s": 0}, source="ai", client="claude")
    settle(f"{E}.previewSettled()", 30)
    look = lambda tag: F.pictures(api, tag, [5.0])[0]  # noqa: E731
    magenta = lambda p: bool(p[:, :, 0].mean() > 200 and p[:, :, 1].mean() < 60 and p[:, :, 2].mean() > 200)  # noqa: E731
    used = lambda: api.eval(f"Backend.installedProxyFor({J(bars)})")  # noqa: E731
    plain = look("a")
    row = "(function(){function f(o){if(!o)return null;if(o.objectName==='activeProxyRow')return o;var c=o.children||[];for(var i=0;i<c.length;i++){var r=f(c[i]);if(r)return r}return null}return f(root.contentItem)})()"
    check("the originals first; the other project's set can be chosen", r["ok"] and not magenta(plain) and used() == ""
          and api.eval(row + ".variantKeys") == ["", SET], {"link": r, "keys": api.eval(row + ".variantKeys")})

    def choose(v):
        api.exec(f"Backend.setProxyActiveVariant({J(v)}); root.beginProxySwitch('x', function() {{ return Backend.refreshProxyInstallations() }}); return true;")
        wait_until(lambda: api.eval("root.proxySwitchBusy") is False, 60, "the switch")
        settle(f"{E}.previewSettled()", 30)

    choose(SET)
    check("the linked timeline plays from its own project's proxy", used() == os.path.join(cache, "proxies", "bars.mp4") and magenta(look("b")), {"used": used()})
    snap("linked_proxy.png")

    # --- the render: the originals
    out = os.path.join(R.WORK, "lprox/out.mkv")
    R.start_render(api, out, "x264enc")
    raw = subprocess.run(["ffmpeg", "-v", "error", "-ss", "5", "-i", out, "-frames:v", "1", "-f", "rawvideo", "-pix_fmt", "rgb24", "-"], capture_output=True).stdout
    m = [sum(raw[c::3]) / max(1, len(raw) // 3) for c in range(3)]
    check("the render takes the originals", len(raw) > 0 and all(abs(m[c] - plain[:, :, c].mean()) < 6 for c in range(3)),
          {"render": m, "preview": [float(plain[:, :, c].mean()) for c in range(3)]})

    choose("960x540@h264_intra")
    check("a set it does not have: the nearest one", magenta(look("c")), {"used": used()})
    api.exec("root.saveProject(); return true;"); settle()
    F.open_project(api, path, 2); settle(f"{E}.previewSettled()", 30)
    check("the same after opening the project again", magenta(look("d")), {"used": used()})
    check("the other project's cache was not touched", before == {n: os.stat(os.path.join(d, n)).st_mtime_ns for d, _, fs in os.walk(cache) for n in fs}, {})

    registry(12345)
    choose("")
    check("back to the originals", used() == "" and not magenta(look("e")), {})
    choose(SET)
    check("the proxy of another version of the file is not used", used() == "" and not magenta(look("f")), {"used": used()})

    # --- the bottom row of the monitor in a narrow window
    api.exec("root.showNormal(); root.width = 1100; return true;"); settle(timeout=1)
    b = api.eval(f"(function(){{var r={row}, t=r.parent.children[0], a=t.mapToItem(null,t.width,0).x, b=r.mapToItem(null,0,0).x; return [t.objectName, a, b, r.parent.width]}})()")
    snap("monitor_row_narrow.png")
    check("narrow: the proxy list does not cover the buttons", b[0] == "transportRow" and b[1] <= b[2] + 0.5, {"row": b})

    print("PASS" if not R.fails else "FAIL: " + ", ".join(R.fails), flush=True)
    return 0 if not R.fails else 1


if __name__ == "__main__":
    sys.exit(main())
