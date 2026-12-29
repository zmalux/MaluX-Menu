"""Draws the scene behind the menu's name for every theme: python make_banners.py <images>/themes

Each is 1152 x 173, saved as three tiles of 384 (the overlay's largest picture side), <theme>_banner_0..2.png, with the menu's
rounded top corners cut out. With --wide: 2304 x 173 for the window with the mouse, six tiles <theme>_wide_0..5.png.
 Everything is drawn here; no picture is taken from anywhere."""
import math
import os
import sys

import numpy as np
from PIL import Image, ImageChops, ImageDraw, ImageFilter

OUT = sys.argv[1]
os.makedirs(OUT, exist_ok=True)
WIDE = "--wide" in sys.argv
W, H = 4608 if WIDE else 2304, 346  # drawn at twice the size
REACH = 2304  # what the branches are measured by, however wide the picture
YY, XX = np.mgrid[0:H, 0:W].astype(float)
U, V = XX / W, YY / H
rng = np.random.default_rng(21)


def lerp(stops, t):
    pos = [p for p, _ in stops]
    return np.stack([np.interp(t, pos, [c[i] for _, c in stops]) for i in range(3)], -1)


def noise(cx, cy, octaves=4):
    out, amp, total = np.zeros((H, W)), 1.0, 0.0
    for o in range(octaves):
        g = Image.fromarray((rng.random((max(2, cy * 2 ** o), cx * 2 ** o)) * 255).astype(np.uint8))
        out += amp * np.asarray(g.resize((W, H), Image.BICUBIC), float) / 255
        total += amp
        amp *= 0.5
    out /= total
    return (out - out.min()) / (out.max() - out.min())


def over(rgb, color, a):
    a = np.clip(a, 0, 1)[..., None]
    return rgb * (1 - a) + np.asarray(color, float) * a


def add(rgb, color, a):
    """Light: brightens towards white, never past it."""
    return 255 - (255 - rgb) * (1 - np.clip(a, 0, 1)[..., None] * np.asarray(color, float) / 255)


def drawn(fn, blur=0.0):
    im = Image.new("L", (W, H), 0)
    fn(ImageDraw.Draw(im))
    if blur:
        im = im.filter(ImageFilter.GaussianBlur(blur))
    return np.asarray(im, float) / 255


def disc(cx, cy, r, soft=1.5):
    return np.clip((r - np.hypot(XX - cx, YY - cy)) / soft + 0.5, 0, 1)


def halo(cx, cy, r, power=2.0):
    return np.clip(1 - np.hypot(XX - cx, YY - cy) / r, 0, 1) ** power


def curve(base, amp, waves, phase):
    x = U[0]
    return H * (base + amp * (0.6 * np.sin(x * waves * 6.283 + phase) + 0.4 * np.sin(x * waves * 2.3 * 6.283 + phase * 1.7)))


def below(line, soft=2.0):
    return np.clip((YY - line[None, :]) / soft + 0.5, 0, 1)


def star(d, x, y, r, thin=0.13):
    d.polygon([(x + (r if i % 2 == 0 else r * thin) * math.cos(i * math.pi / 4), y + (r if i % 2 == 0 else r * thin) * math.sin(i * math.pi / 4))
               for i in range(8)], fill=255)


def stars(rgb, n, top, color=(255, 255, 255), gain=1.0):
    m = np.zeros((H, W))
    for _ in range(n):
        x, y, r = rng.integers(0, W), int(rng.random() ** 1.3 * H * top), rng.random()
        m[max(0, y - 1):y + 2, max(0, x - 1):x + 2] = np.maximum(m[max(0, y - 1):y + 2, max(0, x - 1):x + 2], 0.25 + 0.75 * r)
    soft = np.asarray(Image.fromarray((m * 255).astype(np.uint8)).filter(ImageFilter.GaussianBlur(1.1)), float) / 255
    return add(rgb, color, soft * 1.5 * gain)


def sparkles(rgb, places, color):
    m = drawn(lambda d: [star(d, x * W, y * H, r) for x, y, r in places], 0.8)
    g = drawn(lambda d: [star(d, x * W, y * H, r) for x, y, r in places], 9)
    return add(rgb, color, m + g * 0.9)


def cloud_bank(base, puff, seed):
    """A row of round puffs along the bottom: their mask, and how lit each point is from above."""
    r = np.random.default_rng(seed)
    mask, lit = np.zeros((H, W)), np.zeros((H, W))
    x = -60.0
    while x < W + 60:
        rad = puff * (0.55 + 0.75 * r.random())
        cy = H * base + rad * 0.35 - puff * 0.35 * math.sin(x / W * 9 + seed)
        m = disc(x, cy, rad, 2.5)
        l = np.clip(0.5 - ((YY - cy) * 0.85 + (XX - x) * 0.35) / (2 * rad), 0, 1)
        lit = np.where(m > 0.5, np.maximum(lit * 0.55, l), lit)
        mask = np.maximum(mask, m)
        x += rad * (0.62 + 0.4 * r.random())
    mask = np.maximum(mask, np.clip((YY - H * (base + 0.16)) / 3, 0, 1))
    lit = np.asarray(Image.fromarray((lit * 255).astype(np.uint8)).filter(ImageFilter.GaussianBlur(3.0)), float) / 255
    return mask, lit


def clouds(rgb, base, puff, seed, dark, light, a=1.0):
    m, l = cloud_bank(base, puff, seed)
    col = np.asarray(dark, float) * (1 - l[..., None]) + np.asarray(light, float) * l[..., None]
    k = (m * a)[..., None]
    return rgb * (1 - k) + col * k


def name_shade(rgb, color, a):
    """A soft shade behind the name in the middle, so its white letters always read."""
    d = np.hypot((U - 0.5) / 0.23, (V - 0.46) / 0.62)
    return over(rgb, color, np.clip(1 - d, 0, 1) ** 0.9 * a)


def save(rgb, name):
    im = Image.fromarray(np.clip(rgb, 0, 255).astype(np.uint8)).convert("RGBA")
    r = int(H * 0.012 / (0.0748 if WIDE else 0.068))  # Style::rounding over Style::headerHeight
    m = Image.new("L", (W, H + r * 2), 0)
    ImageDraw.Draw(m).rounded_rectangle((0, 0, W - 1, H + r * 2), radius=r, fill=255)
    im.putalpha(m.crop((0, 0, W, H)))
    im = im.resize((W // 2, H // 2), Image.LANCZOS)
    for i in range(W // 768):
        im.crop((384 * i, 0, 384 * (i + 1), H // 2)).save(os.path.join(OUT, f"{name}_{'wide' if WIDE else 'banner'}_{i}.png"), optimize=True)
    im.save(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "..", "out", f"banner_{name}.png")) if "--look" in sys.argv else None


def rainbow(rgb, cx, cy, r, width, colors, a):
    d = np.hypot(XX - cx, YY - cy)
    t = (r - d) / width
    band = np.clip(t * 14, 0, 1) * np.clip((1 - t) * 14, 0, 1)
    col = lerp([(i / (len(colors) - 1), c) for i, c in enumerate(colors)], np.clip(t, 0, 1))
    k = (band * a)[..., None]
    return rgb * (1 - k) + col * k


def pride():
    s = lerp([(0, (238, 116, 186)), (0.30, (204, 116, 226)), (0.58, (146, 112, 236)), (0.82, (104, 146, 246)), (1, (110, 190, 250))], U + 0.10 * (V - 0.5))
    s = add(s, (255, 190, 220), 0.55 * np.clip(V - 0.25, 0, 1) * (0.5 + 0.8 * noise(5, 2)))
    s = add(s, (255, 255, 255), 0.22 * np.clip(noise(7, 3) - 0.52, 0, 1) * 2)
    s = stars(s, 260, 0.75, gain=0.8)
    s = rainbow(s, W * 0.80, H * 1.30, H * 1.12, H * 0.34, [(255, 128, 160), (255, 190, 130), (255, 240, 160), (160, 236, 190), (140, 200, 255), (200, 160, 255)], 0.72)
    s = add(s, (255, 240, 250), 0.55 * halo(W * 0.14, H * 0.42, H * 1.0))
    s = name_shade(s, (96, 52, 176), 0.50)
    s = clouds(s, 0.83, 62, 3, (190, 140, 226), (255, 206, 236), 0.85)
    s = clouds(s, 0.97, 56, 8, (214, 170, 240), (255, 246, 253))
    return sparkles(s, [(0.09, 0.24, 30), (0.24, 0.40, 18), (0.33, 0.17, 24), (0.64, 0.22, 20), (0.71, 0.46, 14), (0.92, 0.18, 28), (0.965, 0.52, 14)], (255, 255, 255))


def night():
    s = lerp([(0, (30, 14, 62)), (0.55, (66, 28, 108)), (1, (150, 58, 142))], V)
    s = over(s, (18, 26, 84), 0.65 * np.clip(U * 1.25 - 0.30, 0, 1) * (1 - 0.5 * V))
    n = noise(6, 2)
    for color, base, ph, a in (((255, 92, 186), 0.34, 0.4, 0.62), ((150, 110, 255), 0.48, 1.9, 0.60), ((70, 190, 255), 0.30, 3.3, 0.55)):
        line = curve(base, 0.16, 0.9, ph)[None, :]
        d = (line - YY) / H
        s = add(s, color, a * np.exp(-np.clip(d, 0, 9) * 3.4) * np.clip((d + 0.03) * 34, 0, 1) * (0.35 + 0.9 * n) * (0.7 + 0.3 * np.sin(XX / 13 + 4 * np.sin(XX / 90))))
    s = stars(s, 620, 0.95)
    mx, my, mr = W * 0.86, H * 0.42, H * 0.27
    s = add(s, (255, 190, 235), 0.75 * halo(mx, my, H * 1.1, 2.4))
    moon = np.clip(disc(mx, my, mr) - disc(mx + mr * 0.50, my - mr * 0.24, mr * 0.88), 0, 1)
    s = over(s, (255, 240, 250), moon)
    s = name_shade(s, (22, 8, 48), 0.62)
    s = clouds(s, 0.86, 58, 5, (48, 22, 88), (170, 90, 190), 0.9)
    s = clouds(s, 0.99, 54, 11, (28, 14, 58), (118, 84, 190))
    return sparkles(s, [(0.07, 0.30, 28), (0.19, 0.18, 18), (0.30, 0.42, 22), (0.67, 0.20, 24), (0.76, 0.55, 14), (0.96, 0.24, 18)], (255, 226, 246))


def mimi():
    s = lerp([(0, (120, 58, 44)), (0.45, (206, 104, 62)), (0.80, (250, 172, 96)), (1, (255, 206, 136))], V)
    s = over(s, (72, 38, 34), 0.62 * np.clip(0.55 - U, 0, 1) * 1.6)
    s = add(s, (255, 214, 150), 0.30 * np.clip(noise(5, 4) - 0.45, 0, 1) * 2)
    sx, sy = W * 0.80, H * 0.62
    s = add(s, (255, 190, 110), 0.85 * halo(sx, sy, H * 1.7, 1.8))
    s = over(s, (255, 236, 190), disc(sx, sy, H * 0.25))
    for _ in range(26):  # warm lights out of focus
        x, y, r = rng.random() * W, rng.random() * H * 0.8, 12 + 30 * rng.random()
        s = add(s, (255, 206, 130), (0.10 + 0.13 * rng.random()) * disc(x, y, r, 3))
    s = name_shade(s, (84, 36, 22), 0.55)
    for base, amp, waves, ph, c in ((0.74, 0.055, 1.3, 0.6, (196, 98, 58)), (0.84, 0.06, 1.0, 2.6, (144, 70, 46)), (0.95, 0.045, 1.6, 4.1, (88, 44, 34))):
        line = curve(base, amp, waves, ph)
        s = over(s, c, below(line))
        s = add(s, (255, 190, 120), 0.35 * below(line) * np.clip(1 - (YY - line[None, :]) / 9, 0, 1))
        if c[0] < 160:  # little round trees on the nearer hills
            def trees(d, line=line, c=c):
                x = 20.0
                while x < W:
                    r = 9 + 12 * rng.random()
                    y = line[int(min(W - 1, x))]
                    if abs(x / W - 0.5) > 0.15:
                        d.rectangle((x - 2, y - r * 1.3, x + 2, y + 6), fill=255)
                        d.ellipse((x - r * 0.85, y - r * 3.0, x + r * 0.85, y - r * 0.8), fill=255)
                    x += 34 + 130 * rng.random()
            s = over(s, tuple(int(v * 0.86) for v in c), drawn(trees, 0.8))
    cord = np.array([H * (0.05 + 0.15 * (1 - (2 * ((x / W * 4) % 1) - 1) ** 2)) for x in range(W)])  # a string of lights
    s = over(s, (58, 28, 22), np.clip(1.7 - np.abs(YY - cord[None, :]), 0, 1))
    for i in range(29):
        x = int((i + 0.5) / 29 * W)
        y = cord[x] + 10
        s = add(s, (255, 190, 90), 0.80 * halo(x, y, 44, 2.2))
        s = over(s, (255, 244, 206), disc(x, y, 7))
    return s


def yoru():
    s = lerp([(0, (10, 10, 13)), (0.7, (34, 33, 40)), (1, (62, 58, 66))], V)
    s = add(s, (150, 146, 160), 0.20 * np.clip(noise(6, 3) - 0.42, 0, 1) * 2)
    sx, sy, sr = W * 0.5, H * 0.50, H * 0.42
    s = add(s, (220, 30, 46), 0.62 * halo(sx, sy, H * 1.35, 2.0))
    grain = noise(90, 14, 2)
    s = over(s, (204, 26, 42), disc(sx, sy, sr) * np.clip(0.80 + 0.4 * grain, 0, 1))
    for y, x0, x1, t in ((0.70, 0.40, 0.56, 5), (0.79, 0.45, 0.63, 4), (0.26, 0.55, 0.66, 3)):  # thin clouds over the sun
        band = np.clip(1 - np.abs(YY - H * y) / t, 0, 1) * np.clip((U - x0) * 22, 0, 1) * np.clip((x1 - U) * 22, 0, 1)
        s = over(s, (20, 18, 22), band)
    for base, amp, waves, ph, c, mist in ((0.66, 0.11, 1.7, 0.9, (74, 72, 82), 0.5), (0.80, 0.09, 1.3, 2.7, (42, 40, 48), 0.4), (0.95, 0.06, 1.9, 4.6, (14, 13, 17), 0.0)):
        jag = np.asarray(Image.fromarray((rng.random((1, 60)) * 255).astype(np.uint8)).resize((W, 1), Image.BICUBIC), float)[0] / 255
        line = curve(base, amp, waves, ph) - 16 * jag + 60 * np.clip(1 - np.abs(U[0] - 0.5) / 0.20, 0, 1)
        s = over(s, c, below(line, 1.6))
        s = add(s, (190, 186, 200), mist * 0.55 * below(line) * np.clip((YY - line[None, :]) / (H * 0.30), 0, 1))

    tips = []

    def branch(d, x, y, ang, length, width, depth):
        for _ in range(12):
            nx, ny = x + math.cos(ang) * length / 12, y + math.sin(ang) * length / 12
            d.line((x, y, nx, ny), fill=255, width=max(1, int(width)))
            d.ellipse((nx - width / 2, ny - width / 2, nx + width / 2, ny + width / 2), fill=255)
            x, y, width, ang = nx, ny, width * 0.965, ang + (rng.random() - 0.5) * 0.24
            if depth < 3 and rng.random() < 0.20:
                branch(d, x, y, ang + (0.75 if rng.random() < 0.4 else -0.75) * (0.7 + 0.5 * rng.random()), length * 0.42, width * 0.62, depth + 1)
            if rng.random() < 0.20:
                tips.append((x, y))
        tips.append((x, y))

    wood = drawn(lambda d: (branch(d, W + 10, H * 0.04, math.pi - 0.20, REACH * 0.33, 15, 0), branch(d, -10, H * 0.02, 0.30, REACH * 0.21, 12, 0)), 0.7)
    s = over(s, (4, 4, 6), wood)
    s = add(s, (150, 140, 156), 0.35 * np.clip(wood - np.roll(wood, 2, 0), 0, 1))
    reds = ((236, 84, 104), (214, 38, 58), (255, 176, 188))
    for i, c in enumerate(reds):
        def flowers(d, i=i):
            for k, (x, y) in enumerate(tips):
                if k % 3 != i:
                    continue
                r = 6 + 6 * rng.random()
                a0 = rng.random() * 6.283
                for p in range(5):
                    px, py = x + math.cos(a0 + p * 1.2566) * r * 0.8, y + math.sin(a0 + p * 1.2566) * r * 0.8
                    d.ellipse((px - r * 0.62, py - r * 0.62, px + r * 0.62, py + r * 0.62), fill=255)
        s = over(s, c, drawn(flowers, 0.6))
    s = over(s, (255, 226, 190), drawn(lambda d: [d.ellipse((x - 2.4, y - 2.4, x + 2.4, y + 2.4), fill=255) for x, y in tips], 0.5))
    return s


def watch():
    s = lerp([(0, (5, 6, 12)), (0.70, (12, 20, 40)), (1, (30, 22, 58))], V)
    hor = H * 0.72
    s = add(s, (0, 190, 255), 0.55 * halo(W * 0.24, hor, H * 1.6, 1.9))
    s = add(s, (255, 0, 160), 0.50 * halo(W * 0.72, hor, H * 1.6, 1.9))
    code = Image.new("L", (W, H), 0)  # columns of falling bits
    d = ImageDraw.Draw(code)
    for x in range(8, W, 26):
        y, n = rng.random() * H * 0.5 - 60, int(4 + 9 * rng.random())
        for k in range(n):
            v = int(150 * (k + 1) / n)
            yy = y + k * 17
            if rng.random() < 0.5:
                d.rectangle((x + 4, yy, x + 6, yy + 10), fill=v)
            else:
                d.rectangle((x, yy, x + 9, yy + 10), outline=v, width=2)
    s = add(s, (0, 220, 255), np.asarray(code, float) / 255 * 0.42)
    for layer, (lo, hi, c, wl) in enumerate(((0.26, 0.60, (16, 30, 56), 0.30), (0.10, 0.42, (6, 9, 18), 0.75))):  # two rows of towers, windows lit
        x, win = 0, Image.new("L", (W, H), 0)
        tower, wd = Image.new("L", (W, H), 0), ImageDraw.Draw(win)
        td = ImageDraw.Draw(tower)
        while x < W:
            w = int(34 + 62 * rng.random())
            h = (lo + (hi - lo) * rng.random()) * H * (0.72 if abs((x + w / 2) / W - 0.5) < 0.17 else 1.0)
            td.rectangle((x, hor - h, x + w - 4, H), fill=255)
            if rng.random() < 0.35:
                td.rectangle((x + w // 2 - 1, hor - h - 24, x + w // 2 + 1, hor - h), fill=255)
            for wy in range(int(hor - h) + 9, int(hor) - 6, 13):
                for wx in range(x + 7, x + w - 12, 11):
                    if rng.random() < 0.34:
                        wd.rectangle((wx, wy, wx + 4, wy + 5), fill=int(90 + 165 * rng.random()))
            x += w
        t = np.asarray(tower, float) / 255
        s = over(s, c, t)
        s = add(s, (0, 220, 255), 0.65 * wl * np.clip(t - np.roll(t, 2, 0), 0, 1))
        lit = np.asarray(win, float) / 255 * wl
        s = add(s, (90, 225, 255), lit * (np.sin(XX / 47) > -0.2))
        s = add(s, (255, 70, 190), lit * (np.sin(XX / 47) <= -0.2))
    ground = np.clip(YY - hor, 0, 1)
    s = s * (1 - ground[..., None]) + np.array([5, 6, 12]) * ground[..., None]
    p = np.clip((YY - hor) / (H - hor), 1e-3, 1)
    lines = np.zeros((H, W))
    for z in range(1, 12):  # a neon floor running to the horizon
        lines = np.maximum(lines, np.clip(1.6 - np.abs(YY - (hor + (H - hor) / z ** 1.25)), 0, 1))
    gx = (XX - W / 2) / (0.10 + p)
    lines = np.maximum(lines, np.clip(1 - np.abs((gx / 95 + 0.5) % 1 - 0.5) * 95 * (0.10 + p) / 1.5, 0, 1))
    mix = np.clip((U - 0.25) / 0.5, 0, 1)
    s = add(s, (0, 220, 255), ground * lines * 0.85 * (1 - mix))
    s = add(s, (255, 0, 160), ground * lines * 0.85 * mix)
    s = add(s, (255, 255, 255), 0.75 * np.exp(-((YY - hor) / 2.2) ** 2))
    s = add(s, (120, 200, 255), 0.40 * np.exp(-((YY - hor) / 16) ** 2))
    s = name_shade(s, (4, 5, 10), 0.62)
    img = s.copy()
    for _ in range(11):  # slices knocked sideways, red and blue apart
        y, h, dx = int(rng.random() * H * 0.92), int(4 + 13 * rng.random()), int((rng.random() - 0.5) * 70)
        x0 = int(rng.random() * W)
        x1 = min(W, x0 + int(160 + 420 * rng.random()))
        if x0 < W * 0.63 and x1 > W * 0.37:
            continue
        part = np.roll(s[y:y + h], dx, 1)[:, x0:x1].copy()
        part[..., 0] = np.roll(s[y:y + h, :, 0], dx + 10, 1)[:, x0:x1]
        img[y:y + h, x0:x1] = np.clip(part * 1.25 + 10, 0, 255)
    return img * (1 - 0.13 * ((YY // 3) % 2))[..., None]


only = [a for a in sys.argv[2:] if not a.startswith("--")]
for k, (n, f) in enumerate((("pride", pride), ("night", night), ("mimi", mimi), ("yoru", yoru), ("watch", watch))):
    rng = np.random.default_rng(21 + k)  # each its own, so one can be redrawn alone
    if not only or n in only:
        save(f(), n)
