#!/usr/bin/env python3
"""Headless GL-render matrix (GES level, no app): run via run_ges.sh, which
sets up the project GStreamer + surfaceless EGL for one GL backend.

Timeline (canvas 640x360, 25 fps): pic [0,4) bars [4,8) full-range [8,12)
rotated [12,16) on one layer. Tap frames (RGBA canvas entering the render
filter) are the reference:
  L2  lossless x264 (High 4:4:4, quantizer 0, Y444, MKV) decoded via
      glcolorconvert vs tap: max<=2 (8-bit YUV rounding only)
  L3  colour tags of every output (bt709, limited range)
  L4  every available encoder at 50 Mbit/s vs the tap's codec-free 4:2:0
      reference (ref420): PSNR>=45, |mean delta|<0.5; vs-tap numbers logged
  CPU the CPU timeline's frames vs the GL ones (rotated clip: glvideoflip)
Prints one JSON line per check and a final PASS/FAIL.
"""
import json
import os
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import compare  # noqa: E402

OUT = os.environ["RE_WORK"]
BIN = os.environ["RE_BIN"]
MEDIA = os.environ["RE_MEDIA"]
W, H = 640, 360
FRAMES = [12, 112, 212, 312]
CLIPS = ["pic.mp4", "bars.mp4", "full.mp4", "rot.mp4"]

# (encoder, codec, container, props) - hardware ones only if present.
ENCODERS = [
    ("x264enc", "h264", "mp4", "bitrate=50000;speed-preset=medium"),
    ("nvh264enc", "h264", "mp4", "bitrate=50000"),
    ("nvh265enc", "h265", "mp4", "bitrate=50000"),
    ("vah264enc", "h264", "mp4", "bitrate=50000"),
    ("vah265enc", "h265", "mp4", "bitrate=50000"),
]

fails = []


def have(factory):
    return subprocess.run(["gst-inspect-1.0", "--exists", factory]).returncode == 0


def render(name, extra, gl=True):
    out = os.path.join(OUT, name)
    tap = os.path.join(OUT, name + ".tap")
    os.makedirs(tap, exist_ok=True)
    args = [BIN, "--gl", "1" if gl else "0", "--canvas", f"{W}x{H}", "--fps", "25/1",
            "--out", out, "--tap", tap, "--tap-frames", ",".join(map(str, FRAMES))]
    for c in CLIPS:
        args += ["--clip", "file://" + os.path.join(MEDIA, c)]
    args += extra
    p = subprocess.run(args, capture_output=True, text=True, timeout=600)
    res = [l for l in p.stdout.splitlines() if l.startswith("RESULT")]
    ok = p.returncode == 0 and "RESULT eos" in res
    conv = [l for l in res if "converter" in l]
    return ok, out, tap, res, conv


def check(name, cond, info):
    info = dict(info, check=name, ok=bool(cond))
    print(json.dumps(info), flush=True)
    if not cond:
        fails.append(name)


def ref420(tap, fr):
    """The tap frame through the render's own GL RGBA->I420 bt709 conversion
    and back to RGBA (glcolorconvert), no codec: what a perfect encoder
    would give. Synthetic patterns have so many sharp colour edges that 4:2:0
    alone costs ~35 dB on them, so encoders are measured against this."""
    src = os.path.join(tap, f"render_{fr}.rgba")
    out = src + ".ref420"
    if not os.path.exists(out):
        subprocess.run(["gst-launch-1.0", "-q", "filesrc", f"location={src}", "!", "rawvideoparse",
                        "format=rgba", f"width={W}", f"height={H}", "framerate=25/1", "!", "glupload", "!",
                        "glcolorconvert", "!", "video/x-raw(memory:GLMemory),format=I420,colorimetry=bt709",
                        "!", "glcolorconvert", "!", "video/x-raw(memory:GLMemory),format=RGBA", "!",
                        "gldownload", "!", "filesink", f"location={out}"], check=True)
    return compare.load(out, W, H)


def compare_file(label, out, tap, mode):
    dec = out + ".rgba"
    n = compare.decode(out, W, H, dec)
    for fr in FRAMES:
        a = compare.load(os.path.join(tap, f"render_{fr}.rgba"), W, H)
        b = compare.load(dec, W, H, fr)
        s = compare.stats(a, b)
        if mode == "lossless444":
            # 4:4:4 lossless: only 8-bit RGB<->limited-range YUV rounding
            cond = s["max"] <= 2 and max(s["mean_abs"]) <= 0.6 and s["alpha_min_a"] == 255
            check(f"{label} frame {fr}", cond, dict(s, frames_decoded=n))
        else:
            r = compare.stats(ref420(tap, fr), b)
            cond = r["psnr"] >= 45 and max(abs(x) for x in r["mean_delta"]) < 0.5
            check(f"{label} frame {fr}", cond, {"vs_ref420": r, "vs_tap": s, "frames_decoded": n})
    os.remove(dec)


def main():
    # --- L2 lossless (x264 High 4:4:4 Predictive, quantizer 0, Y444) ------
    ok, out, tap, res, conv = render("l2.mkv", ["--container", "mkv", "--encoder", "x264enc",
                                                "--pixfmt", "Y444", "--profile", "high-4:4:4",
                                                "--props", "quantizer=0;pass=quant"])
    check("L2 render", ok, {"result": res})
    check("L2 encodebin converters passthrough", conv and all("passthrough" in c for c in conv
                                                               if "videoconvert" in c), {"conv": conv})
    if ok:
        compare_file("L2", out, tap, "lossless444")
        t = compare.tags(out)
        check("L3 l2.mkv tags", t.get("colorimetry", "").startswith(("bt709", "2:3:5:1"))
              and t.get("ffprobe", {}).get("color_range") in ("tv", None), t)

    # --- L4 encoders -------------------------------------------------------
    for enc, codec, cont, props in ENCODERS:
        if not have(enc):
            print(json.dumps({"check": f"L4 {enc}", "skipped": "encoder not available"}))
            continue
        fmt = "I420" if enc == "x264enc" else "NV12"
        ok, out, tap, res, conv = render(f"l4_{enc}.{cont}", ["--container", cont, "--codec", codec,
                                                               "--encoder", enc, "--pixfmt", fmt,
                                                               "--props", props])
        check(f"L4 {enc} render", ok, {"result": res, "conv": conv})
        if ok:
            check(f"L4 {enc} converters passthrough", all("passthrough" in c for c in conv
                                                           if "videoconvert" in c), {"conv": conv})
            compare_file(f"L4 {enc}", out, tap, "lossy")
            t = compare.tags(out)
            ff = t.get("ffprobe", {})
            check(f"L3 {enc} tags", ff.get("color_space") == "bt709" and ff.get("color_range") == "tv"
                  and ff.get("color_primaries") == "bt709", t)

    # --- GL (glvideoflip etc.) vs CPU timeline: orientation sanity ----------
    ok, out, tapc, res, conv = render("cpu.mkv", ["--container", "mkv", "--encoder", "x264enc",
                                                  "--pixfmt", "I420", "--props", "bitrate=50000"],
                                      gl=False)
    check("CPU render", ok, {"result": res})
    if ok:
        dec = out + ".rgba"
        compare.decode(out, W, H, dec)
        tapg = os.path.join(OUT, "l4_x264enc.mp4.tap")
        for fr in FRAMES:
            b = compare.load(dec, W, H, fr)
            s = compare.stats(ref420(tapg, fr), b)
            # Different decode/convert/scale path (the CPU timeline); a wrong
            # orientation or geometry would give a mean error far above this.
            check(f"GL vs CPU timeline frame {fr}", max(s["mean_abs"]) < 6, s)
        os.remove(dec)

    print("PASS" if not fails else "FAIL: " + ", ".join(fails))
    return 0 if not fails else 1


if __name__ == "__main__":
    sys.exit(main())
