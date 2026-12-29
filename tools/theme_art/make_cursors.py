"""Draws each theme's mouse pointer for the window with the mouse: python make_cursors.py <images>/themes

<theme>_cursor.png and <theme>_cursor_on.png (over something a click works on), 128 pixels, the tip at 0.14 of both sides
(kPointerTip in samples/trainer/theme_decor.hpp). Everything is drawn here; no picture is taken from anywhere."""
import math
import os
import sys

import numpy as np
from PIL import Image, ImageChops, ImageDraw, ImageFilter

OUT = sys.argv[1]
N, K = 128, 6
B = N * K
TIP = 0.14


def mask(points=None, fn=None, grow=0.0):
    im = Image.new("L", (B, B), 0)
    d = ImageDraw.Draw(im)
    if points:
        d.polygon([(x * B, y * B) for x, y in points], fill=255)
    if fn:
        fn(d)
    return grown(im, grow) if grow else im


def grown(im, by):
    """The shape made `by` larger all round, with round corners."""
    n = max(1, int(by * B / 6))
    small = im.resize((B // 3, B // 3), Image.LANCZOS)
    small = small.filter(ImageFilter.GaussianBlur(n)).point(lambda v: 255 if v > 12 else 0)
    return small.filter(ImageFilter.GaussianBlur(1.2)).resize((B, B), Image.BICUBIC)


def ramp(stops, angle=60):
    yy, xx = np.mgrid[0:B, 0:B] / B
    a = math.radians(angle)
    t = np.clip((xx * math.cos(a) + yy * math.sin(a)) / 1.0, 0, 1)
    pos = [s[0] for s in stops]
    ch = [np.interp(t, pos, [s[1][i] for s in stops]) for i in range(3)]
    return Image.fromarray(np.dstack(ch).astype(np.uint8))


def over(base, fill, m, alpha=1.0):
    if isinstance(fill, tuple):
        fill = Image.new("RGB", (B, B), fill)
    layer = fill.convert("RGBA")
    layer.putalpha(m.point(lambda v: int(v * alpha)))
    return Image.alpha_composite(base, layer)


def arrow(s=1.0, tail=True):
    """The classic arrow, its tip at (TIP, TIP)."""
    p = [(0, 0), (0, .62), (.155, .485), (.265, .72), (.375, .67), (.27, .445), (.47, .445)] if tail else [(0, 0), (.13, .60), (.255, .345), (.52, .25)]
    return [(TIP + x * s, TIP + y * s) for x, y in p]


def heart(cx, cy, r):
    pts = []
    for i in range(200):
        t = i / 200 * 2 * math.pi
        pts.append((cx + r * math.sin(t) ** 3, cy - r * (13 * math.cos(t) - 5 * math.cos(2 * t) - 2 * math.cos(3 * t) - math.cos(4 * t)) / 16))
    return pts


def star(cx, cy, r, p=3):
    pts = []
    for i in range(200):
        t = i / 200 * 2 * math.pi
        c, s = math.cos(t), math.sin(t)
        pts.append((cx + r * math.copysign(abs(c) ** p, c), cy + r * math.copysign(abs(s) ** p, s)))
    return pts


def paw(cx, cy, r):
    def fn(d):
        for x, y, a, b in ((0, .30, .52, .42), (-.30, .46, .26, .26), (.30, .46, .26, .26), (-.72, -.18, .22, .30), (-.26, -.62, .23, .33),
                           (.26, -.62, .23, .33), (.72, -.18, .22, .30)):
            d.ellipse(((cx + (x - a) * r) * B, (cy + (y - b) * r) * B, (cx + (x + a) * r) * B, (cy + (y + b) * r) * B), fill=255)
    return mask(fn=fn)


def petal(cx, cy, r, turn):
    pts = []
    for side in (-1, 1):
        us = range(61) if side < 0 else range(60, -1, -1)
        for i in us:
            u = i / 60
            pts.append((side * 0.55 * math.sin(math.pi * u) ** 0.8, 0.95 - 1.75 * u + (0.22 if 0.97 < u else 0)))
    a = math.radians(turn)
    return [(cx + r * (x * math.cos(a) - y * math.sin(a)), cy + r * (x * math.sin(a) + y * math.cos(a))) for x, y in pts]


def finish(im, name, glow=None, strength=0.0):
    if glow:
        halo = Image.new("RGBA", (B, B), glow + (0,))
        halo.putalpha(im.getchannel("A").filter(ImageFilter.GaussianBlur(B * 0.030)).point(lambda v: int(v * strength)))
        im = Image.alpha_composite(halo, im)
    im.resize((N, N), Image.LANCZOS).save(os.path.join(OUT, name + ".png"), optimize=True)


def body(fill, line, points, width, shine=0.35):
    im = Image.new("RGBA", (B, B), (0, 0, 0, 0))
    a = mask(points)
    soft = grown(a, 0.012)
    im = over(im, line, grown(a, width))
    im = over(im, fill, soft)
    # light along the left edge
    inner = ImageChops.subtract(soft, ImageChops.offset(soft, int(B * 0.030), int(B * 0.012)))
    return over(im, (255, 255, 255), inner.filter(ImageFilter.GaussianBlur(B * 0.006)), shine)


def charm(im, m, fill, line, width):
    return over(over(im, line, grown(m, width)), fill, m)


PINK, PURPLE, BLUE = (246, 112, 184), (150, 92, 236), (84, 172, 250)
os.makedirs(OUT, exist_ok=True)
for on in (False, True):
    suffix = "_cursor_on" if on else "_cursor"
    big = 1.35 if on else 1.0
    # Pride: pink to blue with a white edge, and a heart
    im = body(ramp([(0.15, PINK), (0.45, PURPLE), (0.80, BLUE)]), (255, 255, 255), arrow(), 0.050)
    im = charm(im, mask(heart(.735, .735, .115 * big)), (255, 92, 160), (255, 255, 255), 0.034)
    if on:
        im = charm(im, mask(star(.76, .30, .10)), (255, 214, 92), (255, 255, 255), 0.022)
    finish(im, "pride" + suffix, (110, 60, 170), 0.55)
    # Pride Night: the same colours lit on a dark edge, and a moon
    im = body(ramp([(0.15, (255, 130, 210)), (0.45, (170, 110, 255)), (0.80, (90, 190, 255))]), (34, 16, 66), arrow(), 0.046)
    moon = ImageChops.subtract(mask(fn=lambda d: d.ellipse([(.735 - .125 * big) * B, (.735 - .125 * big) * B, (.735 + .125 * big) * B, (.735 + .125 * big) * B], fill=255)),
                               mask(fn=lambda d: d.ellipse([(.795 - .105 * big) * B, (.695 - .105 * big) * B, (.795 + .105 * big) * B, (.695 + .105 * big) * B], fill=255)))
    im = charm(im, moon, (255, 236, 250), (34, 16, 66), 0.030)
    if on:
        im = charm(im, mask(star(.76, .30, .11)), (255, 236, 250), (34, 16, 66), 0.022)
    finish(im, "night" + suffix, (255, 90, 210), 0.95)
    # MiMi: caramel with a cream edge, and a paw
    im = body(ramp([(0.15, (255, 190, 110)), (0.50, (226, 130, 62)), (0.85, (150, 80, 44))]), (255, 246, 228), arrow(), 0.050)
    im = charm(im, paw(.735, .745, .135 * big), (92, 52, 36), (255, 246, 228), 0.036)
    finish(im, "mimi" + suffix, (70, 38, 22), 0.6)
    # Yoru: ink with a paper edge, and a cherry petal (two over something to click)
    im = body(ramp([(0.1, (52, 52, 60)), (0.6, (10, 10, 14))]), (250, 250, 250), arrow(), 0.046, 0.28)
    im = charm(im, mask(petal(.735, .735, .135 * big, 35)), (218, 34, 52), (250, 250, 250), 0.030)
    if on:
        im = charm(im, mask(petal(.77, .32, .095, -40)), (240, 96, 112), (250, 250, 250), 0.024)
    finish(im, "yoru" + suffix, (0, 0, 0), 0.6)
    # Watch Dogs: a sharp black dart edged in cyan, its magenta ghost beside it, square brackets over something to click
    im = Image.new("RGBA", (B, B), (0, 0, 0, 0))
    dart = arrow(1.12, tail=False)
    ghost = mask(dart)
    im = over(im, (255, 0, 160), ImageChops.offset(grown(ghost, 0.020), int(B * 0.030), int(B * 0.012)), 0.85)
    im = over(im, (0, 226, 255), grown(ghost, 0.030))
    im = over(im, (8, 10, 18), ghost)
    cut = mask(fn=lambda d: [d.rectangle([(TIP + .06) * B, y * B, (TIP + .40) * B, (y + .018) * B], fill=255) for y in (.30, .39)])
    im = over(im, (0, 226, 255), ImageChops.multiply(cut, ghost), 0.8)
    if on:
        def brackets(d):
            a, b, w, l = .56, .90, .034, .11
            for x, y, sx, sy in ((a, a, 1, 1), (b, a, -1, 1), (a, b, 1, -1), (b, b, -1, -1)):
                d.rectangle(sorted_box(x, y, x + sx * l, y + sy * w), fill=255)
                d.rectangle(sorted_box(x, y, x + sx * w, y + sy * l), fill=255)
            d.rectangle(sorted_box(.70, .70, .76, .76), fill=255)

        def sorted_box(x0, y0, x1, y1):
            return [min(x0, x1) * B, min(y0, y1) * B, max(x0, x1) * B, max(y0, y1) * B]
        m = mask(fn=brackets)
        im = over(over(im, (6, 8, 14), grown(m, 0.024)), (0, 226, 255), m)
    else:
        for x, y, w, h, c in ((.62, .60, .13, .030, (0, 226, 255)), (.70, .66, .16, .030, (255, 0, 160)), (.60, .72, .09, .030, (0, 226, 255))):
            im = over(im, c, mask(fn=lambda d, x=x, y=y, w=w, h=h: d.rectangle([x * B, y * B, (x + w) * B, (y + h) * B], fill=255)))
    finish(im, "watch" + suffix, (0, 200, 255), 0.7)
