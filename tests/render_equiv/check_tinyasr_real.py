#!/usr/bin/env python3
"""By hand, not in the test list: TinyASR as it is used. Downloads the real language pack (about
35 MB, into the test's own data folder), tests it, and transcribes TINYASR_SOUND with it.

    XDG_DATA_HOME=/tmp/tinyasr-data TINYASR_SOUND=/path/hu.wav TINYASR_LANGUAGE=hu GCS_AI_REAL_DOWNLOADS=1 \\
    RE_TEST_SCRIPT=$PWD/tests/render_equiv/check_tinyasr_real.py tests/render_equiv/run_app.sh tinyasr-real
"""
import json
import os
import shutil
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from clip_common import GcsApi, R, T  # noqa: E402

check, wait_until, P, J = R.check, R.wait_until, R.P, json.dumps
LANG = os.environ.get("TINYASR_LANGUAGE", "hu")
ST = "root.transcripts"


def main():
    if not os.environ.get("XDG_DATA_HOME", "").startswith("/tmp/"):
        sys.exit("Set XDG_DATA_HOME to a folder under /tmp: the pack must not land in your own models folder.")
    sound = os.path.join(R.WORK, "sound.wav")
    os.makedirs(R.WORK, exist_ok=True)
    shutil.copy(os.environ["TINYASR_SOUND"], sound)
    api = GcsApi(timeout=90)
    wait_until(lambda: api.eval(f"!!(editingWorkspaceLoader.item && {P})") is True, 60, "workspace")
    T.load_fixture(api, "tinyasr", lambda t: t)
    api.exec(f"Backend.projectBinModel.addFile({J(sound)}); {ST}.setModel('tinyasr'); {ST}.setLanguage({J(LANG)}); return true;")
    pack = api.eval(f"{ST}.modelItem.modelId")
    api.exec(f"AiModels.download({J(pack)}); return true;")
    state = lambda: api.eval(f"AiModels.item({J(pack)}).state")  # noqa: E731
    wait_until(lambda: state() in ("ready", "failed"), 120, "the download")
    check("downloaded and checked", state() == "ready", {"pack": pack, "state": state(), "error": api.eval(f"AiModels.item({J(pack)}).error")})
    api.exec(f"Speech.test({J(pack)}); return true;")
    wait_until(lambda: api.eval(f"AiModels.item({J(pack)}).testText") != "" and api.eval("Speech.running") == "" and api.eval(f"AiModels.item({J(pack)}).testState") != "running", 60, "the test")
    print("TEST SAYS", api.eval(f"[AiModels.item({J(pack)}).testState, AiModels.item({J(pack)}).testText]"))
    why = api.eval(f"{ST}.ask([{J(sound)}])")
    wait_until(lambda: api.eval(f"{ST}.running") == "" and bool(api.eval(f"{ST}.of({J(sound)})")), 120, "the text")
    t = api.eval(f"{ST}.of({J(sound)})")
    for x in t["lines"]:
        print("%6.2f %6.2f  %s" % (x["s"], x["e"], x["text"]))
    check("a whole text, named after the model and the language", why is True and t["done"] is True and len(t["lines"]) > 3 and t["lang"] == LANG,
          {"label": api.eval(f"{ST}.versions({J(sound)})[0].name"), "device": api.eval(f"{ST}.jobs.get(0).device"), "note": api.eval(f"{ST}.note({J(sound)})")})
    print("\nRESULT:", "PASS" if not R.fails else "FAIL " + ", ".join(R.fails))
    return 1 if R.fails else 0


if __name__ == "__main__":
    sys.exit(main())
