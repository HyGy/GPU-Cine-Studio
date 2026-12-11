#!/usr/bin/env python3
"""grabCanvasFrame regression: SHA-256 of the raw RGBA + the JSON of each
tap frame, written to $RE_APP_WORK/grab_hashes.json. Run it with two builds
(GCS_BUILD_DIR) and diff the files - they must be byte-identical (the
preview_frame work rewrote grabCanvasFrame on top of copyLastCanvasFrame).

    RE_TEST_SCRIPT=$PWD/tests/render_equiv/grab_hash.py tests/render_equiv/run_app.sh hash
"""
import hashlib
import json
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import test_app_render as T  # noqa: E402


def main():
    api = T.GcsApi(timeout=60)
    path, n = T.make_project(os.path.join(T.WORK, "proj"))
    T.load(api, path, n)
    out = {"glMode": api.eval(f"{T.E}.glMode")}
    for fr in T.FRAMES:
        g = os.path.join(T.WORK, f"grab_{fr}.rgba")
        info = T.grab(api, fr, g)
        h = hashlib.sha256(open(g, "rb").read()).hexdigest()
        out[str(fr)] = {"sha256": h, "json": info}
    with open(os.path.join(T.WORK, "grab_hashes.json"), "w") as f:
        json.dump(out, f, indent=1, sort_keys=True)
    print(json.dumps(out), flush=True)


if __name__ == "__main__":
    main()
