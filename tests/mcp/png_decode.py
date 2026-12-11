#!/usr/bin/env python3
"""Image decoding for the MCP preview tests (stdlib only).

decode_png(bytes)  -> (w, h, rgb bytes)   8-bit RGB / RGBA, not interlaced
decode_jpeg(bytes) -> (w, h, rgb bytes)   through `ffmpeg` (the tests already
                                          need it for their media)
mean_rgb(rgb)      -> (r, g, b) floats
"""
import struct
import subprocess
import zlib


def decode_png(data):
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError("not a PNG")
    pos = 8
    idat = b""
    w = h = depth = ctype = interlace = None
    while pos < len(data):
        n, typ = struct.unpack(">I4s", data[pos:pos + 8])
        body = data[pos + 8:pos + 8 + n]
        pos += 12 + n
        if typ == b"IHDR":
            w, h, depth, ctype, _c, _f, interlace = struct.unpack(">IIBBBBB", body)
        elif typ == b"IDAT":
            idat += body
        elif typ == b"IEND":
            break
    if depth != 8 or ctype not in (2, 6) or interlace != 0:
        raise ValueError(f"unsupported PNG (depth {depth}, color type {ctype}, interlace {interlace})")
    bpp = 3 if ctype == 2 else 4
    raw = zlib.decompress(idat)
    stride = w * bpp
    out = bytearray()
    prev = bytearray(stride)
    p = 0
    for _y in range(h):
        f = raw[p]
        line = bytearray(raw[p + 1:p + 1 + stride])
        p += 1 + stride
        if f == 1:
            for i in range(bpp, stride):
                line[i] = (line[i] + line[i - bpp]) & 255
        elif f == 2:
            for i in range(stride):
                line[i] = (line[i] + prev[i]) & 255
        elif f == 3:
            for i in range(stride):
                a = line[i - bpp] if i >= bpp else 0
                line[i] = (line[i] + ((a + prev[i]) >> 1)) & 255
        elif f == 4:
            for i in range(stride):
                a = line[i - bpp] if i >= bpp else 0
                b = prev[i]
                c = prev[i - bpp] if i >= bpp else 0
                pa, pb, pc = abs(b - c), abs(a - c), abs(a + b - 2 * c)
                pr = a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)
                line[i] = (line[i] + pr) & 255
        elif f != 0:
            raise ValueError(f"bad PNG filter {f}")
        prev = line
        if bpp == 3:
            out += line
        else:
            for x in range(w):
                out += line[x * 4:x * 4 + 3]
    return w, h, bytes(out)


def decode_jpeg(data):
    if data[:2] != b"\xff\xd8":
        raise ValueError("not a JPEG")
    # size from the SOF marker
    pos = 2
    w = h = None
    while pos + 4 <= len(data):
        if data[pos] != 0xFF:
            pos += 1
            continue
        m = data[pos + 1]
        if m in (0xC0, 0xC1, 0xC2):
            h, w = struct.unpack(">HH", data[pos + 5:pos + 9])
            break
        pos += 2 + struct.unpack(">H", data[pos + 2:pos + 4])[0]
    if not w:
        raise ValueError("no JPEG SOF")
    r = subprocess.run(["ffmpeg", "-v", "error", "-f", "image2pipe", "-c:v", "mjpeg", "-i", "-", "-f", "rawvideo",
                        "-pix_fmt", "rgb24", "-"], input=data, capture_output=True, check=True)
    if len(r.stdout) != w * h * 3:
        raise ValueError("ffmpeg JPEG decode size mismatch")
    return w, h, r.stdout


def decode(data):
    return decode_png(data) if data[:4] == b"\x89PNG" else decode_jpeg(data)


def mean_rgb(rgb, step=3):
    n = len(rgb) // 3
    sr = sg = sb = 0
    for i in range(0, n, step):
        sr += rgb[i * 3]
        sg += rgb[i * 3 + 1]
        sb += rgb[i * 3 + 2]
    m = (n + step - 1) // step
    return sr / m, sg / m, sb / m
