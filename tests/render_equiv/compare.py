#!/usr/bin/env python3
"""Helpers for tests/render_equiv: decode a rendered file to RGBA through
the project GStreamer's GL path, compare RGBA frames, read colour tags.

    compare.py decode FILE W H OUT.rgba     all frames, RGBA, concatenated
    compare.py diff A.rgba B.rgba W H [--frame-b N] [--gray]
                                            stats of A vs frame N of B
    compare.py tags FILE                    colour tags (discoverer + ffprobe)

The decode uses avdec_h264/avdec_h265 (bit-exact software decoders) and the
SAME glcolorconvert YUV->RGBA the preview would use, driven by the colorimetry
the stream is tagged with - so a mis-tagged file shows up as an error here.
Must run inside the environment tests/render_equiv/env.sh sets up.
"""
import json
import os
import subprocess
import sys

import numpy as np


def decode(path, w, h, out):
    probe = subprocess.run(["gst-discoverer-1.0", path], capture_output=True, text=True).stdout
    dec = "avdec_h265" if ("H.265" in probe or "HEVC" in probe) else "avdec_h264"
    demux = "matroskademux" if path.endswith((".mkv", ".webm")) else "qtdemux"
    cmd = ["gst-launch-1.0", "-q", "filesrc", f"location={path}", "!", demux, "!",
           "h265parse" if dec == "avdec_h265" else "h264parse", "!", dec, "!",
           "glupload", "!", "glcolorconvert", "!",
           "video/x-raw(memory:GLMemory),format=RGBA", "!", "gldownload", "!",
           "video/x-raw,format=RGBA", "!", "filesink", f"location={out}"]
    subprocess.run(cmd, check=True)
    n = os.path.getsize(out) // (w * h * 4)
    return n


def load(path, w, h, frame=0):
    sz = w * h * 4
    with open(path, "rb") as f:
        f.seek(frame * sz)
        b = f.read(sz)
    if len(b) != sz:
        raise SystemExit(f"{path}: frame {frame} missing ({len(b)} bytes)")
    return np.frombuffer(b, np.uint8).reshape(h, w, 4).astype(np.int16)


def stats(a, b, gray_mask=None):
    d = a[..., :3] - b[..., :3]
    ad = np.abs(d)
    mse = float(np.mean(d.astype(np.float64) ** 2))
    out = {
        "max": int(ad.max()),
        "mean_abs": [round(float(ad[..., c].mean()), 4) for c in range(3)],
        "mean_delta": [round(float(d[..., c].mean()), 4) for c in range(3)],
        "p99_9": int(np.percentile(ad, 99.9)),
        "psnr": round(10 * np.log10(255 * 255 / mse), 2) if mse > 0 else 99.0,
        "alpha_min_a": int(a[..., 3].min()),
        "alpha_min_b": int(b[..., 3].min()),
    }
    # "Flat" pixels: no neighbour differs (chroma subsampling only bites at
    # colour edges). Edge pixels are reported separately.
    g = a[..., :3]
    flat = np.ones(g.shape[:2], bool)
    for dy, dx in ((0, 1), (1, 0), (0, -1), (-1, 0), (1, 1), (-1, -1)):
        flat &= np.all(np.roll(g, (dy, dx), (0, 1)) == g, axis=2)
    if flat.any():
        out["flat_max"] = int(ad[flat].max())
        out["flat_mean"] = round(float(ad[flat].mean()), 4)
    if (~flat).any():
        out["edge_max"] = int(ad[~flat].max())
    return out


def tags(path):
    res = {}
    p = subprocess.run(["gst-discoverer-1.0", "-v", path], capture_output=True, text=True).stdout
    for tok in ("colorimetry", "chroma-site", "profile"):
        for line in p.splitlines():
            if tok in line and "video" in line.lower():
                import re
                m = re.search(tok + r"=\(string\)([^,\s]+)", line)
                if m:
                    res[tok] = m.group(1)
                    break
    try:
        f = subprocess.run(["ffprobe", "-v", "error", "-select_streams", "v:0", "-show_entries",
                            "stream=codec_name,pix_fmt,color_range,color_space,color_transfer,color_primaries",
                            "-of", "json", path], capture_output=True, text=True).stdout
        res["ffprobe"] = json.loads(f)["streams"][0]
    except Exception as e:  # ffprobe is optional
        res["ffprobe_error"] = str(e)
    return res


def main(argv):
    if len(argv) < 2:
        print(__doc__)
        return 2
    cmd = argv[1]
    if cmd == "decode":
        print(decode(argv[2], int(argv[3]), int(argv[4]), argv[5]))
    elif cmd == "diff":
        w, h = int(argv[4]), int(argv[5])
        fb = int(argv[argv.index("--frame-b") + 1]) if "--frame-b" in argv else 0
        print(json.dumps(stats(load(argv[2], w, h), load(argv[3], w, h, fb))))
    elif cmd == "tags":
        print(json.dumps(tags(argv[2])))
    else:
        print(__doc__)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
