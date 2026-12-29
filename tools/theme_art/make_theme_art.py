"""Draws the pictures of the Pride, MiMi and Yoru themes (samples/trainer/theme_decor.hpp): python make_theme_art.py <images>/themes

Everything is drawn here from shapes and noise; no picture is taken from anywhere. The overlay keeps at most 384 pixels a
side. Shapes are white so the menu can tint them; the panel backgrounds have their own colours."""
import math
import os
import sys

import numpy as np
from PIL import Image, ImageDraw, ImageFilter

OUT = sys.argv[1]
os.makedirs(OUT, exist_ok=True)
S = 128
K = 8  # drawn this much larger, then scaled down


def save(im, name):
    im.save(os.path.join(OUT, name + ".png"), optimize=True)


def shape(draw_fn, name, size=S, glow=0.0):
    big = Image.new("L", (size * K, size * K), 0)
    draw_fn(ImageDraw.Draw(big), size * K)
    a = big.resize((size, size), Image.LANCZOS)
    if glow:
        g = a.filter(ImageFilter.GaussianBlur(size * 0.07))
        a = Image.fromarray(np.maximum(np.asarray(a), (np.asarray(g) * glow).astype(np.uint8)))
    white = Image.new("L", (size, size), 255)
    save(Image.merge("RGBA", (white, white, white, a)), name)


def heart(d, n):
    pts = []
    for i in range(400):
        t = i / 400 * 2 * math.pi
        x = 16 * math.sin(t) ** 3
        y = 13 * math.cos(t) - 5 * math.cos(2 * t) - 2 * math.cos(3 * t) - math.cos(4 * t)
        pts.append((n * (0.5 + x / 46), n * (0.48 - y / 46)))
    d.polygon(pts, fill=255)


def sparkle(d, n):
    pts = []
    for i in range(400):
        t = i / 400 * 2 * math.pi
        c, s = math.cos(t), math.sin(t)
        pts.append((n * (0.5 + 0.42 * math.copysign(abs(c) ** 3, c)), n * (0.5 + 0.42 * math.copysign(abs(s) ** 3, s))))
    d.polygon(pts, fill=255)


def paw(d, n):
    def e(cx, cy, rx, ry):
        d.ellipse((n * (cx - rx), n * (cy - ry), n * (cx + rx), n * (cy + ry)), fill=255)
    e(0.50, 0.66, 0.20, 0.155)
    e(0.39, 0.72, 0.10, 0.10)
    e(0.61, 0.72, 0.10, 0.10)
    e(0.22, 0.46, 0.082, 0.112)
    e(0.40, 0.29, 0.086, 0.122)
    e(0.60, 0.29, 0.086, 0.122)
    e(0.78, 0.46, 0.082, 0.112)


def petal(d, n):
    pts = []
    for i in range(201):  # a cherry petal: round, a notch at the tip
        u = i / 200
        pts.append((0.5 - 0.27 * math.sin(math.pi * u) ** 0.8, 0.88 - 0.74 * u))
    pts.append((0.5, 0.25))
    for i in range(201):
        u = 1 - i / 200
        pts.append((0.5 + 0.27 * math.sin(math.pi * u) ** 0.8, 0.88 - 0.74 * u))
    a = math.radians(35)
    d.polygon([(n * (0.5 + (x - 0.5) * math.cos(a) - (y - 0.5) * math.sin(a)),
                n * (0.5 + (x - 0.5) * math.sin(a) + (y - 0.5) * math.cos(a))) for x, y in pts], fill=255)


shape(heart, "heart", glow=0.55)
shape(sparkle, "sparkle", glow=0.75)
shape(paw, "paw")
shape(petal, "petal")

def kiss(d, n):
    """Lips, as lipstick leaves them: two bows above, one below, the line between them open."""
    up, low = [], []
    for i in range(201):
        u = i / 200
        s = 2 * u - 1
        top = 0.46 - 0.21 * (1 - s * s) ** 0.8 + 0.075 * math.exp(-(s / 0.16) ** 2)
        up.append((0.06 + 0.88 * u, top))
        low.append((0.06 + 0.88 * u, 0.48 + 0.31 * (1 - s * s) ** 0.75))
    mid = [(0.06 + 0.88 * i / 200, 0.475 + 0.035 * math.sin(i / 200 * 2 * math.pi) * (1 if i < 100 else -1)) for i in range(201)]
    d.polygon([(x * n, y * n) for x, y in up + mid[::-1]], fill=255)
    d.polygon([(x * n, y * n) for x, y in [(x, y + 0.035) for x, y in mid] + low[::-1]], fill=255)
    for k in range(9):  # the fine lines of the skin
        x = 0.2 + 0.6 * k / 8
        d.line((x * n, 0.56 * n, (0.5 + (x - 0.5) * 1.12) * n, 0.74 * n), fill=70, width=max(1, n // 110))
        d.line((x * n, 0.42 * n, (0.5 + (x - 0.5) * 1.12) * n, 0.30 * n), fill=70, width=max(1, n // 110))


def search(d, n):
    w = int(n * 0.115)
    d.ellipse((0.10 * n, 0.10 * n, 0.68 * n, 0.68 * n), outline=255, width=w)
    d.line((0.62 * n, 0.62 * n, 0.86 * n, 0.86 * n), fill=255, width=w)
    r = w / 2
    d.ellipse((0.86 * n - r, 0.86 * n - r, 0.86 * n + r, 0.86 * n + r), fill=255)


shape(kiss, "kiss")
shape(search, "search", 64)
rng = np.random.default_rng(7)


def noise(w, h, cells):
    """Smooth noise 0..1: a few octaves of a small random grid scaled up."""
    out = np.zeros((h, w))
    amp, total = 1.0, 0.0
    for o in range(4):
        c = cells * 2 ** o
        g = Image.fromarray((rng.random((max(2, int(c * h / w)), c)) * 255).astype(np.uint8))
        out += amp * np.asarray(g.resize((w, h), Image.BICUBIC), dtype=float) / 255
        total += amp
        amp *= 0.5
    out /= total
    return (out - out.min()) / (out.max() - out.min())


# a soft round light
yy, xx = np.mgrid[0:S, 0:S]
rad = np.hypot(xx - S / 2 + 0.5, yy - S / 2 + 0.5) / (S / 2)
glow_a = (np.clip(1 - rad, 0, 1) ** 2 * 255).astype(np.uint8)
save(Image.fromarray(np.dstack([np.full((S, S, 3), 255, np.uint8), glow_a])), "glow")

# Yoru's sun: a disc painted with a dry brush
N = 256
yy, xx = np.mgrid[0:N, 0:N]
ang, dist = np.arctan2(yy - N / 2, xx - N / 2), np.hypot(xx - N / 2, yy - N / 2) / (N / 2)
edge = 0.93 + 0.03 * noise(N, N, 24)
grain = noise(N, N, 14)
streak = np.asarray(Image.fromarray((rng.random((N, 6)) * 255).astype(np.uint8)).resize((N, N), Image.BICUBIC), float) / 255
a = np.clip((edge - dist) * 40, 0, 1) * np.clip(0.86 + 0.4 * grain - 0.22 * (streak > 0.78), 0, 1)
save(Image.fromarray(np.dstack([np.full((N, N, 3), 255, np.uint8), (a * 255).astype(np.uint8)])), "sun")

# an ink stroke, left to right: full where the row's text is, rough edges, dry bristles at its very end
W, H = 384, 56
yy, xx = np.mgrid[0:H, 0:W]
u, v = xx / W, (yy + 0.5 - H / 2) / (H / 2)


def rough(cells):
    return np.asarray(Image.fromarray((rng.random((1, cells)) * 255).astype(np.uint8)).resize((W, 1), Image.BICUBIC), float) / 255


up, down = 0.95 - 0.10 * rough(26) - 0.04 * rough(90), 0.95 - 0.10 * rough(22) - 0.04 * rough(90)
bristle = np.asarray(Image.fromarray((rng.random((18, 3)) * 255).astype(np.uint8)).resize((W, H), Image.BICUBIC), float) / 255
right = 0.982 + 0.018 * bristle  # each bristle lifts at its own place
left = 0.004 + 0.016 * np.abs(v) ** 2 + 0.008 * bristle
a = np.clip((np.where(v < 0, up, down) - np.abs(v)) * 12, 0, 1) * np.clip((right - u) * 130, 0, 1) * np.clip((u - left) * 160, 0, 1)
save(Image.fromarray(np.dstack([np.full((H, W, 3), 255, np.uint8), (a * 255).astype(np.uint8)])), "brush")


def wash(name, stops, strength, extra=None, w=272, h=384):
    """A watercolour panel: each colour where its own noise is high, over nothing (the menu's glass is under it)."""
    col, al = np.zeros((h, w, 3)), np.zeros((h, w))
    yy, xx = np.mgrid[0:h, 0:w]
    for (r, g, b), (cx, cy, size) in stops:
        d = np.hypot((xx / w - cx), (yy / h - cy) * 1.3) / size
        m = np.clip(1 - d, 0, 1) ** 1.3 * (0.55 + 0.6 * noise(w, h, 4))
        m = np.clip(m, 0, 1)[..., None]
        col = col * (1 - m) + np.array([r, g, b]) * m
        al = al * (1 - m[..., 0]) + m[..., 0]
    safe = np.maximum(al, 1e-3)[..., None]
    rgb = np.clip(col / safe, 0, 255)
    al = al * strength
    if extra is not None:
        rgb, al = extra(rgb, al, xx / w, yy / h, w, h)
    save(Image.fromarray(np.dstack([rgb, np.clip(al, 0, 1) * 255]).astype(np.uint8)), name)


PINK, PURPLE, BLUE, PEACH = (255, 150, 205), (184, 140, 255), (130, 200, 255), (255, 200, 170)
wash("pride_bg", [(PINK, (0.05, 0.25, 0.75)), (BLUE, (1.0, 0.45, 0.80)), (PURPLE, (0.35, 0.95, 0.80)), (PEACH, (0.85, 0.05, 0.5))], 0.62)
wash("night_bg", [((226, 70, 160), (0.0, 0.25, 0.80)), ((52, 110, 220), (1.0, 0.5, 0.85)), ((120, 60, 220), (0.35, 1.0, 0.85))], 0.50)
wash("mimi_bg", [((255, 196, 120), (0.95, 0.15, 0.80)), ((255, 170, 150), (0.0, 0.50, 0.75)), ((214, 160, 112), (0.7, 1.0, 0.80))], 0.55)


def hills(rgb, al, u, v, w, h):
    """Yoru: far hills in thinned ink along the bottom, one behind the other."""
    for base, dark, k in ((0.70, 0.10, 3), (0.79, 0.15, 5), (0.89, 0.20, 4)):
        ridge = base - 0.13 * np.asarray(Image.fromarray((rng.random((1, k + 3)) * 255).astype(np.uint8)).resize((w, 1), Image.BICUBIC), float) / 255
        m = np.clip((v - ridge) * h / 1.6, 0, 1) * np.clip(1 - (v - ridge) * 3.6, 0.15, 1) * dark
        rgb = rgb * (al / np.maximum(al + m, 1e-3))[..., None] + np.array([26, 26, 34]) * (m / np.maximum(al + m, 1e-3))[..., None]
        al = al + m
    return rgb, al


wash("yoru_bg", [((150, 150, 162), (0.0, 0.30, 0.55)), ((214, 60, 72), (0.95, 0.20, 0.40))], 0.20, hills)
# the same for the window with the mouse, which is wider than it is tall
wash("pride_bg_wide", [(PINK, (0.05, 0.25, 0.75)), (BLUE, (1.0, 0.45, 0.80)), (PURPLE, (0.35, 0.95, 0.80)), (PEACH, (0.85, 0.05, 0.5))], 0.62, w=384, h=248)
wash("night_bg_wide", [((226, 70, 160), (0.0, 0.25, 0.80)), ((52, 110, 220), (1.0, 0.5, 0.85)), ((120, 60, 220), (0.35, 1.0, 0.85))], 0.50, w=384, h=248)
wash("mimi_bg_wide", [((255, 196, 120), (0.95, 0.15, 0.80)), ((255, 170, 150), (0.0, 0.50, 0.75)), ((214, 160, 112), (0.7, 1.0, 0.80))], 0.55, w=384, h=248)
wash("yoru_bg_wide", [((150, 150, 162), (0.0, 0.30, 0.55)), ((214, 60, 72), (0.95, 0.20, 0.40))], 0.20, hills, w=384, h=248)
print(sorted(os.listdir(OUT)))
