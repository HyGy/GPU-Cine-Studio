#!/usr/bin/env python3
"""Makes src/images/effects/<effect type>.png: the small pictures on the cards of the
Effects panel. One drawn landscape (nobody's photo), changed the way the effect does it.
Run it after adding an effect, and add its picture to src/resources.qrc.

  scripts/make-effect-pictures.py     needs python3-pil, python3-numpy
"""
import math
import os

import numpy as np
from PIL import Image, ImageChops, ImageDraw, ImageEnhance, ImageFilter

OUT = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "src", "images", "effects")
W, H, S = 192, 108, 4           # drawn S times larger
BACK = (30, 30, 32)


def big(size=(W, H), colour=(0, 0, 0, 0)):
    im = Image.new("RGBA", (size[0] * S, size[1] * S), colour)
    return im, ImageDraw.Draw(im)


def small(im):
    return im.resize((im.width // S, im.height // S), Image.LANCZOS)


def pts(*p):
    return [(x * S, y * S) for x, y in p]


def ridge(d, base, waves, colour):
    line = [(x, base + sum(a * math.sin(x / w + p) for a, w, p in waves)) for x in range(-2, W + 3)]
    d.polygon(pts(*line, (W + 2, H + 2), (-2, H + 2)), fill=colour)


def balloon():
    """on nothing, for the chroma key too"""
    im, d = big()
    d.polygon(pts((124, 46), (152, 46), (142, 62), (134, 62)), fill=(196, 62, 48))
    d.ellipse(pts((119, 12), (157, 52)), fill=(214, 72, 54))
    d.ellipse(pts((130, 12), (146, 52)), fill=(244, 200, 92))
    d.line(pts((134, 61), (135, 68)), fill=(70, 50, 40), width=S)
    d.line(pts((142, 61), (141, 68)), fill=(70, 50, 40), width=S)
    d.rectangle(pts((133.5, 67), (142.5, 73)), fill=(112, 74, 44))
    return small(im)


def scene():
    y = np.linspace(0, 1, H)[:, None, None]
    sky = np.array([88, 138, 184]) * (1 - y) + np.array([232, 206, 172]) * y
    im = Image.fromarray(np.broadcast_to(sky, (H, W, 3)).astype(np.uint8)).convert("RGBA")
    top, d = big()
    d.ellipse(pts((30, 20), (50, 40)), fill=(255, 246, 214))
    ridge(d, 62, ((9, 17, 0.4), (4, 7, 1)), (112, 126, 146))
    ridge(d, 76, ((6, 24, 2.2), (2, 9, 0)), (84, 118, 92))
    ridge(d, 91, ((4, 31, 0.2),), (58, 92, 56))
    for x, y0, h in ((14, 96, 24), (25, 99, 18), (172, 98, 22)):
        d.polygon(pts((x, y0 - h), (x + h * 0.3, y0), (x - h * 0.3, y0)), fill=(32, 60, 42))
    d.rectangle(pts((72, 80), (92, 93)), fill=(226, 218, 200))
    d.polygon(pts((69, 81), (82, 71), (95, 81)), fill=(160, 74, 56))
    d.rectangle(pts((79, 85), (84, 93)), fill=(90, 66, 50))
    im.alpha_composite(small(top))
    im.alpha_composite(balloon())
    return im.convert("RGB")


def array(im):
    return np.asarray(im).astype(float) / 255


def image(a):
    return Image.fromarray((np.clip(a, 0, 1) * 255 + 0.5).astype(np.uint8))


def half(a, b):
    """before at the left, after at the right"""
    im = a.copy()
    im.paste(b.crop((W // 2, 0, W, H)), (W // 2, 0))
    return im


def over(im, draw):
    top, d = big()
    draw(d)
    im = im.convert("RGBA")
    im.alpha_composite(small(top))
    return im.convert("RGB")


def frame(d, x0, y0, x1, y1, colour=(255, 255, 255, 230), width=1.5):
    d.rectangle(pts((x0, y0), (x1, y1)), outline=colour, width=int(width * S))


def lut(im):
    a = array(im)
    grey = a.mean(axis=2, keepdims=True)
    looks = (a, a * [1.12, 0.98, 0.72] + [0.05, 0.02, 0], (grey * 0.45 + a * 0.55) * [0.82, 1.02, 1.12], grey * [1.0, 0.98, 0.94])
    n = W // 4
    return image(np.concatenate([looks[i][:, i * n:(i + 1) * n] for i in range(4)], axis=1))


def curves(im):
    a = array(im)
    f = lambda v: v + 0.11 * np.sin((v - 0.5) * 2 * math.pi)  # noqa: E731
    line = [(16 + i * 1.6, 100 - 92 * f(i / 100)) for i in range(101)]

    def draw(d):
        for i in (1, 2, 3):
            d.line(pts((W * i / 4, 0), (W * i / 4, H)), fill=(255, 255, 255, 60), width=S)
            d.line(pts((0, H * i / 4), (W, H * i / 4)), fill=(255, 255, 255, 60), width=S)
        d.line(pts(*line), fill=(255, 255, 255, 255), width=3 * S, joint="curve")
        for i in (25, 75):
            x, y = line[i]
            d.ellipse(pts((x - 5, y - 5), (x + 5, y + 5)), fill=(90, 158, 255, 255), outline=(255, 255, 255, 255), width=S)
    return over(image(f(a) * 0.8), draw)


def logo(im):
    def draw(d):
        d.rounded_rectangle(pts((12, 12), (76, 46)), radius=6 * S, fill=(250, 250, 250, 235))
        star = [(29 + r * math.sin(i * math.pi / 5), 29.5 - r * math.cos(i * math.pi / 5)) for i in range(10) for r in ((11, 4.8)[i % 2],)]
        d.polygon(pts(*star), fill=(90, 158, 255, 255))
        d.rectangle(pts((46, 22), (69, 26)), fill=(60, 60, 64, 255))
        d.rectangle(pts((46, 32), (62, 35)), fill=(150, 150, 154, 255))
    return over(im, draw)


def key():
    y, x = np.mgrid[0:H, 0:W]
    a = np.where(((x // 12 + y // 12) % 2)[..., None] > 0, 0.62, 0.42) * np.ones(3)
    a[:, :W // 2] = np.array([44, 178, 76]) / 255
    im = image(a).convert("RGBA")
    b = balloon().resize((W * 3 // 2, H * 3 // 2), Image.LANCZOS)
    im.alpha_composite(b, (0, 0), (111, 10, 111 + W - 15, 10 + H))
    return im.convert("RGB")


def position(im):
    out = Image.new("RGB", (W, H), BACK)
    out.paste(im.resize((116, 65), Image.LANCZOS), (64, 32))

    def draw(d):
        frame(d, 10, 8, 126, 73, (255, 255, 255, 90), 1)
        frame(d, 64, 32, 179, 96)
        for cx, cy in ((64, 32), (179, 32), (64, 96), (179, 96)):
            d.rectangle(pts((cx - 3, cy - 3), (cx + 3, cy + 3)), fill=(90, 158, 255, 255))
    return over(out, draw)


def fade(im):
    x = np.linspace(0, 1, W)[None, :, None]
    return image(array(im) * np.clip(np.minimum(x, 1 - x) * 3.2, 0, 1))


def sharpen(im):
    soft = im.filter(ImageFilter.GaussianBlur(1.0))
    return half(soft, im.filter(ImageFilter.UnsharpMask(2, 170, 0)))


def glow(im):
    a = array(im)
    light = image(a * (a.max(axis=2, keepdims=True) > 0.8))
    wide = ImageChops.add(light.filter(ImageFilter.GaussianBlur(5)), light.filter(ImageFilter.GaussianBlur(14)))
    return ImageChops.screen(im, wide)


def vignette(im):
    y, x = np.mgrid[-1:1:H * 1j, -1:1:W * 1j]
    return image(array(im) * np.clip(1.45 - np.hypot(x, y) * 1.05, 0.05, 1)[..., None])


def grain(im):
    noise = np.random.default_rng(1).normal(0, 0.13, (H, W, 1))
    return image(array(im) * 0.95 + noise)


def crop(im):
    dark = image(array(im) * 0.22)
    dark.paste(im.crop((44, 8, 172, 80)), (44, 8))
    return over(dark, lambda d: frame(d, 44, 8, 172, 80))


def flip(im):
    def draw(d):
        for y in range(2, H, 12):
            d.line(pts((W / 2, y), (W / 2, y + 6)), fill=(255, 255, 255, 255), width=int(1.5 * S))
        for s in (-1, 1):
            d.polygon(pts((W / 2 + 6 * s, 14), (W / 2 + 6 * s, 30), (W / 2 + 17 * s, 22)), fill=(255, 255, 255, 235))
    out = im.copy()
    out.paste(im.transpose(Image.FLIP_LEFT_RIGHT).crop((0, 0, W // 2, H)), (0, 0))
    return over(out, draw)


def rotate(im):
    b = im.resize((W * S * 2 // 3, H * S * 2 // 3), Image.LANCZOS).convert("RGBA").rotate(14, Image.BICUBIC, expand=True)
    out, _ = big(colour=BACK + (255,))
    out.paste(b, ((out.width - b.width) // 2, (out.height - b.height) // 2), b)
    return small(out).convert("RGB")


def clean_voice():
    """noise at the left, only the words are left at the right"""
    im, d = big(colour=(*BACK, 255))
    noise = np.random.default_rng(4)
    for i in range(33):
        x = 10 + i * 5.2
        word = 34 * abs(math.sin(i * 0.62)) * (0.35 + 0.65 * abs(math.sin(i * 0.21 + 1)))
        if x < W / 2:
            r = 14 + 22 * noise.random()
            d.line(pts((x, H / 2 - r), (x, H / 2 + r)), fill=(128, 132, 138), width=int(2.6 * S))
        d.line(pts((x, H / 2 - max(1.5, word)), (x, H / 2 + max(1.5, word))), fill=(90, 200, 140), width=int(2.6 * S))
    d.line(pts((W / 2, 0), (W / 2, H)), fill=(255, 255, 255), width=S)
    return small(im).convert("RGB")


def volume():
    def draw(d):
        c = (126, 200, 150, 255)
        d.polygon(pts((62, 44), (76, 44), (94, 28), (94, 80), (76, 64), (62, 64)), fill=c)
        for r in (14, 25, 36):
            d.arc(pts((96 - r, 54 - r), (96 + r, 54 + r)), -42, 42, fill=c, width=4 * S)
    return over(Image.new("RGB", (W, H), (34, 48, 42)), draw)


def main():
    im = scene()
    a = array(im)
    y = a.mean(axis=2, keepdims=True)
    pictures = {
        "colorbalance": half(im, image((y + (a - y) * 2.1) * [1.08, 0.98, 0.9])),
        "gamma": half(im, image(a ** 0.5)),
        "lut3d": lut(im),
        "brightness": half(im, image(a + 0.2)),
        "contrast": half(im, ImageEnhance.Contrast(im).enhance(1.9)),
        "curves": curves(im),
        "imageoverlay": logo(im),
        "colorkey": key(),
        "transform": position(im),
        "fade": fade(im),
        "blur": im.filter(ImageFilter.GaussianBlur(4)),
        "mosaic": im.resize((W // 12, H // 12), Image.BOX).resize((W, H), Image.NEAREST),
        "sharpen": sharpen(im),
        "glow": glow(im),
        "vignette": vignette(im),
        "grain": grain(im),
        "crop": crop(im),
        "flip": flip(im),
        "rotate": rotate(im),
        "volume": volume(),
        "cleanvoice": clean_voice(),
    }
    os.makedirs(OUT, exist_ok=True)
    for name, p in pictures.items():
        p.save(os.path.join(OUT, name + ".png"), optimize=True)


if __name__ == "__main__":
    main()
