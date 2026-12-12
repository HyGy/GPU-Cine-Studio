#!/usr/bin/env python3
"""Canvas-level comparison of the grabs test_app_gpufx.py writes in three
configurations (GPU chains, CPU-wrapped chains in GL mode, CPU timeline mode),
net of what the GL and CPU timelines already differ by without effects.

    compare_gpufx.py GRABS_GPU GRABS_WRAPPED GRABS_CPU [GRABS_GPU_NOFX GRABS_WRAPPED_NOFX GRABS_CPU_NOFX]

Per frame: max / mean / p99.9 of |gpu - cpu| and |wrapped - cpu| (what the
user sees change between the preview and the CPU timeline), and the same for
the effect-free project (the GL-vs-CPU timeline baseline).
"""
import os
import sys

import numpy as np

W, H = 1280, 720
FRAMES = [20, 80, 125, 180, 225, 280, 320, 355, 385, 425, 465]


def load(d, fr):
    return np.fromfile(os.path.join(d, f"{fr}.rgba"), np.uint8).reshape(H, W, 4)[..., :3].astype(int)


def st(a, b):
    d = np.abs(a - b)
    return d.max(), d.mean(), np.percentile(d, 99.9), (d.max(axis=2) > 2).mean() * 100


def main(argv):
    gpu, wrp, cpu = argv[1:4]
    base = argv[4:7] if len(argv) >= 7 else None
    print(f"{'frame':>5} | {'GPU vs CPU-mode':^34} | {'wrapped vs CPU-mode':^34}"
          + (f" | {'baseline (no fx) gpu / wrapped vs CPU':^34}" if base else ""))
    print(f"{'':>5} | {'max':>4} {'mean':>6} {'p99.9':>5} {'>2 %':>7}   | {'max':>4} {'mean':>6} {'p99.9':>5} {'>2 %':>7}"
          + (f"   | {'max':>4} {'mean':>6} {'p99.9':>5} {'>2 %':>7}" if base else ""))
    rows = []
    for fr in FRAMES:
        c = load(cpu, fr)
        a = st(load(gpu, fr), c)
        b = st(load(wrp, fr), c)
        line = f"{fr:>5} | {a[0]:>4} {a[1]:>6.3f} {a[2]:>5.0f} {a[3]:>7.3f}   | {b[0]:>4} {b[1]:>6.3f} {b[2]:>5.0f} {b[3]:>7.3f}"
        if base:
            n = st(load(base[0], fr), load(base[2], fr))
            line += f"   | {n[0]:>4} {n[1]:>6.3f} {n[2]:>5.0f} {n[3]:>7.3f}"
        print(line)
        rows.append((a, b))
    if base:
        print("\nEffect-induced change (fx - nofx, per config) compared between configs: |dGPU - dCPU| / |dWrapped - dCPU|")
        print(f"{'frame':>5} | {'max':>4} {'mean':>6} {'p99.9':>5} {'>2 %':>7}   | {'max':>4} {'mean':>6} {'p99.9':>5} {'>2 %':>7}")
        for fr in FRAMES:
            dc = load(cpu, fr) - load(base[2], fr)
            a = st(load(gpu, fr) - load(base[0], fr), dc)
            b = st(load(wrp, fr) - load(base[1], fr), dc)
            print(f"{fr:>5} | {a[0]:>4} {a[1]:>6.3f} {a[2]:>5.0f} {a[3]:>7.3f}   | {b[0]:>4} {b[1]:>6.3f} {b[2]:>5.0f} {b[3]:>7.3f}")
    print("mean over frames: GPU mean %.3f, wrapped mean %.3f" % (
        np.mean([r[0][1] for r in rows]), np.mean([r[1][1] for r in rows])))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
