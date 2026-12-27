#!/usr/bin/env python3
"""Draws the footage of the manual's demo project: eight little landscapes, a
picture, a piece of (quiet) music and a (quiet) stand-in for a spoken text.
Everything is computed here, nothing is taken from anywhere.

    demo_media.py FOLDER        what is there already is kept

Needs numpy, Pillow and ffmpeg.
"""
import os
import subprocess
import sys
import wave
from concurrent.futures import ProcessPoolExecutor

import numpy as np
from PIL import Image, ImageDraw, ImageFilter

W, H, FPS, SECONDS, RATE = 1920, 1080, 25, 12, 48000
Y, X = np.mgrid[0:H, 0:W].astype(np.float32)

# what the stand-in for a spoken text "says": (from, to, words)
SPOKEN = [
    (0.6, 3.4, "Good morning. We are up before the sun."),
    (3.8, 7.2, "The balloon takes off from the meadow behind the farm."),
    (7.6, 10.4, "From here you can see the whole valley."),
    (11.4, 14.6, "The wind carries us slowly towards the lake."),
    (15.0, 17.6, "Nobody says a word for a while."),
    (18.4, 21.8, "In the evening we land beside the harbour."),
    (22.4, 25.2, "What a day. We will come back in the autumn."),
]


def noise1(n, seed, start=4, octaves=7, rough=0.5):
    """A fractal line of n values, about -1..1."""
    r = np.random.default_rng(seed)
    out, a, k = np.zeros(n), 1.0, start
    for _ in range(octaves):
        p = r.uniform(-1, 1, k + 3)
        x = np.linspace(0, k, n)
        i = x.astype(int)
        f = x - i
        f = f * f * (3 - 2 * f)
        out += a * (p[i] * (1 - f) + p[i + 1] * f)
        a *= rough
        k *= 2
    return (out / np.abs(out).max()).astype(np.float32)


def noise2(w, h, seed, start=3, octaves=6):
    r = np.random.default_rng(seed)
    out, a, k = np.zeros((h, w), np.float32), 1.0, start
    for _ in range(octaves):
        p = Image.fromarray(r.uniform(0, 1, (max(2, k * h // w + 1), k + 1)).astype(np.float32))
        out += a * np.asarray(p.resize((w, h), Image.BICUBIC))
        a *= 0.5
        k *= 2
    out -= out.min()
    return out / out.max()


def rgb(c):
    return np.array([int(c[i:i + 2], 16) for i in (0, 2, 4)], np.float32)


def gradient(*stops):
    """Rows of a sky: (place 0..1, colour) ..."""
    at = np.array([s[0] for s in stops]) * H
    cols = np.array([rgb(s[1]) for s in stops])
    line = np.stack([np.interp(np.arange(H), at, cols[:, k]) for k in range(3)], 1)
    return np.repeat(line[:, None, :], W, 1).astype(np.float32)


def over(img, mask, colour):
    img += mask[..., None] * (colour - img)


def glow(img, x, y, radius, colour, strength):
    d = ((X - x) ** 2 + (Y - y) ** 2) / radius ** 2
    img += (np.exp(-d) * strength)[..., None] * colour


def disc(img, x, y, r, colour):
    over(img, np.clip(r - np.hypot(X - x, Y - y) + 0.5, 0, 1), rgb(colour))


def land(img, line, off, top, bottom, depth=420):
    """Everything under `line` (a wide ridge, seen from `off`): two colours from its edge down."""
    i = int(off)
    f = off - i
    r = line[i:i + W] * (1 - f) + line[i + 1:i + W + 1] * f
    under = Y - r[None, :]
    k = np.clip(under / depth, 0, 1)[..., None]
    over(img, np.clip(under + 0.5, 0, 1), rgb(top) * (1 - k) + rgb(bottom) * k)


def paste(img, sprite, x, y):
    """sprite: float RGBA array."""
    h, w = sprite.shape[:2]
    x, y = int(round(x)), int(round(y))
    x0, y0, x1, y1 = max(x, 0), max(y, 0), min(x + w, W), min(y + h, H)
    if x0 >= x1 or y0 >= y1:
        return
    s = sprite[y0 - y:y1 - y, x0 - x:x1 - x]
    part = img[y0:y1, x0:x1]
    part += s[..., 3:] / 255 * (s[..., :3] - part)


def drawn(w, h, draw):
    im = Image.new("RGBA", (w * 3, h * 3))
    draw(ImageDraw.Draw(im), 3)
    return np.asarray(im.resize((w, h), Image.LANCZOS), np.float32)


def ridges(seed, layers, extra=600):
    """layers: (height 0..1, swing, roughness)"""
    return [H * h + H * a * noise1(W + extra, seed + n, 5 + 2 * n, 8, r) for n, (h, a, r) in enumerate(layers)]


# --- the scenes: make() -> a function frame(t) -> float picture --------------

def sunrise():
    sky = gradient((0, "27406f"), (0.35, "8a6f95"), (0.55, "f0a272"), (0.68, "ffd9a0"), (1, "ffd9a0"))
    lines = ridges(11, [(0.60, 0.07, 0.5), (0.66, 0.06, 0.5), (0.73, 0.06, 0.52), (0.82, 0.05, 0.5), (0.92, 0.04, 0.5)])
    cols = [("c08a86", "e8b590"), ("93657a", "cf9685"), ("65496a", "9d6d74"), ("3c3150", "63485e"), ("1b1a30", "14142a")]

    def frame(t):
        img = sky.copy()
        x, y = W * 0.62, H * (0.56 - 0.012 * t)
        glow(img, x, y, 520, rgb("ffb060"), 0.45)
        glow(img, x, y, 170, rgb("fff0c0"), 0.6)
        disc(img, x, y, 52, "fff6dc")
        for n, (l, c) in enumerate(zip(lines, cols)):
            land(img, l, 5 + t * (3 + 7 * n), *c)
        return img
    return frame


def balloon_sprite(w=300, h=390):
    def draw(d, s):
        cx, r = w * s / 2, w * s * 0.48
        for k in range(180, -1, -4):       # gores of the envelope, from the middle outwards
            a = k / 180
            col = [(206, 40, 38), (244, 196, 66)][(k // 20) % 2]
            shade = 0.72 + 0.28 * (1 - a)
            d.ellipse((cx - r * a, 8 * s, cx + r * a, 8 * s + 2 * r), fill=tuple(int(c * shade) for c in col) + (255,))
        d.polygon([(cx - r * 0.86, 8 * s + 1.5 * r), (cx + r * 0.86, 8 * s + 1.5 * r), (cx + 26 * s, 322 * s), (cx - 26 * s, 322 * s)], fill=(178, 34, 34, 255))
        d.polygon([(cx - r * 0.3, 8 * s + 1.7 * r), (cx + r * 0.3, 8 * s + 1.7 * r), (cx + 9 * s, 322 * s), (cx - 9 * s, 322 * s)], fill=(236, 188, 62, 255))
        for dx in (-22, 22):
            d.line((cx + dx * s, 320 * s, cx + dx * 0.8 * s, 352 * s), fill=(60, 44, 34, 255), width=2 * s)
        d.rounded_rectangle((cx - 22 * s, 350 * s, cx + 22 * s, 382 * s), 5 * s, fill=(112, 74, 44, 255))
    return drawn(w, h, draw)


def balloon():
    sky = gradient((0, "2f77bd"), (0.5, "8fc3e6"), (0.75, "dcecf2"), (1, "dcecf2"))
    clouds = np.clip((noise2(W + 400, H, 5, 4) - 0.5) * 3.2, 0, 1) * np.clip(1.25 - np.arange(H)[:, None] / H * 1.7, 0, 1)
    lines = ridges(23, [(0.70, 0.05, 0.5), (0.77, 0.05, 0.45), (0.86, 0.05, 0.4)])
    cols = [("86a9b0", "a9c2b8"), ("6f9f62", "8fb56b"), ("3f7a3c", "2c5a2e")]
    big = balloon_sprite()
    small = np.asarray(Image.fromarray(big.astype(np.uint8)).resize((84, 109), Image.LANCZOS), np.float32)

    def frame(t):
        img = sky.copy()
        off = int(10 + t * 6)
        over(img, clouds[:, off:off + W].astype(np.float32), rgb("ffffff"))
        paste(img, small, 1420 - 9 * t, 330 - 5 * t)
        for n, (l, c) in enumerate(zip(lines, cols)):
            land(img, l, 5 + t * (4 + 8 * n), *c)
        paste(img, big, 470 + 42 * t, 330 - 16 * t + 8 * np.sin(t * 0.9))
        return img
    return frame


def water(img, level, t, dark=0.72, wave=5.0):
    """The lower part becomes a mirror of the upper one."""
    rows = np.arange(level, H)
    d = rows - level
    src = np.clip(level - 1 - (d * 0.92 + wave * np.sin(d * 0.35 - t * 5) * (0.3 + d / 260)), 0, level - 1).astype(int)
    shift = (wave * 1.4 * np.sin(d * 0.21 + t * 3.1) * (0.4 + d / 200)).astype(int)
    ref = img[src].copy()
    for k, s in enumerate(shift):
        ref[k] = np.roll(ref[k], s, 0)
    img[level:] = ref * dark + rgb("0c2038") * (1 - dark)


def harbour():
    r = np.random.default_rng(8)
    level = int(H * 0.68)
    sky = gradient((0, "070d24"), (0.45, "1a2850"), (0.68, "5a4a70"), (1, "5a4a70"))
    stars = [(r.integers(0, W), r.integers(0, int(H * 0.42)), r.uniform(70, 210)) for _ in range(260)]
    for x, y, b in stars:
        sky[y, x] += b
    city = Image.new("RGBA", (W, level))
    d = ImageDraw.Draw(city)
    lights = []
    for depth, col in ((0, (32, 38, 74)), (1, (18, 22, 48)), (2, (8, 11, 28))):
        x = -40
        while x < W:
            w = int(r.integers(60, 170))
            h = int(r.integers(90, 330) * (1.25 - depth * 0.25))
            d.rectangle((x, level - h, x + w, level), fill=col + (255,))
            for wy in range(level - h + 14, level - 12, 22):
                for wx in range(x + 10, x + w - 12, 18):
                    if r.random() < 0.34:
                        warm = [(255, 208, 120), (255, 232, 176), (160, 206, 255)][int(r.integers(0, 3))]
                        d.rectangle((wx, wy, wx + 7, wy + 10), fill=warm + (int(130 + 40 * depth),))
                        if r.random() < 0.05:
                            lights.append((wx, wy))
            x += w + int(r.integers(2, 26))
    city = np.asarray(city, np.float32)

    def frame(t):
        img = sky.copy()
        glow(img, 1430, 210, 240, rgb("8fa4d8"), 0.35)
        disc(img, 1430, 210, 46, "f2efdc")
        paste(img, city, 0, 0)
        for n, (x, y) in enumerate(lights):
            if (t * 0.7 + n * 0.37) % 3 < 1.4:
                img[y:y + 11, x:x + 8] = (18, 22, 48)
        for k in range(5):
            x = (k * 430 + t * 60) % (W + 80) - 40
            img[level - 9:level - 5, int(max(x, 0)):int(max(x, 0)) + 26] = (255, 214, 140)
        water(img, level, t, 0.62)
        return img
    return frame


def pine(h, col):
    w = int(h * 0.46)

    def draw(d, s):
        cx = w * s / 2
        d.rectangle((cx - 3 * s, h * s * 0.9, cx + 3 * s, h * s), fill=col + (255,))
        for k in range(9):
            y0, half = h * s * (k * 0.098), w * s * (0.09 + 0.051 * k)
            d.polygon([(cx, y0), (cx - half, y0 + h * s * 0.17), (cx + half, y0 + h * s * 0.17)], fill=col + (255,))
    return drawn(w, h, draw)


def forest():
    r = np.random.default_rng(4)
    sky = gradient((0, "a9c7c4"), (0.5, "dfe8dc"), (1, "eef0e0"))
    layers = []
    for n, (col, base, size) in enumerate([((150, 178, 172), 0.60, 190), ((104, 142, 134), 0.72, 270), ((56, 98, 88), 0.86, 380), ((18, 48, 42), 1.05, 560)]):
        im = np.zeros((H, W + 700, 4), np.float32)
        im[..., :3] = col
        trees = [pine(int(size * k), col) for k in (0.75, 0.9, 1.0, 1.15)]
        ground = base * H + 26 * noise1(W + 700, 40 + n, 4)
        x = -60
        while x < W + 700:
            t = trees[int(r.integers(0, 4))]
            h, w = t.shape[:2]
            y = int(ground[min(max(x + w // 2, 0), W + 699)]) - h + 24
            a, b = max(x, 0), min(x + w, W + 700)
            y0, y1 = max(y, 0), min(y + h, H)
            if a < b and y0 < y1:
                im[y0:y1, a:b, 3] = np.maximum(im[y0:y1, a:b, 3], t[y0 - y:y1 - y, a - x:b - x, 3])
            x += int(w * r.uniform(0.35, 0.8))
        im[..., 3] = np.maximum(im[..., 3], np.clip(np.arange(H)[:, None] - ground[None, :], 0, 1) * 255)
        layers.append(im)
    mist = noise2(W + 900, H, 9, 3, 5) ** 1.4

    def frame(t):
        img = sky.copy()
        glow(img, 1240, 260, 420, rgb("fff6d0"), 0.13)
        for n, im in enumerate(layers):
            o = int(10 + t * (4 + 9 * n))
            paste(img, im[:, o:o + W], 0, 0)
            m = int(20 + t * (14 + 6 * n))
            fog = mist[:, m:m + W] * np.clip((Y / H - 0.42) * 1.6, 0, 1) * (0.62 - 0.17 * n)
            over(img, fog, rgb("edf2e8"))
        return img
    return frame


def dunes():
    sky = gradient((0, "3f7fb5"), (0.4, "b8d3dc"), (0.56, "f6e3c0"), (1, "f6e3c0"))
    lines = [H * h + H * a * noise1(W + 500, s, k, 3, 0.35) for h, a, s, k in ((0.56, 0.05, 61, 4), (0.66, 0.07, 62, 3), (0.80, 0.09, 63, 3))]
    cols = [("e2b07a", "d89c62"), ("e9a55e", "b96f3a"), ("d8853f", "7d4222")]

    def frame(t):
        img = sky.copy()
        glow(img, 420, 180, 330, rgb("fff4d0"), 0.25)
        disc(img, 420, 180, 40, "fffbea")
        for n, (l, c) in enumerate(zip(lines, cols)):
            land(img, l, 5 + t * (3 + 9 * n), *c, depth=300 + 120 * n)
            o = int(5 + t * (3 + 9 * n))
            rip = np.sin((Y - l[o:o + W][None, :]) * (0.5 - 0.1 * n) + X * 0.012) * np.clip((Y - l[o:o + W][None, :]) / 60, 0, 1)
            img += rip[..., None] * 5
        return img
    return frame


def lake():
    level = int(H * 0.60)
    sky = gradient((0, "3d78b8"), (0.35, "a8d0ea"), (0.6, "f0ead8"), (1, "f0ead8"))
    clouds = np.clip((noise2(W + 300, H, 31, 5) - 0.55) * 3, 0, 1) * np.clip(1.1 - np.arange(H)[:, None] / H * 1.9, 0, 1)
    line = H * 0.36 + H * 0.17 * noise1(W + 200, 73, 5, 8, 0.52)
    snow = noise1(W + 200, 74, 60, 4) * 26 + 92
    near = H * 0.55 + H * 0.05 * noise1(W + 200, 75, 6, 7, 0.55)

    def frame(t):
        img = sky.copy()
        o = int(10 + t * 5)
        over(img, clouds[:, o:o + W].astype(np.float32), rgb("ffffff"))
        k = int(5 + t * 3)
        land(img, line, 5 + t * 3, "6d7f96", "4c6a78")
        r = line[k:k + W][None, :]
        cap = np.clip(Y - r, 0, 1) * np.clip((snow[k:k + W][None, :] - (Y - r) - (r - H * 0.25) * 0.5) / 14, 0, 1)
        over(img, cap, rgb("f4f8fc"))
        land(img, near, 5 + t * 6, "3f6b4a", "24452f")
        water(img, level, t, 0.8, 3.2)
        return img
    return frame


def snowfall():
    r = np.random.default_rng(3)
    sky = gradient((0, "6f8199"), (0.5, "b9c6d3"), (1, "dbe3ea"))
    lines = ridges(83, [(0.52, 0.10, 0.52), (0.66, 0.07, 0.5), (0.86, 0.04, 0.4)])
    cols = [("93a5b8", "c6d2dd"), ("aebccb", "dfe7ee"), ("e6edf3", "f7fafc")]
    trees = [pine(h, (52, 74, 82)) for h in (150, 200, 260)]
    place = [(int(r.integers(0, W + 200)), int(r.integers(0, 3))) for _ in range(34)]
    n = 520
    fx, fy, fs = r.uniform(0, W, n), r.uniform(0, H, n), r.uniform(1.2, 4.2, n)

    def frame(t):
        img = sky.copy()
        for l, c in zip(lines[:2], cols):
            land(img, l, 5 + t * 4, *c)
        o = int(5 + t * 14)
        for x, k in place:
            tr = trees[k]
            sx = x - t * 14
            ix = int(np.clip(sx + 5 + t * 14, 0, W + 500))
            paste(img, tr, sx, lines[2][ix] - tr.shape[0] + 14)
        land(img, lines[2], o, *cols[2])
        for x, y, s in zip((fx + t * 26 * fs / 3 + 14 * np.sin(t + fy)) % W, (fy + t * 74 * fs) % H, fs):
            a, b, q = int(x), int(y), int(np.ceil(s))
            img[b:b + q, a:a + q] = img[b:b + q, a:a + q] * 0.25 + 255 * 0.75
        return img
    return frame


def autumn():
    r = np.random.default_rng(6)
    sky = gradient((0, "7fa6c4"), (0.5, "f0dcc0"), (1, "f0dcc0"))
    layers = []
    for n, (base, size, hue) in enumerate([(0.60, 90, ((206, 150, 96), (190, 128, 84))), (0.74, 140, ((214, 120, 44), (232, 168, 60), (176, 72, 36))),
                                           (0.95, 230, ((196, 72, 28), (236, 146, 34), (150, 42, 26)))]):
        im = Image.new("RGBA", (W + 500, H))
        d = ImageDraw.Draw(im)
        ground = base * H + 30 * noise1(W + 500, 90 + n, 4)
        x = -80
        while x < W + 500:
            g = ground[min(max(x, 0), W + 499)]
            top = g - size * r.uniform(0.8, 1.2)
            d.line((x, g + 40, x, top), fill=(70, 46, 36, 255), width=max(3, size // 16))
            c = hue[int(r.integers(0, len(hue)))]
            for _ in range(70):
                a, q = r.uniform(0, 2 * np.pi), size * 0.42 * np.sqrt(r.random())
                px, py, s = x + np.cos(a) * q, top + np.sin(a) * q * 0.95, size * r.uniform(0.06, 0.15)
                k = 0.72 + 0.28 * r.random() - 0.22 * np.sin(a)
                d.ellipse((px - s, py - s, px + s, py + s), fill=tuple(int(min(255, v * k)) for v in c) + (255,))
            x += int(size * r.uniform(0.45, 0.95))
        d.polygon([(0, H)] + [(i, float(ground[i]) + 8) for i in range(0, W + 500, 8)] + [(W + 500, H)],
                  fill=[(190, 150, 96), (150, 112, 58), (92, 60, 34)][n] + (255,))
        layers.append(np.asarray(im.filter(ImageFilter.GaussianBlur(0.8)), np.float32))
    n = 90
    lx, ly, ls = r.uniform(0, W, n), r.uniform(0, H, n), r.uniform(4, 11, n)

    def frame(t):
        img = sky.copy()
        glow(img, 1500, 260, 480, rgb("fff0c8"), 0.16)
        for k, im in enumerate(layers):
            o = int(8 + t * (4 + 10 * k))
            paste(img, im[:, o:o + W], 0, 0)
        for x, y, s, i in zip((lx - t * 34 + 30 * np.sin(t * 1.3 + ly)) % W, (ly + t * 62) % H, ls, range(n)):
            a, b, q = int(x), int(y), max(2, int(s * abs(np.cos(t * 2 + i)) + 2))
            img[b:b + q, a:a + int(s)] = [(222, 120, 34), (240, 172, 52), (180, 58, 30)][i % 3]
        return img
    return frame


SCENES = {"Sunrise.mp4": sunrise, "Balloon.mp4": balloon, "Lake.mp4": lake, "Forest.mp4": forest,
          "Dunes.mp4": dunes, "Harbour.mp4": harbour, "Snow.mp4": snowfall, "Autumn.mp4": autumn}


# --- sound: all of it quiet ---------------------------------------------------

def write_wav(path, s):
    if s.ndim == 1:
        s = np.stack([s, s], 1)
    with wave.open(path, "wb") as w:
        w.setnchannels(2)
        w.setsampwidth(2)
        w.setframerate(RATE)
        w.writeframes((np.clip(s, -1, 1) * 32767).astype("<i2").tobytes())


def smooth_noise(n, seed, width):
    r = np.random.default_rng(seed).normal(0, 1, n + width)
    c = np.cumsum(r)
    s = (c[width:] - c[:-width])
    return s / np.abs(s).max()


def wind(seconds, seed):
    n = int(seconds * RATE)
    return 0.10 * smooth_noise(n, seed, 90) * (0.55 + 0.45 * np.interp(np.arange(n), np.linspace(0, n, 40), np.abs(noise1(40, seed + 1))))


def music(path, seconds=48):
    t = np.arange(int(seconds * RATE)) / RATE
    out = np.zeros_like(t)
    chords = [(220.0, 261.6, 329.6), (174.6, 220.0, 261.6), (130.8, 196.0, 329.6), (196.0, 246.9, 293.7)]
    for k in range(int(seconds / 2)):
        ch = chords[(k // 2) % 4]
        at, dur = k * 2.0, 2.6
        i, j = int(at * RATE), min(int((at + dur) * RATE), len(t))
        x = t[i:j] - at
        for f in ch:
            out[i:j] += np.sin(2 * np.pi * f * x) * np.minimum(x / 0.3, 1) * np.exp(-x * 1.1)
        for q in range(4):
            a = int((at + q * 0.5) * RATE)
            b = min(a + int(0.45 * RATE), len(t))
            y = t[a:b] - t[a] if a < len(t) else t[:0]
            if len(y):
                out[a:b] += 0.8 * np.sin(2 * np.pi * ch[q % 3] * 2 * y) * np.exp(-y * 7)
    write_wav(path, 0.16 * out / np.abs(out).max())


def spoken(path):
    """No words: a hum with the rhythm of speech, for the waveform."""
    n = int(26 * RATE)
    t = np.arange(n) / RATE
    env = np.zeros(n)
    r = np.random.default_rng(12)
    for a, b, text in SPOKEN:
        words = text.split()
        x = a
        for w in words:
            d = (b - a) * len(w) / (sum(map(len, words)) + 1)
            i, j = int(x * RATE), int((x + d * 0.86) * RATE)
            env[i:j] = np.sin(np.linspace(0, np.pi, j - i)) ** 0.6 * r.uniform(0.55, 1)
            x += d
    s = np.sin(2 * np.pi * 130 * t + 2 * np.sin(2 * np.pi * 3 * t)) + 0.5 * np.sin(2 * np.pi * 520 * t) + 0.35 * smooth_noise(n, 13, 8)
    write_wav(path, 0.16 * env * s / 1.8)


# --- files --------------------------------------------------------------------

def make_scene(job):
    name, folder = job
    path = os.path.join(folder, name)
    tmp = path + ".part.mp4"
    seed = list(SCENES).index(name)
    write_wav(path + ".wav", wind(SECONDS, 100 + seed))
    p = subprocess.Popen(["ffmpeg", "-v", "error", "-y", "-f", "rawvideo", "-pix_fmt", "rgb24", "-s", f"{W}x{H}", "-r", str(FPS), "-i", "-", "-i", path + ".wav",
                          "-vf", "scale=out_color_matrix=bt709:out_range=tv", "-c:v", "libx264", "-preset", "veryfast", "-crf", "19", "-pix_fmt", "yuv420p", "-g", "25",
                          "-color_primaries", "bt709", "-color_trc", "bt709", "-colorspace", "bt709",
                          "-c:a", "aac", "-b:a", "128k", "-shortest", tmp], stdin=subprocess.PIPE)
    frame = SCENES[name]()
    grain = np.random.default_rng(1).normal(0, 1.6, (H, W, 1)).astype(np.float32)      # against banding
    for n in range(SECONDS * FPS):
        img = np.clip(frame(n / FPS) + grain, 0, 255).astype(np.uint8)
        p.stdin.write(img.tobytes())
    p.stdin.close()
    if p.wait() != 0:
        raise RuntimeError("ffmpeg failed for " + name)
    os.remove(path + ".wav")
    os.replace(tmp, path)
    return name


def logo(path):
    def draw(d, s):
        d.ellipse((10 * s, 10 * s, 190 * s, 190 * s), fill=(255, 255, 255, 235))
        d.ellipse((24 * s, 24 * s, 176 * s, 176 * s), fill=(28, 92, 140, 255))
        d.polygon([(40 * s, 140 * s), (84 * s, 66 * s), (108 * s, 104 * s), (126 * s, 80 * s), (162 * s, 140 * s)], fill=(255, 255, 255, 255))
    Image.fromarray(drawn(200, 200, draw).astype(np.uint8)).save(path)


def make(folder, workers=6):
    os.makedirs(folder, exist_ok=True)
    todo = [(n, folder) for n in SCENES if not os.path.exists(os.path.join(folder, n))]
    if todo:
        os.environ["OPENBLAS_NUM_THREADS"] = "1"
        with ProcessPoolExecutor(workers) as ex:
            for name in ex.map(make_scene, todo):
                print("made", name, flush=True)
    for name, f in (("Music.wav", music), ("Narration.wav", spoken), ("Logo.png", logo)):
        if not os.path.exists(os.path.join(folder, name)):
            f(os.path.join(folder, name))


if __name__ == "__main__":
    make(sys.argv[1])
