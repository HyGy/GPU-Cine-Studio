#!/usr/bin/env python3
"""Project Settings > Cache tab: per-kind cache browser (silent synthetic media).

  1  project with 2 clips, two proxy sets, waveforms and (dummy) thumbnails; the tab lists the
     kinds with sizes that match the folders on disk, proxies has 2 sub rows
  2  Empty one proxy set through the confirm popup: its folder is gone, the other stays, the
     totals update, the set stays in the project's list
  3  Empty Waveforms: files removed and generated again (status back to ready), tab reads
     the new state
  4  Empty Thumbnails: files gone, 0 B
  5  emptyCache("../x") and friends return false and delete nothing
  6  screenshot of the tab

Run through tests/ui/run_ui_test.sh (via the render_equiv wrapper).
"""
import json
import os
import shutil
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.append(os.path.join(HERE, "..", "ui"))
sys.path.insert(0, HERE)
from gcs_api import GcsApi, settle  # noqa: E402
import test_app_render as R  # noqa: E402
import test_app_proxy_variants as PV  # noqa: E402
sys.path.append(os.path.join(HERE, "..", "gpu_equiv"))
import maskfile as M  # noqa: E402

WORK, MEDIA = R.WORK, R.MEDIA
check, P = R.check, R.P
wait_until = R.wait_until
CM = "Backend.cacheManager"
NAMES = ("pic_a.mp4", "bars.mp4")
K1 = ("640x360", "h264_intra")
K2 = ("640x360", "h264_longgop")
D = "newProjectWindow"
FIND = ("function F(o,n){if(!o)return null;if(o.objectName===n)return o;var c=o.data||[];"
        "for(var i=0;i<c.length;i++){var r=F(c[i],n);if(r)return r}"
        "if(o.contentItem){var r2=F(o.contentItem,n);if(r2)return r2}return null}")


def du(path):
    tot = n = 0
    for dp, _dn, fns in os.walk(path):
        for f in fns:
            tot += os.path.getsize(os.path.join(dp, f))
            n += 1
    return tot, n


def usage(api):
    return {e["kind"]: e for e in api.eval(f"{CM}.cacheUsage")}


def wait_usage(api, pred, what):
    def ok():
        api.exec(f"{CM}.refreshCacheUsage(); return true;")
        time.sleep(0.6)
        return pred(usage(api))
    wait_until(ok, 30, what)


def click(api, name):
    return api.eval("(function(){" + FIND + f" var o=F({D}.contentItem,'{name}'); if(!o) return 'missing';"
                    " if(!o.enabled) return 'disabled'; o.clicked(); return 'ok'})()")


def confirm(api):
    settle()
    r = api.eval("(function(){" + FIND + f" var o=F({D}.contentItem,'cacheConfirmOk'); if(!o) return 'missing';"
                 " o.clicked(); return 'ok'})()")
    settle()
    return r


def main():
    api = GcsApi(timeout=90)
    d = os.path.join(WORK, "ctproj")
    path = PV.make_project(d, NAMES, MEDIA, "ct.gpucs")
    cache = os.path.join(d, ".cache")
    wait_until(lambda: api.eval("!!editingWorkspaceLoader.item") is True, 60, "workspace")
    api.exec("root.autosaveEnabled = false; return true;")
    PV.load(api, path, len(NAMES))
    api.exec(f"{CM}.setProxyQueuePaused(false); return true;")
    n = len(NAMES)
    for k in (K1, K2):
        api.eval(f"Backend.addProxyVariant('{k[0]}', '{k[1]}')")
        api.eval(f"{CM}.generateMissingProxies('{k[0]}', '{k[1]}', 'cpu')")
    wait_until(lambda: PV.all_ready(api, K1, n) and PV.all_ready(api, K2, n), 180, "proxies ready")
    api.exec(f"{CM}.registerItem('item_pic_a.mp4', {json.dumps(os.path.join(MEDIA, 'pic_a.mp4'))}); return true;")
    wf = os.path.join(cache, "waveforms")
    wait_until(lambda: os.path.isdir(wf) and any(f.endswith(".wfm") for f in os.listdir(wf)), 40, "waveform generated")
    th = os.path.join(cache, "thumbs")
    os.makedirs(th, exist_ok=True)
    for i in range(3):
        with open(os.path.join(th, f"dummy{i}.jpg"), "wb") as f:
            f.write(os.urandom(2000 + i * 100))

    # thumbnails: thumbs/w<width>/<n>/, 1000 files per numbered folder; files of the old flat layout go
    tt = os.path.join(d, "thumbtest")   # a folder of its own: the app has not read it yet
    shutil.rmtree(tt, ignore_errors=True)
    os.makedirs(tt)
    flat = os.path.join(tt, "0" * 40 + ".jpg")
    open(flat, "wb").write(b"x")
    full = os.path.join(tt, "w96", "0")
    os.makedirs(full, exist_ok=True)
    for i in range(1000):
        open(os.path.join(full, f"{i:040x}.jpg"), "wb").write(b"x")
    api.exec(f"ClipThumbs.cacheDir = {json.dumps(tt)}; return true;")
    src = json.dumps(os.path.join(MEDIA, "pic_a.mp4"))
    for w in (96, 80):
        api.exec("var im = Qt.createQmlObject('import QtQuick; Image { asynchronous: true; cache: false }', root.contentItem);"
                 f" im.source = ClipThumbs.url({src}, 1000, {w}); return true;")
    b1, b0 = os.path.join(tt, "w96", "1"), os.path.join(tt, "w80", "0")
    wait_until(lambda: os.path.isdir(b1) and os.path.isdir(b0) and os.listdir(b1) and os.listdir(b0), 30, "thumbnails written")
    settle()
    check("thumbnails go into thumbs/w<width>/<n>: 1000 per folder, the next one opens folder 1; old flat files removed",
          len(os.listdir(full)) == 1000 and len(os.listdir(b1)) == 1 and len(os.listdir(b0)) == 1 and not os.path.exists(flat),
          {"w96/0": len(os.listdir(full)), "w96/1": os.listdir(b1), "w80/0": os.listdir(b0)})
    api.exec(f"ClipThumbs.cacheDir = {json.dumps(th)}; return true;")

    # 1. the tab
    PV.open_tab(api)
    api.exec(f"{D}.setTab(3); return true;")
    settle()   # let the real filmstrip thumbnails settle
    wait_usage(api, lambda u: u.get("thumbs", {}).get("files", 0) >= 3, "usage scanned")
    u = usage(api)
    pb, pf = du(os.path.join(cache, "proxies"))
    wb, wfn = du(wf)
    tb, tf = du(th)
    check("kinds listed, sizes and file counts match the folders",
          u["proxies"]["bytes"] == pb and u["proxies"]["files"] == pf and u["waveforms"]["bytes"] == wb
          and u["waveforms"]["files"] == wfn and u["thumbs"]["bytes"] == tb and u["thumbs"]["files"] == tf and pb > 0 and wb > 0,
          {"ui": {k: (v["bytes"], v["files"]) for k, v in u.items()}, "disk": (pb, pf, wb, wfn, tb, tf)})
    keys = sorted(c["key"] for c in u["proxies"]["children"])
    check("proxies has 2 sub rows, with their stats",
          keys == sorted(["640x360|h264_intra", "640x360|h264_longgop"])
          and all(c["detail"] == "2 of 2 clips" for c in u["proxies"]["children"]), {"children": u["proxies"]["children"]})
    for nm in ("cacheTotal", "cacheKind_proxies", "cacheKind_waveforms", "cacheKind_thumbs",
               "cacheSub_proxies_640x360|h264_intra", "cacheKindEmpty_proxies", "cacheSubEmpty_proxies_640x360|h264_longgop"):
        found = api.eval("(function(){" + FIND + f" return !!F({D}.contentItem,'{nm}')}})()")
        check(f"object {nm} exists", found is True, {})
    inside = api.eval("(function(){" + FIND + f" var c=F({D}.contentItem,'cacheCard'); return ['proxies','waveforms','thumbs'].map("
                      "function(k){return !!F(c,'cacheKind_'+k)})})()")
    check("the kinds are inside the project cache card", inside == [True] * 3, {"inside": inside})

    def snap(name):
        subprocess.run(["import", "-window", "root", os.path.join(R.WORK, name)],
                       env=dict(os.environ, DISPLAY=os.environ.get("GCS_TEST_DISPLAY", ":98")), check=False)
    settle()
    snap("cache_tab.png")
    click(api, "cacheKindEmpty_proxies")
    settle()
    snap("cache_tab_confirm.png")
    click(api, "cacheConfirmCancel")
    settle()

    # 2. empty one set
    dir1 = os.path.join(cache, "proxies", "640x360-h264_intra")
    dir2 = os.path.join(cache, "proxies", "640x360-h264_longgop")
    r1 = click(api, "cacheSubEmpty_proxies_640x360|h264_intra")
    settle()
    popup_open = api.eval("(function(){" + FIND + f" var o=F({D}.contentItem,'cacheConfirm'); return !!o && o.opened}})()")
    still = os.path.isdir(dir1)
    r2 = confirm(api)
    wait_until(lambda: not os.path.isdir(dir1), 30, "set 1 folder gone")
    wait_usage(api, lambda u: len(u["proxies"]["children"]) == 1, "sub row gone")
    u = usage(api)
    check("Empty a proxy set through the popup: asks first, folder gone, the other stays, totals update, set stays listed",
          r1 == "ok" and popup_open is True and still and r2 == "ok" and os.path.isdir(dir2)
          and u["proxies"]["bytes"] == du(os.path.join(cache, "proxies"))[0]
          and api.eval("Backend.proxyVariants().length") == 2, {"r": (r1, r2), "popup": popup_open, "u": u["proxies"]["bytes"]})

    # 3. waveforms
    before = sorted(os.listdir(wf))
    mt0 = os.stat(os.path.join(wf, before[0])).st_mtime_ns
    r = click(api, "cacheKindEmpty_waveforms")
    confirm(api)
    settle()
    wait_until(lambda: sorted(os.listdir(wf)) == before and api.eval(f"{CM}.getWaveformStatus('item_pic_a.mp4')") == "ready",
               60, "waveform regenerated")
    mt1 = os.stat(os.path.join(wf, before[0])).st_mtime_ns
    check("Empty waveforms: deleted and generated again (status ready, a new file back)",
          r == "ok" and before and mt1 > mt0, {"before": before, "mt": (mt0, mt1)})

    # 4. thumbnails
    r = click(api, "cacheKindEmpty_thumbs")
    confirm(api)
    wait_usage(api, lambda u: u["thumbs"]["bytes"] == 0 and u["thumbs"]["files"] == 0, "thumbs 0")
    check("Empty thumbnails: files gone, tab shows 0 B, Empty now disabled",
          r == "ok" and not os.listdir(th) and click(api, "cacheKindEmpty_thumbs") == "disabled", {"left": os.listdir(th)})

    # everything beside the cache too, with its place
    for sub, n in (("stills/000", 700), ("luts/000", 900)):
        os.makedirs(os.path.join(d, sub), exist_ok=True)
        open(os.path.join(d, sub, "a.bin"), "wb").write(b"x" * n)
    click(api, "cacheRefresh")
    settle()
    us = {e["kind"]: e for e in api.eval("(function(){" + FIND + f" return F({D}.contentItem,'cacheTab').usage}})()")}
    check("stills, LUTs and project files are listed, every entry says where it is", us["stills"]["bytes"] == 700 and us["luts"]["bytes"] == 900
          and "ct.gpucs" in [c["key"] for c in us["project"]["children"]] and all(os.path.exists(e["path"]) for e in us.values() if e["files"] > 0)
          and not any(us[k]["deletable"] for k in ("stills", "luts", "project")), {"paths": {k: e.get("path") for k, e in us.items()}})

    # 4b. the transcripts: beside the cache, in the same list
    clip = json.dumps(os.path.join(MEDIA, "pic_a.mp4"))
    other = json.dumps(os.path.join(MEDIA, "bars.mp4"))
    for c in (clip, other):
        api.exec(f"root.transcripts.put({c}, {{lang:'en', model:'whisper-small', done:true, lines:[{{s:0,e:1,text:'hello',edited:true}}]}}); return true;")
    api.exec("root.transcripts.revision++; return true;")
    click(api, "cacheRefresh")
    settle()
    tr = os.path.join(d, "transcripts")
    e = api.eval("(function(){" + FIND + f" return F({D}.contentItem,'cacheTab').usage.filter(function(u){{return u.kind==='transcripts'}})[0]}})()")
    check("transcripts are listed, one row for each file", (e["bytes"], e["files"]) == du(tr) and [c["label"] for c in e["children"]] == ["bars.mp4", "pic_a.mp4"], {"entry": e})
    api.exec("(function(){" + FIND + f" F({D}.contentItem,'cacheTab').expanded = {{transcripts: true}}}})(); return true;")
    settle()
    snap("cache_tab_transcripts.png")
    click(api, "cacheSubEmpty_transcripts_" + json.loads(clip))
    settle()
    asks = api.eval("(function(){" + FIND + f" var o=F({D}.contentItem,'cacheTab'); return o.consequence('transcripts','',false)}})()")
    confirm(api)
    check("one file's text emptied, the other stays; the question says that corrections are lost", "corrected by hand" in asks
          and api.eval(f"root.transcripts.of({clip})") is None and api.eval(f"!!root.transcripts.of({other})") is True and du(tr)[1] == 1, {"disk": du(tr)})
    click(api, "cacheKindEmpty_transcripts")
    confirm(api)
    check("all of them", du(tr)[1] == 0 and api.eval(f"root.transcripts.of({other})") is None, {"disk": du(tr)})

    # 4c. the object masks: one row for each media file, and what nothing uses any more
    os.makedirs(os.path.join(d, "masks", "000"), exist_ok=True)
    for n in ("one", "two"):
        M.write(os.path.join(d, "masks", "000", n + ".gcsmask"), (640, 360), [(0, (0, 0, 640, 360), 1, 1, b"\xff", True)], name="pic_a.mp4")
    cid = api.eval(f"{P}.clipsArray().filter(function(c) {{ return c.hasVideo }})[0].clipId")
    om = {"points": [], "layers": [{"file": "masks/000/one.gcsmask"}], "grow": 0, "soft": 0, "invert": False, "media": "pic_a.mp4"}
    g = {"type": "grade", "id": "g", "enabled": True, "nodes": [{"id": "n1", "type": "corrector", "enabled": True, "params": {"gain-master": 1.2, "objectMask": om}}]}
    api.exec(f"{P}.setClipGrade({json.dumps(cid)}, {json.dumps(g)}, 'mask'); return true;")
    click(api, "cacheRefresh")
    settle()
    e = api.eval("(function(){" + FIND + f" return F({D}.contentItem,'cacheTab').usage.filter(function(u){{return u.kind==='masks'}})[0]}})()")
    mk = os.path.join(d, "masks")
    check("object masks are listed with their place", (e["bytes"], e["files"], e["path"]) == (*du(mk), mk) and [(c["label"], c["files"]) for c in e["children"]] == [("pic_a.mp4", 1), ("Not used any more", 1)], {"entry": e})
    api.exec("(function(){" + FIND + f" F({D}.contentItem,'cacheTab').expanded = {{masks: true}}}})(); return true;")
    settle()
    snap("cache_tab_masks.png")
    click(api, "cacheSubEmpty_masks_unused")
    confirm(api)
    check("only what nothing uses goes", os.listdir(os.path.join(mk, "000")) == ["one.gcsmask"], {"disk": du(mk)})

    # 5. escapes
    os.makedirs(os.path.join(d, "x"), exist_ok=True)
    open(os.path.join(d, "x", "keep.txt"), "w").write("k")
    os.symlink(os.path.join(d, "x"), os.path.join(cache, "linkdir"))
    res = [api.eval(f"{CM}.emptyCache({json.dumps(a)}, {json.dumps(b)})") for a, b in
           (("../x", ""), ("..", ""), ("", ""), ("proxies", "../../x"), ("proxies", "../x|y"), ("waveforms", ".."),
            ("cache_registry.json", ""), ("linkdir", ""), ("a/b", ""))]
    check("path escapes / symlinks / registry refused, nothing deleted",
          res == [False] * 9 and os.path.exists(os.path.join(d, "x", "keep.txt"))
          and os.path.exists(os.path.join(cache, "cache_registry.json")), {"res": res})

    api.exec(f"{D}.close(); return true;")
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
