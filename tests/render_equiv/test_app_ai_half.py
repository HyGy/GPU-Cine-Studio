#!/usr/bin/env python3
"""Settings > AI > Models: the faster version of a model (16-bit numbers), made
by the program from the downloaded files. A file server of our own, the real ONNX
Runtime (external_libs/onnxruntime; without it the test is skipped).
Run through tests/render_equiv/run_app.sh (RE_TEST_SCRIPT).
"""
import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ai_fixture as F  # noqa: E402
import test_app_clip_monitor as C  # noqa: E402
from clip_common import R, snap  # noqa: E402
from gcs_api import GcsApi, settle  # noqa: E402

check, wait_until = R.check, R.wait_until
LIBS = os.path.join(F.ROOT, "external_libs", "onnxruntime")
NETS = ["vision_encoder.onnx"]


def main():
    need = [f["name"] for r in json.load(open(os.path.join(F.ROOT, "src/core/ml/models.json")))["runtimes"] for f in r["files"]]
    if any(not os.path.exists(os.path.join(LIBS, n)) for n in need):
        print("SKIP: ONNX Runtime is missing in external_libs/onnxruntime, run scripts/fetch-onnxruntime.sh", flush=True)
        return 3
    api = GcsApi(timeout=60)
    api.wait_for("!!editingWorkspaceLoader.item", 60)
    srv = F.Files()
    runtimes = F.real_runtimes(srv, LIBS)
    ids = [r["id"] for r in runtimes]
    F.set_list(api, runtimes, [F.sam_model(srv, "big", ids, halves=NETS, videoMemory=6600), F.sam_model(srv, "small", ids, halves=NETS, videoMemory=900)], testVideoMemory=8192)
    api.exec("AiModels.download('big'); AiModels.download('small'); return true;")
    F.wait_state(api, "big", "ready", "failed")
    check("two models downloaded", F.wait_state(api, "small", "ready", "failed") == "ready", {"error": F.item(api, "small", "error")})
    folder = os.path.join(F.DATA, "models", "big", "1.0")
    original, half = os.path.join(folder, NETS[0]), os.path.join(folder, "half", NETS[0])
    state = lambda: F.item(api, "big", "half")  # noqa: E731
    path = lambda: api.eval(f"AiModels.filePath('big', '{NETS[0]}')")  # noqa: E731

    gpu = not api.eval("AiModels.cpuMode")
    if gpu:
        check("the advice: one does not fit beside the editor on 8 GB, the other does", state()["advised"] is True and "8.0 GB" in state()["advice"]
              and F.item(api, "small", "half")["advised"] is False, {"big": state(), "small": F.item(api, "small", "half")})
    api.exec("showAiModels('object-mask'); return true;")
    api.wait_for("settingsWindow.visible", 10); settle()
    shown = lambda n: C.find(api, "settingsWindow.contentItem", n + "_big", "o.visible")  # noqa: E731
    check("the card offers it", shown("aiMakeHalf") is True and shown("aiAdvice") is True and shown("aiVersion") is False, {})
    snap("half_offer.png")
    F.click(api, "aiMakeHalf_big")
    wait_until(lambda: os.path.exists(os.path.join(folder, "half", "installed.json")) and F.item(api, "big", "state") == "ready", 60, "the faster version")
    check("made, half as big, in use", state()["made"] is True and 0.49 < os.path.getsize(half) / os.path.getsize(original) < 0.51 and F.item(api, "big", "error") == "", state())
    check("the program takes it" if gpu else "on the CPU the original is used", path() == (half if gpu else original), {"path": path()})
    settle()
    check("now both can be chosen and deleted", all(shown(n) is True for n in ("aiVersion", "aiDeleteHalf", "aiDeleteOriginal")) and shown("aiMakeHalf") is False, {})
    snap("half_made.png")

    def runs():
        """The Test button: loads and runs it with the real ONNX Runtime."""
        F.click(api, "aiTestButton_big")
        wait_until(lambda: F.item(api, "big", "testState") in ("ok", "failed"), 60, "the test")
        return F.item(api, "big", "testState"), F.item(api, "big", "testText")
    r = runs()
    check("Test: the runtime loads and runs it", r[0] == "ok" and api.eval("AiModels.filePath('big')") == path(), {"answer": r})
    api.exec("AiModels.useHalf('big', false); return true;")
    check("the original chosen", path() == original and state()["uses"] == "original", state())
    api.exec("AiModels.useHalf('big', true); return true;")

    F.click(api, "aiDeleteOriginal_big")
    check("deleting the original asks first", os.path.exists(original), {})
    F.click(api, "aiOriginalAccept"); settle()
    check("the original is gone, the model stays ready", not os.path.exists(original) and F.item(api, "big", "state") == "ready" and path() == half, state())
    check("the other files stay", all(os.path.exists(os.path.join(folder, n)) for n in ("mask_decoder.onnx", "memory.bin")), {"there": os.listdir(folder)})
    r = runs()
    check("and it runs without the original", r[0] == "ok", {"answer": r})
    api.exec("AiModels.check('big'); return true;")
    wait_until(lambda: "as they should be" in F.item(api, "big", "note"), 30, "the check")
    check("Check Files finds nothing wrong", F.item(api, "big", "state") == "ready", {})
    srv.asked.clear()
    F.click(api, "aiGetOriginal_big")
    wait_until(lambda: os.path.exists(original) and F.item(api, "big", "state") == "ready", 60, "the original")
    check("the original again: only that file", [a[0] for a in srv.asked] == NETS and state()["original"] is True, {"asked": [a[0] for a in srv.asked]})
    settle()

    with open(half, "r+b") as f:
        f.seek(5000); f.write(b"broken")
    api.exec("AiModels.check('big'); return true;")
    wait_until(lambda: "Damaged" in F.item(api, "big", "error"), 30, "the check")
    check("a damaged faster version is thrown away, the original goes on", F.item(api, "big", "state") == "ready" and path() == original and not os.path.exists(half), state())
    api.exec("AiModels.makeHalf('big'); return true;")
    F.wait_state(api, "big", "ready"); settle()
    F.click(api, "aiDeleteHalf_big"); settle()
    check("the faster version deleted alone", not os.path.exists(os.path.dirname(half)) and path() == original and shown("aiMakeHalf") is True, state())
    api.exec("AiModels.remove('big'); AiModels.remove('small'); return true;"); settle()
    check("the models deleted: nothing stays", not os.path.exists(os.path.join(F.DATA, "models", "big")), {})
    print("PASS" if not R.fails else "FAIL: " + ", ".join(R.fails), flush=True)
    return 0 if not R.fails else 1


if __name__ == "__main__":
    sys.exit(main())
