#!/usr/bin/env python3
"""Settings > AI > Models: download, cancel, resume, errors, check, delete. All
files come from a server of the test's own on this machine.

Run through tests/render_equiv/run_app.sh (RE_TEST_SCRIPT).
"""
import io
import json
import os
import sys
import tarfile
import zipfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ai_fixture as F  # noqa: E402
import test_app_render as R  # noqa: E402
import test_app_clip_monitor as C  # noqa: E402
from gcs_api import GcsApi, settle  # noqa: E402

wait_until = R.wait_until

check, item, wait_state, click, text = R.check, F.item, F.wait_state, F.click, F.text


def tgz(*extra):
    out = io.BytesIO()
    with tarfile.open(fileobj=out, mode="w:gz") as t:
        for name, data in (("rt-1.0/lib/librt.so.1.0", b"\x7fELF" + b"r" * 5000), ("rt-1.0/README.md", b"no"), ("rt-1.0/LICENSE", b"free"), *extra):
            i = tarfile.TarInfo(name)
            i.size = len(data)
            t.addfile(i, io.BytesIO(data))
        i = tarfile.TarInfo("rt-1.0/lib/librt.so")
        i.type, i.linkname = tarfile.SYMTYPE, "librt.so.1.0"
        t.addfile(i)
    return out.getvalue()


def whl():
    out = io.BytesIO()
    with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED) as z:
        z.writestr("gpu/libgpu.so", b"g" * 7000)
        z.writestr("gpu/__init__.py", b"no")
    return out.getvalue()


def listing(folder):
    return sorted(os.path.relpath(os.path.join(d, f), folder) for d, _, fs in os.walk(folder) for f in fs)


def main():
    api = GcsApi(timeout=60)
    api.wait_for("!!editingWorkspaceLoader.item", 60)
    srv = F.Files()
    models, runtimes = os.path.join(F.DATA, "models"), os.path.join(F.DATA, "runtimes")

    # -- the built-in list ----------------------------------------------------
    api.exec("settingsWindow.showAiModelsPage('auto-balance'); return true;")
    api.wait_for("settingsWindow.visible", 10)
    settle()
    check("built-in list: the models, not downloaded", api.eval("AiModels.models.filter(function(m){return m.info.family===''}).map(function(m){return m.modelId + ' ' + m.state})")
          == ["autolut-v4-small absent", "autolut-v4-base absent", "deeplpf absent",
              "whisper-large-v3 absent", "whisper-large-v3-turbo absent", "whisper-small absent",
              "sam21-tiny absent", "sam3 absent", "vitmatte-small absent", "clean-voice absent", "upernet-convnext-tiny absent", "eomt-ade-large absent",
              "depth-anything-v2-small absent", "depth-anything-v2-base absent", "depth-anything-v2-large absent", "sea-raft-s absent", "sea-raft-m absent"], {})
    check("says what uses them", "A button of the Primaries" in text(api, "aiModelsUse"), {})
    C.snap("ai_models_builtin.png")

    # -- the window: order of the pages, AI with two tabs, the language
    tabs = ["General", "Editing", "Playback", "Transcript", "Proxy", "Codecs", "Cache", "Autosave", "Keyboard", "Ai", "Updates", "Debug"]
    y = [C.rect(api, "settingsWindow.contentItem", f"settings{t}Tab")[1] for t in tabs]
    check("Settings: the pages in their order", y == sorted(set(y)), {"y": y})
    look = lambda name: bool((C.rect(api, "settingsWindow.contentItem", name) or [0] * 5)[4])  # noqa: E731
    click(api, "infoTab_0")
    a = (look("aiSettingsPage"), look("aiModelsPage"))
    click(api, "infoTab_1")
    check("AI: one entry, two tabs", a == (True, False) and (look("aiSettingsPage"), look("aiModelsPage")) == (False, True), {"first": a})
    click(api, "settingsGeneralTab")
    check("General: the language, English only for now", look("settingsLanguage") and not look("settingsAiTabs")
          and C.find(api, "settingsWindow.contentItem", "settingsLanguage", "[o.count, o.currentText]") == [1, "English"], {})
    C.snap("settings_general.png")
    click(api, "settingsAiTab")
    click(api, "infoTab_1")

    # -- one model for each language
    buzz = api.eval("AiModels.models.filter(function(m){return m.info.family==='buzzasr'}).map(function(m){return m.info.language})")
    check("BuzzASR: 102 languages in the list, no card before one is asked for", len(buzz) == 102 == len(set(buzz)) and "hu" in buzz
          and api.eval("AiModels.item('buzzasr-hu').info.engine") == "whisper", {"n": len(buzz)})
    api.exec("settingsWindow.showAiModelsPage('speech'); return true;")
    settle(timeout=0.5)
    C.find(api, "settingsWindow.contentItem", "aiModelsScroll", "(o.contentItem.contentY = o.contentItem.contentHeight - o.contentItem.height)")
    settle()
    C.find(api, "settingsWindow.contentItem", "aiMoreLanguage", f"(o.currentIndex = {buzz.index('hu')})")
    settle()
    C.snap("ai_models_buzzasr_download.png")
    click(api, "aiMoreDownload")
    check("the language box: Download asks at once", C.find(api, "settingsWindow.contentItem", "aiMoreDownload", "o.text") == "Download..." and look("aiDownloadAccept"), {})
    click(api, "aiDownloadAccept")
    settle(timeout=0.5)
    check("... and its card appears (a test run downloads nothing)", look("aiModel_buzzasr-hu") and "test run" in item(api, "buzzasr-hu", "error"), {"error": item(api, "buzzasr-hu", "error")})
    api.exec("settingsWindow.showAiModelsPage('buzzasr-hu'); return true;")
    wait_until(lambda: look("aiModel_buzzasr-hu"), 10, "the card of the Hungarian one")
    settle(timeout=0.5)
    C.snap("ai_models_buzzasr.png")
    card, view = (C.rect(api, "settingsWindow.contentItem", n) for n in ("aiModel_buzzasr-hu", "aiModelsScroll"))
    check("the cards fit into the page", card[0] + card[2] <= view[0] + view[2], {"card": card, "page": view})

    tiny = api.eval("root.transcripts.languagesOf('tinyasr').map(function(l){return l.code})")
    C.find(api, "settingsWindow.contentItem", "aiTinyLanguage", f"(o.currentIndex = {tiny.index('hu')})")
    settle()
    check("TinyASR: a language leads to its pack", "Hungarian, Finnish, Estonian" in C.find(api, "settingsWindow.contentItem", "aiTinyPack", "o.text"), {})
    api.exec("settingsWindow.showAiModelsPage('tinyasr-hu-fi-et'); return true;")
    settle(timeout=0.5)
    check("a pack that is not here: no card of its own, the box shows its language", not look("aiModel_tinyasr-hu-fi-et") and look("aiTinyLanguages")
          and C.find(api, "settingsWindow.contentItem", "aiTinyLanguage", "o.currentText") == "Hungarian", {})
    C.snap("ai_models_tinyasr.png")

    # -- where they run
    dev = lambda: api.eval("AiModels.models.filter(function(m){return m.info.family===''||m.info.language==='hu'}).map(function(m){return [m.modelId, m.device]})")  # noqa: E731
    on_cpu = lambda: sorted(i for i, d in dev() if d == "cpu")  # noqa: E731
    ids = [d["id"] for d in api.eval("AiModels.devices")]
    check("devices: as in the top bar, the GPUs, the CPU", ids[0] == "gpu" and ids[-1] == "cpu" and on_cpu() == ["clean-voice"], {"devices": api.eval("AiModels.devices")})
    api.exec("AiModels.setDevice('deeplpf', 'cpu'); AiModels.setDevice('buzzasr-hu', 'cpu'); return true;")
    check("one model on the CPU, the languages of a family together", on_cpu() == ["buzzasr-hu", "clean-voice", "deeplpf"]
          and api.eval("AiModels.item('buzzasr-de').device") == "cpu", {"now": dev()})
    cards = lambda: [look("aiModel_" + m) for m in ("deeplpf", "whisper-small")]  # noqa: E731
    in_speech = cards(), look("aiMoreLanguages")
    click(api, "aiGroup_2")
    check("groups: Transcript and Colour, each with its own models", in_speech == ([False, True], True) and cards() == [True, False] and not look("aiMoreLanguages")
          and C.find(api, "settingsWindow.contentItem", "aiGroups", "o.titles") == ["Transcript", "Sound", "Colour", "Object Mask", "Stabilisation"], {"speech": in_speech, "colour": cards()})
    C.find(api, "settingsWindow.contentItem", "aiModelsScroll", "(o.contentItem.contentY = 0)")
    click(api, "aiDeviceForAll")
    C.xd("key", "End"); C.xd("key", "Return")
    settle()
    click(api, "aiDeviceApply")
    check("Apply to All Models: the chosen one for every model", len(dev()) == 18 and {d for _, d in dev()} == {"cpu"}, {"now": dev()})
    api.exec("AiModels.setDevice('whisper-small', 'gone-7'); return true;")
    top = api.eval("Backend.cpuMode")
    check("a GPU that is no longer there: the one of the top bar", api.eval("AiModels.cpuMode") == top and "gone-7" in [d for _, d in dev()], {})
    api.exec("AiModels.setDeviceForAll('gpu'); return true;")
    settle()
    api.exec("AiModels.download('autolut-v4-small'); return true;")
    check("a test run downloads nothing from the internet", item(api, "autolut-v4-small", "state") == "failed"
          and "test run" in item(api, "autolut-v4-small", "error"), {"error": item(api, "autolut-v4-small", "error")})
    check("nothing was written", listing(models) == [], {"files": listing(models)})

    # -- a list of our own ----------------------------------------------------
    one, two = os.urandom(3_000_000), os.urandom(400_000)
    rt = F.entry(srv, "rt", take=["*/lib/librt.so*", "*/LICENSE"], library="librt.so.1.0", unpackedSize=6000, files=[srv.file("rt.tgz", tgz())], devices=["cpu"])
    gpu = F.entry(srv, "gpu", take=["gpu/libgpu.so"], library="libgpu.so", unpackedSize=7000, files=[srv.file("gpu.whl", whl())], devices=["gpu"])
    a, b = (F.model(srv, n, d, ["rt", "gpu"]) for n, d in (("one", one), ("two", two)))
    F.set_list(api, [rt, gpu], [a, b])
    settle()

    # download with the real buttons, held in the middle
    half = 1_500_000
    srv.how["one.onnx"] = {"hold": half}
    click(api, "aiDownload_one")
    api.wait_for("settingsWindow.visible", 5)
    settle()
    parts = item(api, "one", "toDownload")
    check("the question names every part, its size, host and licence", [p["name"] for p in parts] == ["One model 1.0", "Rt model 1.0", "Gpu model 1.0"]
          and all(p["host"] == "127.0.0.1" and p["size"] and p["licence"] == "Free" for p in parts), {"parts": parts})
    C.snap("ai_models_question.png")
    check("nothing is asked before the answer", srv.asked == [], {"asked": srv.asked})
    click(api, "aiDownloadAcceptCancel")
    check("Cancel: nothing happens", srv.asked == [] and item(api, "one", "state") == "absent", {})
    click(api, "aiDownload_one")
    C.xd("key", "Escape")
    settle()
    check("Esc closes the question, not the window", api.eval("settingsWindow.visible")
          and C.rect(api, "settingsWindow.contentItem", "aiDownloadAccept")[4] is False, {})
    click(api, "aiDownload_one")
    click(api, "aiDownloadAccept")
    api.wait_for("AiModels.item('one').progress > 0.3", 30)
    settle(timeout=0.5)
    C.snap("ai_models_downloading.png")
    check("progress and state", item(api, "one", "state") == "downloading" and 0.3 < item(api, "one", "progress") < 0.6,
          {"progress": item(api, "one", "progress"), "text": item(api, "one", "progressText")})
    sent = srv.asked[0][1]
    check("nothing personal is sent", sent.get("user-agent") == "gpu-cine-studio" and sent.get("accept-language") == "en"
          and set(sent) <= {"host", "user-agent", "accept-encoding", "accept-language", "connection"}, {"headers": sent})
    api.exec("AiModels.download('two'); return true;")
    check("a second download waits", item(api, "two", "waiting") is True and len(srv.asked) == 1, {})
    api.exec("AiModels.cancel('two'); return true;")
    check("... and can be cancelled", item(api, "two", "state") == "absent", {})

    # a second window of the program
    other = F.Window("second")
    F.set_list(other.api, [rt, gpu], [a, b])
    other.api.exec("AiModels.download('one'); return true;")
    check("the other window says that it is being downloaded", "another window" in item(other.api, "one", "error"),
          {"error": item(other.api, "one", "error")})
    other.api.exec("AiModels.remove('one'); return true;")
    check("... and cannot delete it", "another window" in item(other.api, "one", "error"), {})

    part = os.path.join(models, "one/1.0/one.onnx.part")
    click(api, "aiCancel_one")
    check("Cancel keeps what is there", item(api, "one", "state") == "absent" and item(api, "one", "partial") is True
          and os.path.getsize(part) == half, {"size": os.path.getsize(part)})
    srv.release.set()
    srv.how.clear()
    srv.asked.clear()
    other.api.exec("AiModels.refresh(); AiModels.download('one'); return true;")
    done = wait_state(other.api, "one", "ready", "failed")
    check("the other window goes on from there", done == "ready" and srv.asked[0][1].get("range") == f"bytes={half}-",
          {"error": item(other.api, "one", "error"), "asked": [(p, h.get("range")) for p, h in srv.asked]})
    api.exec("AiModels.refresh(); return true;")
    check("the first window sees it", item(api, "one", "state") == "ready", {"state": item(api, "one", "state")})
    with open(os.path.join(models, "one/1.0/one.onnx"), "rb") as f:
        check("the file is right", f.read() == one, {})
    check("only what is needed was unpacked", listing(runtimes) == ["gpu/1.0/installed.json", "gpu/1.0/libgpu.so",
          "rt/1.0/LICENSE", "rt/1.0/installed.json", "rt/1.0/librt.so", "rt/1.0/librt.so.1.0"], {"files": listing(runtimes)})
    check("path for the program", api.eval("AiModels.filePath('one')") == os.path.join(models, "one/1.0/one.onnx")
          and api.eval("AiModels.filePath('two')") == "", {})
    settle()
    C.snap("ai_models_ready.png")

    # -- the second model: the runtimes are there, errors on the way ----------
    def download(id, *states):
        srv.asked.clear()
        api.exec(f"AiModels.download({json.dumps(id)}); return true;")
        return wait_state(api, id, *(states or ("ready", "failed")))

    srv.how["two.onnx"] = {"status": 500}
    check("server error", download("two") == "failed" and "error 500" in item(api, "two", "error"), {"error": item(api, "two", "error")})
    srv.how["two.onnx"] = {"cut": 100_000}
    check("connection lost: what came is kept", download("two") == "failed" and "lost" in item(api, "two", "error")
          and os.path.getsize(os.path.join(models, "two/1.0/two.onnx.part")) == 100_000, {"error": item(api, "two", "error")})
    srv.how["two.onnx"] = {"ranges": False}
    check("a server without ranges: from the start", download("two") == "ready" and [p for p, _ in srv.asked] == ["two.onnx"],
          {"asked": srv.asked, "error": item(api, "two", "error")})
    srv.how.clear()

    # -- check and repair -----------------------------------------------------
    def check_files(id):
        api.exec(f"AiModels.check({json.dumps(id)}); return true;")
        return wait_state(api, id, "ready", "damaged")
    check("check: all fine", check_files("two") == "ready" and "as they should be" in item(api, "two", "note"), {})
    with open(os.path.join(models, "two/1.0/two.onnx"), "r+b") as f:
        f.seek(1000)
        f.write(b"changed")
    api.exec("AiModels.refresh(); return true;")
    check("a changed file is found by the check", item(api, "two", "state") == "ready" and check_files("two") == "damaged"
          and "two.onnx" in item(api, "two", "error"), {"error": item(api, "two", "error")})
    other.api.exec("AiModels.refresh(); return true;")
    check("... also known in the other window", item(other.api, "two", "state") == "damaged", {})
    settle()
    C.snap("ai_models_damaged.png")
    check("download again repairs it", download("two") == "ready" and check_files("two") == "ready", {})

    # -- state after a restart ------------------------------------------------
    other.close()
    other = F.Window("third")
    F.set_list(other.api, [rt, gpu], [a, b])
    check("after a restart: still there", [item(other.api, i, "state") for i in ("one", "two")] == ["ready", "ready"], {})
    other.close()

    # -- delete ---------------------------------------------------------------
    click(api, "aiDelete_one")
    C.snap("ai_models_delete.png")
    click(api, "aiDeleteAcceptCancel")
    check("Delete asks first", item(api, "one", "state") == "ready", {})
    click(api, "aiDelete_one")
    click(api, "aiDeleteAccept")
    check("deleted, the runtimes stay for the other model", item(api, "one", "state") == "absent" and not os.path.exists(os.path.join(models, "one"))
          and os.path.exists(os.path.join(runtimes, "rt/1.0/librt.so.1.0")) and "Kept" in item(api, "one", "note"), {"note": item(api, "one", "note")})
    used = api.eval("AiModels.usedBytes")
    check("used space", used == sum(os.path.getsize(os.path.join(F.DATA, d, f)) for d in ("models", "runtimes")
          for f in listing(os.path.join(F.DATA, d)) if not os.path.islink(os.path.join(F.DATA, d, f))), {"used": used})
    api.exec("AiModels.remove('two'); return true;")
    check("the last model takes the runtimes with it", listing(runtimes) == [] and listing(models) == []
          and "Also deleted" in item(api, "two", "note") and api.eval("AiModels.usedBytes") == 0, {"note": item(api, "two", "note")})

    # one of a language family: a card only while it is here
    pack = F.model(srv, "pack", b"x" * 1000, [], family="tinyasr", engine="tinyasr", language="hu,fi", languageName="Hungarian, Finnish")
    pack.update(task="speech", devices=["cpu"])
    F.set_list(api, [rt, gpu], [a, b, pack])
    api.exec("settingsWindow.showAiModelsPage('pack'); return true;"); settle(timeout=0.5)
    none = look("aiModel_pack"), look("aiTinyLanguages")
    check("a pack is downloaded: it has a card", download("pack") == "ready" and (settle() or look("aiModel_pack")) and none == (False, True), {"before": none, "error": item(api, "pack", "error")})
    api.exec("AiModels.remove('pack'); return true;"); settle()
    check("... and deleted: the card goes, the language box stays", not look("aiModel_pack") and look("aiTinyLanguages"), {"state": item(api, "pack", "state")})
    F.set_list(api, [rt, gpu], [a, b])

    # -- wrong files ----------------------------------------------------------
    srv.files["two.onnx"] = bytes(len(two))
    check("wrong SHA-256: reported and deleted", download("two") == "failed" and "SHA-256" in item(api, "two", "error")
          and listing(models) == [], {"error": item(api, "two", "error"), "files": listing(models)})
    srv.files["two.onnx"] = two + b"more"
    check("bigger than it should be: deleted", download("two") == "failed" and "bigger" in item(api, "two", "error")
          and listing(models) == [], {"error": item(api, "two", "error")})
    srv.files["two.onnx"] = two
    bad = dict(rt, files=[srv.file("bad.tgz", tgz(("../../evil", b"x")))])
    F.set_list(api, [bad, gpu], [b])
    check("an archive with an unsafe entry is refused", download("two") == "failed" and "unsafe" in item(api, "two", "error")
          and api.eval("AiModels.filePath('two')") == "" and not any("evil" in f for f in listing(F.DATA)), {"error": item(api, "two", "error")})
    api.exec("AiModels.remove('two'); return true;")
    huge = dict(b, files=[dict(b["files"][0], size=10**15)])
    F.set_list(api, [rt, gpu], [huge])
    check("no room on the disk", download("two") == "failed" and "disk space" in item(api, "two", "error") and srv.asked == [],
          {"error": item(api, "two", "error")})
    srv.server.shutdown()
    srv.server.server_close()
    F.set_list(api, [rt, gpu], [a])
    check("no network", download("one") == "failed" and "internet connection" in item(api, "one", "error"), {"error": item(api, "one", "error")})

    # -- Settings > Cache: what all projects share ------------------------------
    config = os.path.join(os.environ["XDG_CONFIG_HOME"], "gpu-cine-studio")
    if os.path.realpath(config) == os.path.realpath(os.path.expanduser("~/.config/gpu-cine-studio")):
        raise RuntimeError("the test must not use the real settings")
    os.makedirs(os.path.join(models, "left-over", "1"))
    for f, n in ((os.path.join(models, "left-over", "1", "x.onnx"), 5000), (os.path.join(config, "hang-20260101-000000.txt"), 300)):
        with open(f, "wb") as o:
            o.write(b"x" * n)
    click(api, "settingsCacheTab")
    part = lambda k: [u for u in api.eval("SharedStorage.usage") if u["kind"] == k][0]  # noqa: E731
    wait_until(lambda: api.eval("!SharedStorage.busy && SharedStorage.usage.length > 0") is True, 10, "counted")
    settle()
    C.snap("settings_cache.png")
    check("Settings > Cache: models, what runs them, the program's own files, log, reports", [u["kind"] for u in api.eval("SharedStorage.usage")]
          [:10] == ["models", "runtimes", "qml", "plugins", "programlog", "log", "reports", "settings", "locks", "running"]
          and all(u["path"].startswith("/") for u in api.eval("SharedStorage.usage")) and look("sharedCachePage")
          and "left-over" in [c["label"] for c in part("models")["children"]] and part("reports")["files"] >= 1, {"usage": api.eval("SharedStorage.usage")})
    check("wrong names are refused", [api.eval(f"SharedStorage.empty({a!r}, {b!r})") for a, b in (("models", "../runtimes"), ("models", ".."), ("runtimes", ""), ("plugins", ""), ("x", ""))]
          == [False] * 5 and os.path.isdir(os.path.join(models, "left-over")), {})
    click(api, "cacheSubEmpty_models_left-over")
    check("asks first", os.path.isdir(os.path.join(models, "left-over")) and look("cacheConfirmOk"), {})
    click(api, "cacheConfirmOk")
    api.eval("SharedStorage.empty('reports', '')")
    wait_until(lambda: api.eval("SharedStorage.busy") is False, 10, "counted")
    check("a model that is no longer in the list, the reports: gone, the settings stay", not os.path.exists(os.path.join(models, "left-over"))
          and part("reports")["files"] == 0 and any(f.endswith(".conf") for f in os.listdir(config)), {"config": os.listdir(config)})
    api.exec("settingsWindow.close(); return true;")
    print("PASS" if not R.fails else "FAIL: " + ", ".join(R.fails), flush=True)
    return 0 if not R.fails else 1


if __name__ == "__main__":
    sys.exit(main())
