# -*- coding: utf-8 -*-
"""Build icon/clouds-and-sun.ico (multi-size 16..256).

If icon/clouds-and-sun.png (the raw illustration) exists, the rounded-square tile
is rendered from it at 4x supersampling. Otherwise the existing
icon/clouds-and-sun.ico is used as the master and only re-saved with the full
size list (no re-rounding). VisibleWeather.exe embeds this ico via
src/VisibleWeather.rc. Needs Pillow.
"""
import os
import sys
from PIL import Image, ImageDraw

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC = os.path.join(ROOT, 'icon', 'clouds-and-sun.png')
OUT_ICO = os.path.join(ROOT, 'icon', 'clouds-and-sun.ico')

S = 512
SS = 4
W = S * SS
RADIUS = 0.225
ART = 0.84
TOP = (0xF9, 0xFB, 0xFE)
BOTTOM = (0xE3, 0xEC, 0xF7)
ICO_SIZES = [(256, 256), (128, 128), (64, 64), (48, 48), (40, 40), (32, 32), (24, 24), (20, 20), (16, 16)]


def rounded_master():
    src = Image.open(SRC).convert('RGBA')
    if src.size != (S, S):
        src = src.resize((S, S), Image.LANCZOS)

    grad = Image.new('RGBA', (1, W))
    for y in range(W):
        t = y / (W - 1)
        grad.putpixel((0, y), (
            round(TOP[0] + (BOTTOM[0] - TOP[0]) * t),
            round(TOP[1] + (BOTTOM[1] - TOP[1]) * t),
            round(TOP[2] + (BOTTOM[2] - TOP[2]) * t),
            255,
        ))
    grad = grad.resize((W, W))

    mask = Image.new('L', (W, W), 0)
    ImageDraw.Draw(mask).rounded_rectangle((0, 0, W - 1, W - 1), radius=round(W * RADIUS), fill=255)

    tile = Image.new('RGBA', (W, W), (0, 0, 0, 0))
    tile.paste(grad, (0, 0), mask)

    art_side = round(W * ART)
    art = src.resize((art_side, art_side), Image.LANCZOS)
    off = (W - art_side) // 2
    tile.alpha_composite(art, (off, off))

    alpha = tile.getchannel('A')
    alpha = Image.composite(alpha, Image.new('L', (W, W), 0), mask)
    tile.putalpha(alpha)
    return tile.resize((256, 256), Image.LANCZOS)


def build():
    if os.path.exists(SRC):
        master = rounded_master()
        mode = 'from ' + os.path.basename(SRC)
    elif os.path.exists(OUT_ICO):
        with Image.open(OUT_ICO) as im:
            master = im.convert('RGBA')
        if master.size != (256, 256):
            master = master.resize((256, 256), Image.LANCZOS)
        mode = 'rebuilt from existing ico'
    else:
        print('nothing to build: icon/clouds-and-sun.png and icon/clouds-and-sun.ico are both missing')
        return 1
    master.save(OUT_ICO, format='ICO', sizes=ICO_SIZES)
    print('wrote', OUT_ICO, '(%s)' % mode, 'sizes', ','.join('%d' % w for w, _ in ICO_SIZES))
    return 0


if __name__ == '__main__':
    sys.exit(build())