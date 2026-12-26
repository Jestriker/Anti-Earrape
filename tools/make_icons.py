# SPDX-License-Identifier: LicenseRef-Anti-Earrape-Personal-Use-1.0
# Copyright (c) 2026 Jestriker. Free for personal use only. See LICENSE.
"""Draws the icons in res/. Needs Pillow. Usage: python tools/make_icons.py

The mark follows the round "wear ear protection" safety sign: blue on guard,
orange while something is held down, grey when protection is off. Large sizes
also show a sound wave between the earmuffs.
"""
from pathlib import Path
from PIL import Image, ImageDraw

RES = Path(__file__).resolve().parent.parent / "res"
BLUE, ORANGE, GREY, WHITE = (0, 98, 158), (217, 95, 14), (112, 124, 132), (255, 255, 255)
SS = 16  # supersampling


def mark(size, disc, ink=WHITE):
    big = size * SS
    img = Image.new("RGBA", (big, big), (0, 0, 0, 0))
    d = ImageDraw.Draw(img)
    d.ellipse((0, 0, big - 1, big - 1), fill=disc)

    # Whole pixels at the final size keep the small icons crisp.
    px = lambda share, least=1: max(least, round(size * share))
    band, cup_w, cup_h = px(0.085), px(0.165, 3), px(0.31, 5)
    left = round(size * 0.175)
    right = size - left
    top = round(size * 0.175)
    cup_top = round(size * 0.475)
    inset = (cup_w - band) // 2
    arc = (left + inset, top, right - inset, top + 2 * (cup_top - top) + band)
    d.arc([v * SS for v in arc], 180, 360, fill=ink, width=band * SS)
    for x in (left, right - cup_w):
        box = (x * SS, cup_top * SS, (x + cup_w) * SS - 1, (cup_top + cup_h) * SS - 1)
        d.rounded_rectangle(box, radius=cup_w * SS * 0.38, fill=ink)
    if size >= 28:
        bar = px(0.055)
        gap = px(0.045)
        x = (size - 3 * bar - 2 * gap) / 2
        middle = cup_top + cup_h / 2
        for h in (0.12, 0.25, 0.16):
            half = size * h / 2
            d.rounded_rectangle((x * SS, (middle - half) * SS, (x + bar) * SS - 1, (middle + half) * SS - 1),
                                radius=bar * SS / 2, fill=ink)
            x += bar + gap
    return img.resize((size, size), Image.LANCZOS)


def save(name, disc, sizes):
    images = [mark(s, disc) for s in sizes]
    images[-1].save(RES / name, format="ICO", append_images=images[:-1], sizes=[(s, s) for s in sizes])


if __name__ == "__main__":
    RES.mkdir(exist_ok=True)
    tray = [16, 20, 24, 28, 32, 40, 48]
    save("app.ico", BLUE, tray + [64, 128, 256])
    save("tray_active.ico", ORANGE, tray)
    save("tray_off.ico", GREY, tray)
    sheet = Image.new("RGBA", (900, 300), (32, 32, 32, 255))
    for row, (disc, bg) in enumerate([(BLUE, 32), (ORANGE, 32), (GREY, 240)]):
        ImageDraw.Draw(sheet).rectangle((0, row * 100, 900, row * 100 + 100), fill=(bg, bg, bg, 255))
        x = 10
        for s in (16, 20, 24, 32, 48, 64):
            icon = mark(s, disc)
            sheet.alpha_composite(icon, (x, row * 100 + 18)); x += s + 12
        sheet.alpha_composite(mark(16, disc).resize((64, 64), Image.NEAREST), (x + 20, row * 100 + 18))
    import sys
    if len(sys.argv) > 1:
        sheet.save(sys.argv[1])
