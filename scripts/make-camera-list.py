#!/usr/bin/env python3
"""Writes data/cameras/gyroflow.json from Gyroflow's lens profiles (CC0 1.0).

    python3 -I scripts/make-camera-list.py            # downloads COMMIT
    python3 -I scripts/make-camera-list.py file.tgz   # the same archive, already here

Every camera on a line of its own. Who measured a profile is left out (names of private persons, also in the files' names: the id is a hash).
fov: degrees across the width, of the lens as it is. readout: milliseconds from the first row of the
picture to the last one, negative = from the bottom up; null = not known.
"""
import hashlib
import io
import json
import math
import os
import sys
import tarfile
import urllib.request

COMMIT, DATE = "f93bef657d34fa5700a9fc68f5db00bbc370d0b2", "2026-11-13"
OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "data", "cameras", "gyroflow.json")


def text(x):
    return " ".join(str(x or "").split())


def fov(f, half, k):
    """OpenCV's fisheye model; None where it folds back before the edge."""
    last = 0.0
    for i in range(1, 1571):
        t = i / 1000
        r = f * t * (1 + k[0] * t**2 + k[1] * t**4 + k[2] * t**6 + k[3] * t**8)
        if r <= last:
            return None
        if r >= half:
            return round(2 * math.degrees(t - 0.001 * (r - half) / (r - last)), 1)
        last = r
    return None


def entry(path, d):
    p, size = d["fisheye_params"], d["calib_dimension"]
    m, k = p["camera_matrix"], p["distortion_coeffs"]
    w, h = int(size["w"]), int(size["h"])
    if w < 16 or h < 16 or len(k) != 4 or not all(math.isfinite(x) for x in k + m[0] + m[1]) or m[0][0] <= 0 or m[1][1] <= 0:
        return None
    sizes = {(w, h)}
    for s in d.get("compatible_settings") or []:
        if s.get("width") and s.get("height"):
            sizes.add((int(s["width"]), int(s["height"])))
    e = {"id": "gyroflow-" + hashlib.sha1(path.encode()).hexdigest()[:10], "brand": text(d["camera_brand"]), "camera": text(d["camera_model"]), "lens": text(d["lens_model"]),
         "mode": text(d.get("camera_setting")), "width": w, "height": h, "fps": round(float(d.get("fps") or 0), 3),
         "fov": fov(m[0][0], w / 2, k), "readout": round(float(d["frame_readout_time"]), 2) if d.get("frame_readout_time") else None,
         "matrix": [round(x, 2) for x in (m[0][0], m[1][1], m[0][2], m[1][2])], "distortion": [round(x, 6) for x in k],
         "error": round(float(p.get("RMS_error") or 0), 2)}
    if len(sizes) > 1:
        e["sizes"] = sorted(sizes)
    if text(d.get("note")):
        e["note"] = text(d["note"])[:200]
    if (d.get("input_horizontal_stretch") or 1) != 1:
        e["stretch"] = d["input_horizontal_stretch"]
    if d.get("digital_lens"):
        e["digital"] = d["digital_lens"]
    return e


def main():
    if len(sys.argv) > 1:
        raw = open(sys.argv[1], "rb").read()
    else:
        raw = urllib.request.urlopen(f"https://codeload.github.com/gyroflow/lens_profiles/tar.gz/{COMMIT}", timeout=120).read()
    found, left = [], 0
    with tarfile.open(fileobj=io.BytesIO(raw)) as tar:
        for m in tar:
            path = m.name.split("/", 1)[-1]
            if not m.isfile() or not path.endswith(".json") or path.startswith("."):
                continue
            e = entry(path, json.load(tar.extractfile(m)))
            if e:
                found.append(e)
            else:
                left += 1
    found.sort(key=lambda e: (e["brand"].lower(), e["camera"].lower(), e["lens"].lower(), e["mode"].lower(), -e["width"], e["id"]))
    head = {"format": 1, "name": "Gyroflow lens profiles", "url": "https://github.com/gyroflow/lens_profiles",
            "version": COMMIT[:7], "date": DATE, "licence": "CC0-1.0"}
    with open(OUT, "w", encoding="utf-8") as f:
        f.write(json.dumps(head, ensure_ascii=False)[:-1] + ', "cameras": [\n')
        f.write(",\n".join(json.dumps(e, ensure_ascii=False, separators=(",", ":")) for e in found))
        f.write("\n]}\n")
    print(len(found), "cameras,", left, "left out,", os.path.getsize(OUT) // 1024, "KB,", sum(e["readout"] is not None for e in found), "with a read-out time,", sum(e["fov"] is None for e in found), "without a field of view")


if __name__ == "__main__":
    main()
