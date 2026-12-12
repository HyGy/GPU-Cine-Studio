#!/usr/bin/env python3
"""Compare the frames test_app_wipe.py probe stored for two app builds:

    compare_wipe_dirs.py OLD_DIR NEW_DIR [nick,nick,...]

(OLD_DIR/<nick>/{grab,tap}_<frame>.rgba, 640x360 RGBA). Rows 0..H-2 must be
identical (max 0), grab and tap; the last row is reported only (smptealpha shows
uninitialised memory there for 27 of the 64 wipe types, gccwipe defines it).
"""
import json
import os
import sys

import numpy as np

W, H = 640, 360


def main(argv):
    old, new = argv[1], argv[2]
    nicks = argv[3].split(",") if len(argv) > 3 else sorted(os.listdir(old))
    bad = []
    for nick in nicks:
        res = {"nick": nick}
        worst = last = 0
        for f in sorted(x for x in os.listdir(os.path.join(old, nick)) if x.endswith(".rgba")):
            a = np.fromfile(os.path.join(old, nick, f), np.uint8).reshape(H, W, 4).astype(int)
            b = np.fromfile(os.path.join(new, nick, f), np.uint8).reshape(H, W, 4).astype(int)
            d = np.abs(a - b)
            worst = max(worst, int(d[:H - 1].max()))
            last = max(last, int(d[H - 1].max()))
        res.update({"max_rows0_to_H-2": worst, "last_row_max": last, "ok": worst == 0})
        print(json.dumps(res))
        if worst:
            bad.append(nick)
    print("PASS" if not bad else "FAIL: " + ",".join(bad))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
