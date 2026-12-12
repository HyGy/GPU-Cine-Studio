#!/usr/bin/env python3
"""Canvas-level comparison of test_app_overlay.py grabs: compare_overlay.py GRABS_A GRABS_B
(e.g. the gpu run vs the wrapped run: gccoverlay vs gdkpixbufoverlay). Prints max / mean /
p99.9 of |A - B| per frame; exit 1 if any frame differs by more than --max (default 0)."""
import os
import sys

import numpy as np

W, H = 1280, 720
FRAMES = [20, 80, 125, 180, 225, 280, 320, 355]


def main(argv):
    a, b = argv[1:3]
    mx = int(argv[argv.index("--max") + 1]) if "--max" in argv else 0
    worst = 0
    for fr in FRAMES:
        x = np.fromfile(os.path.join(a, f"{fr}.rgba"), np.uint8).reshape(H, W, 4)[..., :3].astype(int)
        y = np.fromfile(os.path.join(b, f"{fr}.rgba"), np.uint8).reshape(H, W, 4)[..., :3].astype(int)
        d = np.abs(x - y)
        worst = max(worst, int(d.max()))
        print(f"frame {fr:>4}: max {d.max():>3} mean {d.mean():.4f} p99.9 {np.percentile(d, 99.9):.0f} >2: {(d.max(axis=2) > 2).mean() * 100:.4f}%")
    print("worst max", worst)
    return 0 if worst <= mx else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
