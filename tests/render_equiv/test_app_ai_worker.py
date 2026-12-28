#!/usr/bin/env python3
"""AI models run in a process of their own (`--ai-worker`), with the real ONNX
Runtime and its GPU plugin and a tiny model made here.

The runtimes come from external_libs/onnxruntime (scripts/fetch-onnxruntime.sh
puts them there); without them the test is skipped.
Run through tests/render_equiv/run_app.sh (RE_TEST_SCRIPT).
"""
import json
import os
import signal
import struct
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ai_fixture as F  # noqa: E402
import test_app_render as R  # noqa: E402
import test_app_clip_monitor as C  # noqa: E402
from gcs_api import GcsApi, settle  # noqa: E402

check, wait_until = R.check, R.wait_until
LIBS = os.path.join(F.ROOT, "external_libs", "onnxruntime")
VENDOR = {"nvidia": ("NVIDIA",), "vaapi": ("Intel", "AMD")}
# what must never be in the process in CPU mode
GPU_LIBS = ("providers_webgpu", "libvulkan", "nvidia", "libcuda", "libGL", "libEGL", "dri")

# The results land in the `r` list of a probe item.
PROBE = """
var p = Qt.createQmlObject('import QtQuick; Item { property var r: [] }', root.contentItem)
p.objectName = "aiProbe"
return true;"""
P = "(function(){var c=root.contentItem.children; for (var i=0;i<c.length;i++) if (c[i].objectName==='aiProbe') return c[i]})()"
RUN = """
var p = %s
function f32(n, v) { var a = new Float32Array(n); for (var i = 0; i < n; i++) a[i] = v; return a.buffer }
AiWorker.run(%s, [{name: "x", shape: [1, 4, %d, %d], data: f32(4 * %d, 0.25)}, {name: "s", shape: [1, 2], data: f32(2, %g)}], function(r) {
    var o = {ok: r.ok, error: r.error, gpu: r.gpu, device: r.device, note: r.note, ms: r.ms,
             outputs: r.outputs.map(function(t) { return {name: t.name, type: t.type, shape: t.shape, first: new Float32Array(t.data)[0], bytes: t.data.byteLength} })}
    p.r = p.r.concat([o])
}, %d)
return true;"""


def stat(pid):
    """State letter of the process, "" = gone."""
    try:
        with open(f"/proc/{pid}/stat") as f:
            return f.read().rsplit(")", 1)[1].split()[0]
    except OSError:
        return ""


def gone(pid):
    return stat(pid) in ("", "Z")


def protocol(F, backends):
    """Talks to a worker directly. -> an adapter number that is not the GPU of
    backends[0], None = there is no other GPU."""
    def start():
        return subprocess.Popen([os.environ["GCS_APP_BIN"], "--ai-worker"], stdin=subprocess.PIPE, stdout=subprocess.PIPE)

    def ask(p, **header):
        head = json.dumps(dict(header, id=5)).encode()
        p.stdin.write(struct.pack("<I", len(head)) + head)
        p.stdin.flush()
        return json.loads(p.stdout.read(struct.unpack("<I", p.stdout.read(4))[0]))
    p = start()
    check("worker: ping, unknown command, run without load", ask(p, cmd="ping").get("ok") is True and "unknown" in ask(p, cmd="x")["error"]
          and "not loaded" in ask(p, cmd="run", model="m")["error"], {})
    p.stdin.close()
    check("worker: ends when its input closes", p.wait(10) == 0, {})
    p = start()
    p.stdin.write(b"\xff" * 100)
    p.stdin.flush()
    check("worker: broken input ends it", p.wait(10) == 2, {})
    if len(backends) < 2:
        return None
    base = os.path.join(F.DATA, "runtimes")
    vendors = {"nvidia": [0x10de], "vaapi": [0x8086, 0x1002]}[backends[0]]
    for index in range(4):
        p = start()
        r = ask(p, cmd="load", model="m", path=os.path.join(F.DATA, "models/tiny/1.0/tiny.onnx"),
                library=os.path.join(base, "onnxruntime/1.32.0/libonnxruntime.so.1.32.0"),
                plugin=os.path.join(base, "onnxruntime-webgpu/0.6.0/libonnxruntime_providers_webgpu.so"),
                vendors=vendors, deviceId=0, gpuName="", adapterIndex=index)
        p.stdin.close()
        p.wait(10)
        if r.get("adapters"):
            check("worker: another GPU than the wanted one is refused", r["gpu"] is True and "instead of" in r["error"], {"answer": r})
            return index
    return None


def main():
    need = [f["name"] for r in json.load(open(os.path.join(F.ROOT, "src/core/ml/models.json")))["runtimes"] for f in r["files"]]
    missing = [n for n in need if not os.path.exists(os.path.join(LIBS, n))]
    if missing:
        print("SKIP: ONNX Runtime is missing in external_libs/onnxruntime, run scripts/fetch-onnxruntime.sh", flush=True)
        return 3
    api = GcsApi(timeout=60)
    api.wait_for("!!editingWorkspaceLoader.item", 60)
    api.exec(PROBE)

    # the real runtimes and the tiny model, downloaded from a server of our own
    srv = F.Files()
    runtimes = F.real_runtimes(srv, LIBS)
    ids = [r["id"] for r in runtimes]
    models = [F.model(srv, "tiny", F.tiny_model(), ids), F.model(srv, "broken", b"this is no model", ids), F.model(srv, "absent", b"x", ids)]
    F.set_list(api, runtimes, models)
    api.exec("AiModels.download('tiny'); AiModels.download('broken'); return true;")
    for id in ("tiny", "broken"):
        check(f"{id}: downloaded", F.wait_state(api, id, "ready", "failed") == "ready", {"error": F.item(api, id, "error")})
    check("no process before the first request", api.eval("AiWorker.pid") == 0, {})

    def start(model="tiny", n=8, s=1.0, timeout=60000):
        api.exec(RUN % (P, json.dumps(model), n, n, n * n, s, timeout))

    def results(count=1, timeout=90):
        api.wait_for(f"{P}.r.length >= {count}", timeout)
        out = api.eval(f"{P}.r")
        api.exec(f"{P}.r = []; return true;")
        return out if count > 1 else out[0]

    def run(**kw):
        start(**kw)
        return results()

    def right(r, n=8, s=1.0):
        """y = x*x + x with x = 0.25 everywhere; t = s + s."""
        o = {t["name"]: t for t in r["outputs"]}
        return r["ok"] and o["y"]["shape"] == [1, 4, n, n] and o["y"]["bytes"] == 16 * n * n \
            and abs(o["y"]["first"] - (n * 0.0625 + 0.25)) < 0.01 and abs(o["t"]["first"] - 2 * s) < 0.001

    def pid():
        return api.eval("AiWorker.pid")

    # -- the GPU chosen in the top bar ---------------------------------------
    chosen = api.eval("Backend.preferredDecoder")
    backends = [b for b in api.eval("Backend.availableDecoders") if b in VENDOR]
    if not backends:
        print("no GPU here: the GPU part is not tested", flush=True)
    before = 0
    for b in backends:
        api.exec(f"Backend.preferredDecoder = {json.dumps(b)}; return true;")
        name = api.eval("AiWorker.deviceName")
        r = run()
        now = pid()
        check(f"{b}: runs on that GPU, says which", right(r) and r["gpu"] is True and r["note"] == ""
              and any(v in r["device"] for v in VENDOR[b]), {"chosen": name, "result": r})
        check(f"{b}: a new process for the new device", now not in (0, before) and (not before or gone(before) or wait_until(lambda: gone(before), 10, "old process ends") is None),
              {"pid": now, "before": before})
        r = run(n=16)
        check(f"{b}: the same process again, another picture size", right(r, 16) and pid() == now, {"result": r})
        libs = open(f"/proc/{now}/maps").read()
        check(f"{b}: the plugin is loaded there and not in the editor", "providers_webgpu" in libs
              and "onnxruntime" not in open(f"/proc/{api.eval('AiControl.pid')}/maps").read(), {})
        inodes = {os.readlink(f"/proc/{now}/fd/{fd}")[8:-1] for fd in os.listdir(f"/proc/{now}/fd")
                  if os.readlink(f"/proc/{now}/fd/{fd}").startswith("socket:")}
        inet = {line.split()[9] for t in ("tcp", "tcp6", "udp", "udp6") for line in open(f"/proc/{now}/net/{t}").read().splitlines()[1:]}
        check(f"{b}: no network connection", not (inodes & inet), {"sockets": len(inodes)})
        check(f"{b}: telemetry is off", b"ORT_DISABLE_TELEMETRY=1" in open(f"/proc/{now}/environ", "rb").read().split(b"\0"), {})
        before = now

    # one model somewhere else than the top bar says
    if backends:
        api.exec(f"Backend.preferredDecoder = {json.dumps(backends[0])}; AiModels.setDevice('tiny', 'cpu'); return true;")
        r = run()
        check("this model on the CPU, the top bar on a GPU", right(r) and r["device"] == "CPU" and r["note"] == "", {"result": r})
        for d in api.eval("AiModels.devices")[1:-1]:
            api.exec(f"AiModels.setDevice('tiny', {json.dumps(d['id'])}); return true;")
            r = run()
            check(f"this model on {d['id']}", right(r) and r["gpu"] is True and any(v in r["device"] for v in VENDOR[d["id"].split("-")[0]]), {"device": d, "result": r})
        api.exec("AiModels.setDevice('tiny', 'gpu'); return true;")

    # The adapter number is only a guess, what counts is the GPU that came up:
    # with a wrong number to begin with it still ends on the right one.
    wrong = protocol(F, backends)
    if wrong is not None:
        api.exec(f"Backend.preferredDecoder = {json.dumps(backends[0])}; AiWorker.setForTests(60000, {{}}, {wrong}); return true;")
        r = run()
        check("wrong adapter number: found out, the right GPU in the end", right(r) and any(v in r["device"] for v in VENDOR[backends[0]])
              and r["note"] == "", {"wrong": wrong, "result": r})

    if backends:
        # no usable driver: the CPU does it and says so
        api.exec(f"Backend.preferredDecoder = {json.dumps(backends[0])}; "
                 "AiWorker.setForTests(60000, {VK_DRIVER_FILES: '/nonexistent/driver.json'}); return true;")
        r = run()
        check("no Vulkan driver: ran on the CPU, with the reason", right(r) and r["gpu"] is False and r["device"] == "CPU"
              and r["note"].startswith("ran on the CPU: "), {"result": r})
        api.exec("AiWorker.setForTests(60000, {}); return true;")
        # the GPU's memory is full: once more in an empty process; then the CPU; a while later the GPU again
        full = os.path.join(os.environ["GCS_RUN_DIR"], "full")
        os.makedirs(full)
        api.exec(f"AiWorker.setForTests(60000, {{GCS_AI_TEST_FULL: {json.dumps(full)}}}); return true;")
        open(full + "/1", "w").close()
        r = run()
        check("no video memory for a moment: the GPU does it at the second try", right(r) and r["gpu"] is True and r["note"] == "" and not os.listdir(full), {"result": r})
        for n in "12":
            open(full + "/" + n, "w").close()
        r = run()
        check("no video memory twice: the CPU, with the reason", right(r) and r["gpu"] is False and "not enough free video memory" in r["note"], {"result": r})
        time.sleep(15.5)
        r = run()
        check("a while later the GPU is tried again", right(r) and r["gpu"] is True and r["note"] == "", {"result": r})
        api.exec("AiWorker.setForTests(60000, {}); return true;")
        r = run()
        # a crash while the GPU works: the same request again on the CPU
        r = run()
        check("the driver is back: the GPU again", r["gpu"] is True and r["note"] == "", {"result": r})
        p = pid()
        os.kill(p, signal.SIGSTOP)
        start()
        api.wait_for("AiWorker.waiting === 1", 10)
        settle()
        os.kill(p, signal.SIGKILL)
        r = results()
        check("crash on the GPU: done on the CPU, with the reason", right(r) and r["gpu"] is False and "signal 9" in r["note"], {"result": r})

    # -- CPU mode -------------------------------------------------------------
    api.exec("Backend.preferredDecoder = 'cpu'; return true;")
    r = run()
    p = pid()
    libs = sorted({line.split()[-1] for line in open(f"/proc/{p}/maps") if "/" in line})
    check("CPU mode: runs on the CPU, nothing to report", right(r) and r["gpu"] is False and r["device"] == "CPU" and r["note"] == "", {"result": r})
    # (libraries the program itself is linked to are in every process of it)
    own = {line.split()[-1] for line in open(f"/proc/{api.eval('AiControl.pid')}/maps") if "/" in line}
    linked = os.popen(f"ldd {os.environ['GCS_APP_BIN']}").read()
    bad = [x for x in libs if any(g in x for g in GPU_LIBS) and os.path.basename(x).split(".so")[0] not in linked]
    check("CPU mode: no GPU library in the process", any("libonnxruntime.so" in x for x in libs) and not bad
          and not any("vulkan" in x or "webgpu" in x for x in libs), {"bad": bad, "editor": len(own)})
    check("low priority", int(open(f"/proc/{p}/stat").read().rsplit(")", 1)[1].split()[16]) == max(10, os.getpriority(os.PRIO_PROCESS, 0)), {"worker": open(f"/proc/{p}/stat").read().rsplit(")", 1)[1].split()[16], "test": os.getpriority(os.PRIO_PROCESS, 0)})

    api.exec("AiModels.setDevice('tiny', 'nvidia-0'); return true;")
    r = run()
    check("CPU mode wins over the model's own GPU", right(r) and r["gpu"] is False, {"result": r})
    api.exec("AiModels.setDevice('tiny', 'gpu'); return true;")
    r = run()
    p = pid()

    # two requests at once: one after the other, each its own answer
    start(s=1.0)
    start(s=2.0, n=16)
    check("two wait", api.eval("AiWorker.waiting") == 2, {"waiting": api.eval("AiWorker.waiting")})
    a, b = results(2)
    check("both answered, in order", right(a, 8, 1.0) and right(b, 16, 2.0) and pid() == p, {"results": [a, b]})

    # kill -9 in the middle of a request, another one waiting
    os.kill(p, signal.SIGSTOP)
    start()
    start(s=3.0)
    api.wait_for("AiWorker.waiting === 2", 10)
    settle()
    os.kill(p, signal.SIGKILL)
    a, b = results(2)
    check("kill -9: this request fails with a clear message", a["ok"] is False and "stopped unexpectedly" in a["error"], {"result": a})
    check("... the next one gets a new process", right(b, 8, 3.0) and pid() not in (0, p), {"result": b, "pid": pid()})

    # time-out
    p = pid()
    os.kill(p, signal.SIGSTOP)
    r = run(timeout=1000)
    check("time-out: a clear message, the process is gone", r["ok"] is False and "did not answer within 1 s" in r["error"], {"result": r})
    wait_until(lambda: gone(p), 10, "the hanging process is killed")
    check("... and the next request works", right(run()), {})

    # wrong use
    api.exec(f"AiWorker.run('tiny', [{{name: 'x', shape: [1, 3, 2, 2], data: new ArrayBuffer(48)}}], function(r) {{ {P}.r = [{{error: r.error}}] }}); return true;")
    r = results()
    check("a wrong shape is named", "\"x\" must be f32 [1, 4, any, any], not f32 [1, 3, 2, 2]" in r["error"], {"result": r})
    check("a model that is none", "The model failed" in run(model="broken")["error"], {})
    check("a model that is not downloaded", "not downloaded" in run(model="absent")["error"], {})

    # the Test button, on the GPU when there is one
    if backends:
        api.exec(f"Backend.preferredDecoder = {json.dumps(chosen if chosen in backends else backends[0])}; return true;")
    api.exec("settingsWindow.showAiModelsPage(); return true;")
    api.wait_for("settingsWindow.visible", 10)
    F.click(api, "aiTestButton_tiny")
    api.wait_for("['ok','failed'].indexOf(AiModels.item('tiny').testState) >= 0", 60)
    settle()
    t = F.text(api, "aiTest_tiny")
    check("Test: works, where and how fast", t.startswith("Works on " + ("" if backends else "the CPU")) and "first run" in t
          and "CPU" not in (t if backends else ""), {"text": t})
    C.snap("ai_worker_test.png")
    F.click(api, "aiTestButton_broken")
    api.wait_for("['ok','failed'].indexOf(AiModels.item('broken').testState) >= 0", 60)
    check("Test of a broken model: the error", F.item(api, "broken", "testState") == "failed" and F.text(api, "aiTest_broken") != "",
          {"text": F.text(api, "aiTest_broken")})
    api.exec("settingsWindow.close(); return true;")

    # a deleted model leaves the process
    run()
    p = pid()
    api.exec("AiModels.remove('tiny'); return true;")
    wait_until(lambda: gone(p), 10, "the process with the deleted model ends")
    check("deleted: not runnable any more", "not downloaded" in run()["error"] and pid() == 0, {})
    api.exec("AiModels.download('tiny'); return true;")
    F.wait_state(api, "tiny", "ready")

    # no work: it ends
    api.exec("AiWorker.setForTests(300, {}); return true;")
    check("runs again after a new download", right(run()), {})
    p = pid()
    api.wait_for("AiWorker.pid === 0", 10)
    wait_until(lambda: gone(p), 10, "the idle process ends")
    check("ends when there is no work", True, {})

    # -- the end of the editor ------------------------------------------------
    for how in ("closed", "killed"):
        w = F.Window("editor_" + how)
        F.set_list(w.api, runtimes, models)
        w.api.exec("Backend.preferredDecoder = 'cpu'; return true;")
        w.api.exec("AiWorker.run('broken', [], function() {}); return true;")
        w.api.wait_for("AiWorker.pid > 0 && AiWorker.waiting === 0", 30)
        p = w.api.eval("AiWorker.pid")
        if how == "closed":
            w.close()
        else:
            w.proc.kill()
            w.proc.wait(10)
        wait_until(lambda: gone(p), 5, f"the process ends with the editor ({how})")
        check(f"editor {how}: its process is gone", True, {"pid": p})
    print("PASS" if not R.fails else "FAIL: " + ", ".join(R.fails), flush=True)
    return 0 if not R.fails else 1


if __name__ == "__main__":
    sys.exit(main())
