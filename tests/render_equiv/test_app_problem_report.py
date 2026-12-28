#!/usr/bin/env python3
"""Help > Report a Problem..., the log of every start and the notice after a crash.

Run through tests/render_equiv/run_app.sh (RE_TEST_SCRIPT). A second window of the
program (same settings folder) is crashed, killed and closed.
"""
import glob
import json
import os
import re
import signal
import sys
import zipfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import test_app_clip_monitor as C  # noqa: E402
from ai_fixture import Window  # noqa: E402
from clip_common import snap  # noqa: E402
from test_app_clip_monitor import R, T, GcsApi, check, settle, wait_until  # noqa: E402

J = json.dumps
CONFIG = os.path.join(os.environ["XDG_CONFIG_HOME"], "gpu-cine-studio")
LOGS = os.path.join(CONFIG, "logs")
D = "reportDialog"


def find(api, name, expr):
    return C.find(api, D + ".contentItem", name, expr)


def click(api, name):
    settle()
    r = C.rect(api, D + ".contentItem", name)
    C.click(api, r[0] + r[2] / 2, r[1] + r[3] / 2)
    settle()


def log_of(pid):
    return glob.glob(os.path.join(LOGS, f"*-{pid}.txt"))[0]


def main():
    api = GcsApi(timeout=90)
    api.wait_for("!!editingWorkspaceLoader.item", 60)
    own = [f for f in glob.glob(os.path.join(LOGS, "*.txt"))]
    text = open(own[0]).read()
    check("the start has a log with version, system and the messages, each with its time", len(own) == 1 and text.startswith("GPU Cine Studio ") and "\nGStreamer: " in text and re.search(r"^\d\d:\d\d:\d\d\.\d{3} CodecCheck: ", text, re.M) is not None
          and "Processor: " in text, {"files": own, "head": text[:300]})
    check("the terminal gets the same", "Processor: " in open(os.environ["GCS_APP_LOG"], errors="replace").read(), {})
    check("only the user can read it", os.stat(own[0]).st_mode & 0o77 == 0 and os.stat(LOGS).st_mode & 0o77 == 0, {})
    check("nothing is said about an earlier run", api.eval(f"[ProblemReport.lastStop, {D}.visible]") == ["", False], {})

    os.environ["GCS_TEST_LAST_STOP"] = "1"

    def ended(how, name):
        """One run that ends like this, and what the next one says about it."""
        w = Window(name)
        log = log_of(w.proc.pid)
        w.api.exec("console.log('last words of " + name + "'); return true;")
        w.proc.send_signal(how) if how else w.close()
        w.proc.wait(30)
        n = Window(name + "_next")
        n.api.wait_for("root.lastStopTold", 20)
        if how in (signal.SIGSEGV, signal.SIGKILL):
            wait_until(lambda: n.api.eval(f"{D}.visible") is True, 10, "the notice")
        said = n.api.eval(f"[ProblemReport.lastStop, {D}.visible]")
        return n, said, log, open(w.log.name, errors="replace").read()

    n, said, log, terminal = ended(signal.SIGSEGV, "crash")
    t = open(log, errors="replace").read()
    check("after a crash: the window is there", said == ["crash", True], {"said": said})
    check("the crash is in the log, after the last message", 0 < t.find("last words of crash") < t.find("=== GPU Cine Studio crashed: SIGSEGV") < t.find("=== end of backtrace"), {"tail": t[-600:]})
    check("... and in the terminal", "last words of crash" in terminal and "=== end of backtrace" in terminal, {"tail": terminal[-300:]})
    crash = open(os.path.join(CONFIG, "crash.log")).read()
    check("crash.log names the build", ", build " in crash and "build ?" not in crash and "(+0x" in crash, {"text": crash[:500]})
    names = n.api.eval(f"{D}.files.map(function(f) {{ return [f.name, f.about] }})")
    check("the crashed run is the first log of the report", names[0][0] == "system.txt" and names[1][0] == "logs/" + os.path.basename(log) and "unexpectedly" in names[1][1], {"names": names})
    n.close()

    n, said, log, _ = ended(signal.SIGKILL, "kill")
    check("after a kill: the window is there", said == ["killed", True], {"said": said})
    n.close()
    n, said, log, _ = ended(None, "close")
    check("after an orderly end: nothing", said == ["", False], {"said": said})
    n.close()
    n, said, log, _ = ended(signal.SIGTERM, "term")
    check("after SIGTERM: nothing", said == ["", False], {"said": said})
    n.close()

    # -- the window, by the menu ---------------------------------------------
    T.load_fixture(api, "report")
    settle()
    api.exec("Backend.setSetting('ai/testApiKey', 'very-secret-1'); return true;")
    api.exec("root.reportProblem(false); return true;"); settle()
    wait_until(lambda: api.eval(f"{D}.visible") is True, 10, "window")
    check("opened by hand it does not talk of a crash", find(api, "reportHeadline", "o.text") == "Report a problem", {})
    all_text = api.eval(f"{D}.files.map(function(f) {{ return f.text }}).join('')")
    home = os.path.expanduser("~")
    check("neither the home folder nor a key is in it", home + "/" not in all_text and "very-secret-1" not in all_text and "<removed>" in all_text, {"home": all_text.find(home + "/")})
    api.exec(f"{D}.shown = 1; return true;"); settle()
    check("a file can be read before", find(api, "reportText", "o.count") > 5, {})
    snap("report_text.png")
    click(api, "reportBack")
    check("... and back", api.eval(f"{D}.shown") == -1, {})
    api.exec(f"{D}.setSent('settings.txt', false); return true;")
    click(api, "reportWithProject")
    desc = "I moved a clip.\nThen it stopped."
    api.exec(f"var o = {D}; (function() {{ {C.FIND} F(o.contentItem, 'reportDescription').text = {J(desc)} }})(); return true;"); settle()
    path = os.path.join(R.WORK, "my report é.zip")
    check("saved", api.eval(f"{D}.saveTo({J(path)})") is True, {"error": api.eval(f"{D}.error")})
    settle()
    snap("report_window.png")
    z = zipfile.ZipFile(path)
    got = z.namelist()
    check("the zip has the description, the logs, the crash and the project, not what was unticked", z.testzip() is None and z.read("description.txt").decode() == desc
          and "project.gpucs" in got and "crash.log" in got and "system.txt" in got and "settings.txt" not in got and 1 <= sum(g.startswith("logs/") for g in got) <= 4, {"names": got})
    check("the project in it is a project", "timelines" in json.loads(z.read("project.gpucs")), {})
    check("a folder that cannot be written is said", api.eval(f"{D}.saveTo('/proc/no/r.zip')") is False and find(api, "reportResult", "o.text").startswith("Could not save"), {})
    page = api.eval("ProblemReport.issuePage")
    check("the page is the program's own, with nothing about the machine", page.startswith("https://github.com/HyGy/GPU-Cine-Studio/issues/new?body=") and "NVIDIA" not in page and home not in page, {"page": page})
    click(api, "reportClose")
    check("closed", api.eval(f"{D}.visible") is False, {})

    # -- Settings: where the logs are ----------------------------------------
    api.exec("SharedStorage.refresh(); return true;")
    entry = "SharedStorage.usage.filter(function(e) { return e.kind === 'programlog' })[0]"
    wait_until(lambda: api.eval(f"!!({entry})") is True, 20, "list")
    check("Settings > Cache lists the logs", api.eval(f"{entry}.path") == LOGS and api.eval(f"{entry}.bytes") > 0, {})
    api.exec("SharedStorage.empty('programlog', ''); return true;"); settle()
    left = glob.glob(os.path.join(LOGS, "*.txt"))
    check("emptied: only the log in use stays", left == own, {"left": left})
    print("\nRESULT:", "PASS" if not R.fails else "FAIL " + ", ".join(R.fails))
    return 1 if R.fails else 0


if __name__ == "__main__":
    sys.exit(main())
