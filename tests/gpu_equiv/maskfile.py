"""Object mask files (src/core/gl/gstobjectmask.h) for the tests: write and read."""
import struct
import zlib


def write(path, picture, frames, gap=40000, name="test"):
    """frames: [(us, (x, y, w, h), mw, mh, bytes, seen)] - bytes = mw * mh of them"""
    nm = name.encode()
    at = 8 + 24 + 64 * len(frames) + len(nm)
    table, data = b"", b""
    for us, (x, y, w, h), mw, mh, raw, seen in frames:
        z = zlib.compress(raw, 1)
        table += struct.pack("<q4d4IQ", us, x, y, w, h, mw, mh, len(z), int(seen), at + len(data))
        data += z
    with open(path, "wb") as f:
        f.write(b"GCSMASK1" + struct.pack("<4Iq", picture[0], picture[1], len(frames), len(nm), gap) + table + nm + data)
    return path


def read(path):
    """-> {picture, gap, name, frames: [(us, (x, y, w, h), mw, mh, bytes, seen)]}"""
    d = open(path, "rb").read()
    assert d[:8] == b"GCSMASK1", path
    w, h, n, nl, gap = struct.unpack_from("<4Iq", d, 8)
    out = []
    for i in range(n):
        us, x, y, cw, ch, mw, mh, ln, seen, off = struct.unpack_from("<q4d4IQ", d, 32 + 64 * i)
        out.append((us, (x, y, cw, ch), mw, mh, zlib.decompress(d[off:off + ln]), seen))
    return {"picture": (w, h), "gap": gap, "name": d[32 + 64 * n:32 + 64 * n + nl].decode(), "frames": out}


def disc(n, cx=0.5, cy=0.5, r=0.3, edge=1.5):
    """n x n: a disc with a soft edge of `edge` texels"""
    out = bytearray(n * n)
    for y in range(n):
        for x in range(n):
            d = ((x + 0.5 - cx * n) ** 2 + (y + 0.5 - cy * n) ** 2) ** 0.5
            out[y * n + x] = int(max(0.0, min(1.0, (r * n - d) / edge + 0.5)) * 255 + 0.5)
    return bytes(out)
