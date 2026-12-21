#!/usr/bin/env python3
"""Proxy variants (resolution x format sets): add / generate missing / switch / delete /
persist (silent synthetic media).

  1  add 640x360 H.264 all-intra through the Proxy tab -> every bin video queued, ready, files in
     .cache/proxies/640x360-h264_intra/
  2  another format at the same size works; the same pair twice is refused
  3  a vanished file shows as missing; "generate missing" queues exactly that one
  4  the active proxy is switched in the monitor; generating another set neither changes it nor
     does switching it cancel queued generation
  5  delete the ACTIVE set: preview back on the original first, files + folder + registry gone,
     the list no longer has it
  6  save + reopen keeps the list and the active set
  7  cancelAllProxyGeneration, then "generate missing" queues again
  8  delete a set while its encode RUNS (long media): the encode stops, files/folder go, the same
     set can be added and generated again afterwards

Run through tests/ui/run_ui_test.sh (via the render_equiv wrapper).
"""
import json
import os
import shutil
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.append(os.path.join(HERE, "..", "ui"))   # tests/ui has an inspect.py: append, never insert
sys.path.insert(0, HERE)
from gcs_api import GcsApi  # noqa: E402
import test_app_render as R  # noqa: E402
from test_app_timelines import clip, tr  # noqa: E402

WORK, MEDIA = R.WORK, R.MEDIA
W, H = R.W, R.H
check = R.check
wait_until = R.wait_until
NAMES = ("pic.mp4", "bars.mp4")
CM = "Backend.cacheManager"
WS = "editingWorkspaceLoader.item"
LONG = ("long1.mp4",)
LONG_DIR = os.environ.get("PP_MEDIA", "/tmp/claude-1000/pp_longmedia")
K_H264 = ("640x360", "h264_intra")
K_LGOP = ("640x360", "h264_longgop")


def make_project(d, names, media_dir, fname, secs=4, res="640x360"):
    os.makedirs(d, exist_ok=True)
    for f in os.listdir(d):
        p = os.path.join(d, f)
        if os.path.isfile(p):
            os.remove(p)
    shutil.rmtree(os.path.join(d, ".cache"), ignore_errors=True)
    clips = [clip(f"p{i}", "V1", n, i * 4.0, 4.0, itemPath="file://" + os.path.join(media_dir, n))
             for i, n in enumerate(names)]
    dur = "00:%02d:%02d.00" % (secs // 60, secs % 60)
    src = [{"audioChannels": 0, "duration": dur, "id": "item_" + n,
            "metadata": {"duration": dur, "hasAudioStream": False, "frameRate": "25.00 fps",
                         "resolution": res, "videoCodec": "H.264"},
            "name": n, "path": "file://" + os.path.join(media_dir, n), "type": "video"} for n in names]
    proj = {
        "version": "1.0",
        "projectSettings": {"fileName": fname, "location": d, "name": "pv", "description": "",
                            "profile": {"width": W, "height": H, "fps": "25.00"},
                            "videoTracks": 1, "audioTracks": 1,
                            "thumbnails": {"video": False, "audio": False}, "decoder": "auto",
                            "proxy": {"enabled": True, "targetResolution": "640x360",
                                      "activeResolution": "Original (no proxy)", "format": "h264_intra",
                                      "variants": [], "activeVariant": "",
                                      "pauseDuringPlayback": False, "computeDevice": "cpu"},
                            "clipFitting": {"scaling": "fit", "anchorH": "center", "anchorV": "center"},
                            "renderQuality": {}, "currentWorkspace": "Editing"},
        "projectBin": {"sourceFiles": src},
        "timelines": {"count": 1, "active": "tl1", "nextId": 2, "items": [
            {"id": "tl1", "name": "Timeline 1", "settings": {"width": W, "height": H, "fps": "25.00"},
             "view": {"playhead_s": 0, "pps": 60, "contentX": 0, "contentY": 0, "trackHeight": 121},
             "state": {"clips": clips, "tracks": [tr("V1", "video"), tr("A1", "audio")],
                       "pixelsPerSecond": 60, "totalSeconds": 10, "masterVolume": 1,
                       "rippleAllTracks": False}}]},
        "audio": {}, "effects": {},
    }
    path = os.path.join(d, fname)
    with open(path, "w") as f:
        json.dump(proj, f, indent=2)
    return path


def load(api, path, nclips):
    api.exec("proxyBackfillPromptDialog.close(); return true;")
    R.load(api, path, nclips)


def stats(api, k):
    return api.eval(f"{CM}.proxyVariantStats('{k[0]}', '{k[1]}')")


def set_dir(path, k):
    return os.path.join(os.path.dirname(path), ".cache", "proxies", f"{k[0]}-{k[1]}")


def all_ready(api, k, n):
    s = stats(api, k)
    return s["ready"] == n and s["total"] == n


def installed(api, name, media_dir=None):
    return api.eval(f"Backend.installedProxyFor({json.dumps(os.path.join(media_dir or MEDIA, name))})")


def wait_switch(api, what):
    time.sleep(0.5)
    wait_until(lambda: api.eval("root.proxySwitchBusy") is False, 90, what)
    time.sleep(0.5)


def open_tab(api):
    api.exec("newProjectWindow.isNewProject = false; newProjectWindow.show(); return true;")
    time.sleep(0.8)


def registry_keys(path):
    with open(os.path.join(os.path.dirname(path), ".cache", "cache_registry.json")) as f:
        reg = json.load(f)
    keys = set()
    for it in reg.get("items", {}).values():
        keys.update(it.get("proxies", {}).keys())
    return keys


def registry_file(path):
    return os.path.join(os.path.dirname(path), ".cache", "cache_registry.json")


def registry_sets(path):
    with open(registry_file(path)) as f:
        return json.load(f).get("proxySets")


def saved_proxy(path):
    with open(path) as f:
        return json.load(f)["projectSettings"]["proxy"]


def main():
    api = GcsApi(timeout=90)
    path = make_project(os.path.join(WORK, "pvproj"), NAMES, MEDIA, "pv.gpucs")
    wait_until(lambda: api.eval("!!editingWorkspaceLoader.item") is True, 60, "workspace")
    api.exec("root.autosaveEnabled = false; return true;")
    load(api, path, len(NAMES))
    api.exec(f"{CM}.setProxyQueuePaused(false); return true;")
    n = len(NAMES)
    check("fresh project: empty list, original active",
          api.eval("Backend.proxyVariants().length") == 0 and api.eval("Backend.proxyActiveVariant()") == "", {})

    # 1. add through the Proxy tab
    open_tab(api)
    fmt_ids = api.eval("newProjectWindow.proxyFormats.map(function(f) { return f.id })")
    check("the format picker offers no MJPEG", isinstance(fmt_ids, list) and "mjpeg" not in fmt_ids
          and "h264_intra" in fmt_ids, {"ids": fmt_ids})
    added = api.eval("newProjectWindow.pxAddForTests('640x360', 'h264_intra')")
    wait_until(lambda: all_ready(api, K_H264, n), 120, "set 1 ready")
    d1 = set_dir(path, K_H264)
    files = sorted(os.listdir(d1)) if os.path.isdir(d1) else []
    flat = [f for f in os.listdir(os.path.join(os.path.dirname(path), ".cache", "proxies"))
            if os.path.isfile(os.path.join(os.path.dirname(path), ".cache", "proxies", f))]
    s = stats(api, K_H264)
    check("add: the set is queued for every bin video, all ready, files in the set's own folder",
          added is True and len(files) == n and not flat and s["ready"] == n and s["total"] == n
          and s["bytes"] > 0 and api.eval("Backend.proxyVariants().length") == 1,
          {"added": added, "files": files, "flat": flat, "stats": s})
    reg_paths = api.eval(f"[{CM}.getProxyPath('item_{NAMES[0]}', '640x360', 'h264_intra')]")
    check("the registry path is inside the set folder", "/proxies/640x360-h264_intra/" in reg_paths[0], {"p": reg_paths})

    # 2. second format at the same size; duplicate refused
    added2 = api.eval("newProjectWindow.pxAddForTests('640x360', 'h264_longgop')")
    wait_until(lambda: all_ready(api, K_LGOP, n), 120, "set 2 ready")
    dup_ui = api.eval("newProjectWindow.pxAddForTests('640x360', 'h264_longgop')")
    dup_be = api.eval("Backend.addProxyVariant('640x360', 'h264_longgop')")
    free = api.eval("newProjectWindow.pxRowsForTests().length")
    check("same size, other format works; the same pair twice is refused (dialog and backend)",
          added2 is True and dup_ui is False and dup_be is False and free == 2
          and os.path.isdir(set_dir(path, K_LGOP)), {"added2": added2, "dup_ui": dup_ui, "dup_be": dup_be, "rows": free})

    # 3. a vanished file = missing; generate missing queues exactly that one
    victim = os.path.join(d1, files[0])
    api.exec(f"{CM}.setProxyQueuePaused(true); return true;")
    os.remove(victim)
    s = stats(api, K_H264)
    check("a vanished file shows as missing", s["ready"] == n - 1 and s["missing"] == 1, s)
    queued = api.eval(f"{CM}.generateMissingProxies('640x360', 'h264_intra', 'cpu')")
    check("generate missing queues exactly the missing file", queued == 1 and stats(api, K_H264)["queued"] == 1,
          {"queued": queued, "stats": stats(api, K_H264)})
    again = api.eval(f"{CM}.generateMissingProxies('640x360', 'h264_intra', 'cpu')")
    api.exec(f"{CM}.setProxyQueuePaused(false); return true;")
    wait_until(lambda: all_ready(api, K_H264, n), 120, "missing regenerated")
    check("nothing is queued twice; the missing one is ready again", again == 0 and len(os.listdir(d1)) == n,
          {"again": again, "files": os.listdir(d1)})

    # 4. active proxy: switched in the monitor; generation and viewing are independent
    api.exec("newProjectWindow.close(); return true;")
    api.exec(f"{WS}.projectMonitor.switchActiveProxy('640x360@h264_intra'); return true;")
    wait_switch(api, "switch to the proxy")
    inst = installed(api, NAMES[0])
    check("monitor switch: the preview plays the set's proxy",
          api.eval("Backend.proxyActiveVariant()") == "640x360@h264_intra" and "/640x360-h264_intra/" in inst,
          {"installed": inst})
    # a set whose files are all ready already (e.g. re-added after an unsaved session) shows in the
    # Active proxy combo at once - no proxyReady comes for it
    vk = f"(function(){{function F(o,n){{if(!o)return null;if(o.objectName===n)return o;var c=o.children||[];for(var i=0;i<c.length;i++){{var r=F(c[i],n);if(r)return r}}return null}} var r=F({WS}.projectMonitor,'activeProxyRow'); return r ? r.variantKeys : null}})()"
    api.eval("Backend.removeProxyVariantFromList('640x360', 'h264_longgop')"); time.sleep(0.3)
    k0 = api.eval(vk)
    api.eval("Backend.addProxyVariant('640x360', 'h264_longgop')"); time.sleep(0.3)
    k1 = api.eval(vk)
    check("Active proxy combo: a re-added set with all files ready is listed at once",
          k0 is not None and "640x360@h264_longgop" not in k0 and "640x360@h264_longgop" in k1, {"before": k0, "after": k1})
    api.exec(f"{CM}.setProxyQueuePaused(true); return true;")
    api.eval("Backend.addProxyVariant('960x540', 'h264_intra')")
    q = api.eval(f"{CM}.generateMissingProxies('960x540', 'h264_intra', 'cpu')")
    check("generating another set does not change the active proxy",
          q == n and api.eval("Backend.proxyActiveVariant()") == "640x360@h264_intra"
          and installed(api, NAMES[0]) == inst, {"queued": q})
    api.exec(f"{WS}.projectMonitor.switchActiveProxy('640x360@h264_longgop'); return true;")
    wait_switch(api, "switch to h264_longgop")
    pend = api.eval(f"{CM}.pendingProxyCount()")
    inst2 = installed(api, NAMES[0])
    check("switching the active proxy does not cancel queued generation",
          pend == n and stats(api, ("960x540", "h264_intra"))["queued"] == n and "/640x360-h264_longgop/" in inst2,
          {"pending": pend, "installed": inst2})
    api.exec(f"{CM}.setProxyQueuePaused(false); return true;")
    wait_until(lambda: all_ready(api, ("960x540", "h264_intra"), n), 120, "queued set generated meanwhile")
    check("the queued set was generated while another one is previewed",
          api.eval("Backend.proxyActiveVariant()") == "640x360@h264_longgop" and "/640x360-h264_longgop/" in installed(api, NAMES[0]), {})
    api.exec(f"{WS}.projectMonitor.switchActiveProxy('640x360@h264_intra'); return true;")
    wait_switch(api, "back to h264")

    # 5. delete the ACTIVE set through the dialog (confirmation accepted)
    open_tab(api)
    api.exec("root.autosaveEnabled = false; return true;")
    asked = api.eval("newProjectWindow.pxAskRemoveForTests('640x360@h264_intra')")
    time.sleep(0.5)
    api.exec("newProjectWindow.pxAcceptRemoveForTests(); return true;")
    t0 = time.time()
    state_at_gone = None
    while time.time() - t0 < 90:
        if not os.path.isdir(d1):
            state_at_gone = {"installed": installed(api, NAMES[0]), "active": api.eval("Backend.proxyActiveVariant()")}
            break
        time.sleep(0.05)
    time.sleep(1.5)
    keys = registry_keys(path)
    lst = [v["key"] for v in api.eval("Backend.proxyVariants()")]
    check("delete the active set: the preview was on the original before its files went",
          asked is True and state_at_gone is not None and state_at_gone["installed"] == ""
          and state_at_gone["active"] == "", {"asked": asked, "at_gone": state_at_gone})
    check("delete: folder, registry entries and the list entry are gone",
          not os.path.isdir(d1) and "640x360@h264_intra" not in keys and "640x360@h264_intra" not in lst
          and "640x360@h264_longgop" in lst and api.eval("root.proxySwitchBusy") is False,
          {"keys": sorted(keys), "list": lst})
    api.exec("newProjectWindow.close(); return true;")

    # 6. the list lives in the cache registry: on disk without any project save
    check("the list is in the cache registry although the project was never saved",
          sorted(registry_sets(path)) == ["640x360@h264_longgop", "960x540@h264_intra"], {"sets": registry_sets(path)})
    api.exec("root.saveProject(); return true;")
    time.sleep(1)
    f = saved_proxy(path)
    check("saved file has the active set but no list (older keys kept)",
          "variants" not in f and f["activeVariant"] == ""
          and f["activeResolution"] == "Original (no proxy)" and "targetResolution" in f and "format" in f, f)
    api.exec(f"{WS}.projectMonitor.switchActiveProxy('640x360@h264_longgop'); return true;")
    wait_switch(api, "switch to h264_longgop for save")
    api.exec("root.saveProject(); return true;")
    time.sleep(1)
    load(api, path, len(NAMES))
    lst = sorted(v["key"] for v in api.eval("Backend.proxyVariants()"))
    check("reopen: list and active set persist",
          lst == ["640x360@h264_longgop", "960x540@h264_intra"] and api.eval("Backend.proxyActiveVariant()") == "640x360@h264_longgop",
          {"list": lst})
    # 6b. a set added and never saved is still there after reopening
    api.eval("Backend.addProxyVariant('320x180', 'h264_longgop')")
    load(api, path, len(NAMES))
    lst2 = sorted(v["key"] for v in api.eval("Backend.proxyVariants()"))
    check("a set added without a project save survives the reopen (even with no file yet)",
          "320x180@h264_longgop" in lst2 and len(lst2) == 3, {"list": lst2})
    api.eval("Backend.removeProxyVariantFromList('320x180', 'h264_longgop')")
    # 6c. another project's registry is untouched while a new project is being set up,
    # and a registry with ready files but no list starts with the sets that have files
    other = make_project(os.path.join(WORK, "pvother"), NAMES, MEDIA, "pvo.gpucs")
    before = registry_sets(path)
    api.eval("Backend.setProxyVariantsForNewProject([{resolution: '128x72', format: 'h264_intra'}])")
    check("a new project's list does not go into the open project's registry",
          registry_sets(path) == before and "128x72@h264_intra" not in [v["key"] for v in api.eval("Backend.proxyVariants()")],
          {"sets": registry_sets(path)})
    load(api, other, len(NAMES))
    check("another project has its own (empty) list", api.eval("Backend.proxyVariants().length") == 0, {})
    with open(registry_file(path)) as rf:
        reg = json.load(rf)
    del reg["proxySets"]
    with open(registry_file(path), "w") as rf:
        json.dump(reg, rf)
    load(api, path, len(NAMES))
    lst3 = [v["key"] for v in api.eval("Backend.proxyVariants()")]
    check("a registry without a list: the sets with ready files are listed",
          "640x360@h264_longgop" in lst3 and all(k in registry_keys(path) for k in lst3), {"list": lst3})
    # 7. cancelAllProxyGeneration, then generate missing queues again
    api.exec(f"{CM}.setProxyQueuePaused(true); return true;")
    api.eval("Backend.addProxyVariant('320x180', 'h264_intra')")
    q1 = api.eval(f"{CM}.generateMissingProxies('320x180', 'h264_intra', 'cpu')")
    api.exec(f"{CM}.cancelAllProxyGeneration(); return true;")
    st = stats(api, ("320x180", "h264_intra"))
    q2 = api.eval(f"{CM}.generateMissingProxies('320x180', 'h264_intra', 'cpu')")
    api.exec(f"{CM}.setProxyQueuePaused(false); return true;")
    wait_until(lambda: all_ready(api, ("320x180", "h264_intra"), n), 120, "requeued set ready")
    check("cancelAll leaves nothing 'pending'; generate missing queues the set again and it completes",
          q1 == n and st["queued"] == 0 and q2 == n, {"first": q1, "after_cancel": st, "second": q2})

    # 8. delete a set while its encode runs (long media)
    if not os.path.exists(os.path.join(LONG_DIR, LONG[0])):
        print("SKIP running-encode delete: no long media in", LONG_DIR)
    else:
        lpath = make_project(os.path.join(WORK, "pvlong"), LONG, LONG_DIR, "pvl.gpucs", secs=400, res="1920x1080")
        load(api, lpath, len(LONG))
        api.exec(f"{CM}.setProxyQueuePaused(false); return true;")
        k = ("320x180", "h264_intra")
        api.eval("Backend.addProxyVariant('320x180', 'h264_intra')")
        api.eval(f"{CM}.generateMissingProxies('320x180', 'h264_intra', 'cpu')")
        wait_until(lambda: stats(api, k)["generating"] == 1 and stats(api, k)["progress"] >= 2, 90, "encode running")
        dpath = set_dir(lpath, k)
        api.eval("root.deleteProxySet('320x180', 'h264_intra')")
        wait_until(lambda: api.eval(f"{CM}.generatingProxyCount") == 0 and not os.path.isdir(dpath), 60, "delete done")
        time.sleep(1.5)
        s = stats(api, k)
        check("delete while encoding: the encode stops, its files and folder are gone, nothing left in the registry",
              s["generating"] == 0 and s["ready"] == 0 and not os.path.isdir(dpath)
              and "320x180@h264_intra" not in registry_keys(lpath)
              and api.eval("Backend.proxyVariants().length") == 0, {"stats": s})
        added = api.eval("Backend.addProxyVariant('320x180', 'h264_intra')")
        api.eval(f"{CM}.generateMissingProxies('320x180', 'h264_intra', 'cpu')")
        wait_until(lambda: stats(api, k)["generating"] == 1 and stats(api, k)["progress"] >= 2, 90, "encode running again")
        check("the same set can be added and generated again after the delete", added is True, stats(api, k))
        api.exec(f"{CM}.cancelAllProxyGeneration(); return true;")
        time.sleep(2)

    if R.fails:
        print("RESULT: FAIL " + "; ".join(R.fails))
        sys.exit(1)
    print("RESULT: PASS")


if __name__ == "__main__":
    try:
        main()
    except SystemExit:
        raise
    except Exception as e:  # noqa: BLE001
        import traceback
        traceback.print_exc()
        print(f"RESULT: FAIL {e}")
        sys.exit(1)
