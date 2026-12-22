#!/usr/bin/env python3
"""Makes the store icons and banner from the illustrations in art/.

The screenshots in store/screenshots/ are real ones, from the emery emulator.

Run from anywhere (needs Pillow):  python3 store/gen_store_assets.py
Output: store/icon_80.png, store/icon_144.png, store/banner-720x320.png
"""
import os

from PIL import Image, ImageDraw, ImageFont

OUT = os.path.dirname(os.path.abspath(__file__))
ART = os.path.join(os.path.dirname(OUT), 'art')
CELL = 640
FONT = '/usr/share/fonts/truetype/ubuntu/Ubuntu[wdth,wght].ttf'
DARK, WHITE = (6, 50, 20), (255, 255, 255)


def pose(sheet, column, row, height):
    im = Image.open(os.path.join(ART, sheet + '_poses.png')).convert('RGBA')
    im = im.crop((column * CELL, row * CELL, (column + 1) * CELL, (row + 1) * CELL))
    im = im.crop(im.getchannel('A').point(lambda a: 255 if a > 40 else 0).getbbox())
    return im.resize((round(im.width * height / im.height), height), Image.LANCZOS)


def jungle(box, size):
    im = Image.open(os.path.join(ART, 'jungle.png')).convert('RGBA')
    return im.crop(box).resize(size, Image.LANCZOS)


def icon(px):
    big = jungle((104, 330, 664, 890), (576, 576))
    bird = pose('parrot', 0, 0, 800)      # head and shoulders; the rest falls off the edge
    big.alpha_composite(bird, (45, 40))
    big.convert('RGB').resize((px, px), Image.LANCZOS).save(os.path.join(OUT, 'icon_%d.png' % px))


def text(d, xy, words, size, stroke):
    font = ImageFont.truetype(FONT, size)
    font.set_variation_by_axes([100, 800])
    d.text(xy, words, font=font, fill=WHITE, stroke_width=stroke, stroke_fill=DARK)


def banner():
    im = jungle((0, 640, 768, 981), (720, 320))
    for sheet, column, row, x in (('anime_blue', 0, 0, 548), ('anime_red', 0, 0, 408), ('parrot', 1, 1, 262)):
        im.alpha_composite(pose(sheet, column, row, 292), (x, 16))
    d = ImageDraw.Draw(im)
    text(d, (26, 22), 'Polly', 92, 7)
    text(d, (30, 134), 'Your talking', 34, 5)
    text(d, (30, 174), 'parrot', 34, 5)
    im.convert('RGB').save(os.path.join(OUT, 'banner-720x320.png'))


icon(80)
icon(144)
banner()
