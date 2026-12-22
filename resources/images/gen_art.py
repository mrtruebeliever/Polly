#!/usr/bin/env python3
"""Turns Polly's source illustrations (art/) into the images the watch shows.

Sources, all generated with an image model and kept at full size:
  art/*_poses.png        a 3x3 pose sheet per parrot, 640 px cells, transparent background
  art/jungle.png         the backdrop

Everything is mapped onto hand-picked sets of at most 16 Pebble colours, without
dithering. That keeps the flat cartoon look crisp, and it halves the memory: a PNG
with a palette of 16 colours or fewer becomes a 4-bit GBitmap on the watch instead
of an 8-bit one. That is what lets the jungle stay on screen while Polly speaks.

The poses share one branch, tail and body (taken from the neutral pose), so
nothing but the moving part changes when the watch swaps frames.

Run from anywhere (needs Pillow and numpy):  python3 resources/images/gen_art.py
Prints the numbers parrot_window.c needs (BIRD_* defines, BIRDS table).
"""
import os

import numpy as np
from PIL import Image, ImageDraw

HERE = os.path.dirname(os.path.abspath(__file__))
ART = os.path.join(os.path.dirname(os.path.dirname(HERE)), 'art')

CELL = 640
CONTENT_W, SCREEN_H = 166, 228          # 200 px minus the 34 px action bar
BIRD_W, BIRD_H = CONTENT_W, 181         # every parrot's frame

# name -> (column, row, what differs from the neutral pose): 'head' keeps the neutral
# picture below the parrot's head_y, 'upper' keeps it below its branch_y.
POSES = {
    'idle':    (0, 0, None),
    'blink':   (1, 0, 'head'),
    'tilt':    (2, 0, 'upper'),
    'speak_1': (0, 1, 'head'),
    'speak_2': (1, 1, 'head'),
    'flap':    (2, 1, 'upper'),
    'think':   (0, 2, 'upper'),
    'sad':     (1, 2, 'upper'),
    'happy':   (2, 2, 'upper'),
}
WIDE = ('flap', 'happy')                # these need the full width for the wings


def same(*colours):
    return [(c, c) for c in colours]


# Per parrot, with positions in cell pixels:
#   scale     so that the spread wings fit BIRD_W and the height BIRD_H
#   crop      left, top, right, bottom of the box that becomes the frame; a box that
#             is less high than the frame goes to its bottom
#   black     anything darker than this is black (texture inside dark parts)
#   colours   at most 15 of (colour in the source, Pebble colour that stands for it)
BIRDS = {
    'parrot': dict(
        scale=0.298, crop=(53, 12, 610, 621), head_y=262, branch_y=392, black=72,
        colours=same(
            (0x00, 0x00, 0x00), (0xFF, 0x00, 0x00), (0xAA, 0x00, 0x00), (0x55, 0x00, 0x00),
            (0xFF, 0xAA, 0x00), (0x00, 0x55, 0xFF), (0x00, 0x00, 0x55),
            (0xFF, 0xFF, 0xFF), (0xFF, 0xFF, 0xAA), (0xAA, 0xAA, 0xAA), (0x55, 0x55, 0x55),
            (0xAA, 0x55, 0x00), (0xAA, 0xAA, 0x55))),
    'anime_red': dict(
        scale=0.285, crop=(38, 5, 620, 640), head_y=290, branch_y=438, black=60,
        colours=[
            ((0, 0, 0), (0x00, 0x00, 0x00)), ((250, 32, 32), (0xFF, 0x00, 0x00)),
            ((208, 8, 26), (0xAA, 0x00, 0x00)), ((85, 0, 0), (0x55, 0x00, 0x00)),
            ((250, 190, 30), (0xFF, 0xAA, 0x00)), ((8, 90, 215), (0x00, 0x55, 0xFF)),
            ((0, 40, 110), (0x00, 0x00, 0x55)), ((252, 242, 242), (0xFF, 0xFF, 0xFF)),
            ((248, 228, 200), (0xFF, 0xFF, 0xAA)), ((250, 145, 170), (0xFF, 0xAA, 0xAA)),
            ((250, 90, 95), (0xFF, 0x55, 0x55)), ((180, 95, 40), (0xAA, 0x55, 0x00)),
            ((100, 100, 100), (0x55, 0x55, 0x55)), ((170, 170, 170), (0xAA, 0xAA, 0xAA)),
            ((150, 215, 240), (0xAA, 0xFF, 0xFF))]),
    'anime_blue': dict(
        scale=0.28, crop=(42, 8, 635, 632), head_y=312, branch_y=420, black=42,
        colours=[
            ((0, 0, 0), (0x00, 0x00, 0x00)), ((18, 135, 252), (0x00, 0xAA, 0xFF)),
            ((6, 80, 200), (0x00, 0x55, 0xAA)), ((0, 30, 90), (0x00, 0x00, 0x55)),
            ((252, 224, 32), (0xFF, 0xFF, 0x00)), ((246, 176, 20), (0xFF, 0xAA, 0x00)),
            ((252, 246, 238), (0xFF, 0xFF, 0xFF)), ((66, 66, 74), (0x55, 0x55, 0x55)),
            ((135, 60, 220), (0xAA, 0x55, 0xFF)), ((60, 25, 110), (0x55, 0x00, 0xAA)),
            ((162, 94, 48), (0xAA, 0x55, 0x00)), ((250, 160, 150), (0xFF, 0xAA, 0xAA)),
            ((245, 80, 75), (0xFF, 0x55, 0x55)), ((150, 215, 240), (0xAA, 0xFF, 0xFF)),
            ((100, 20, 20), (0x55, 0x00, 0x00))]),
}
# (colour in the source, Pebble colour that stands for it)
JUNGLE = [
    ((8, 68, 27), (0x00, 0x55, 0x00)), ((32, 128, 48), (0x00, 0xAA, 0x00)),
    ((13, 88, 34), (0x00, 0x55, 0x00)),
    ((184, 230, 132), (0xAA, 0xFF, 0x55)),
]


def nearest(rgb, colours):
    """Index of the closest colour for every pixel (weighted for the eye)."""
    pal = np.array(colours, dtype=float)
    d = rgb[:, :, None, :].astype(float) - pal[None, None]
    return (d * d * np.array([0.30, 0.55, 0.15])).sum(-1).argmin(-1).astype(np.uint8)


def save_indexed(name, index, colours, transparent):
    im = Image.fromarray(index, 'P')
    flat = [v for c in colours for v in c]
    im.putpalette(flat)
    path = os.path.join(HERE, name)
    extra = {'transparency': len(colours) - 1} if transparent else {}
    im.save(path, optimize=False, bits=4, **extra)
    print('wrote %-20s %dx%d, %d colours' % (name, im.width, im.height, len(colours)))


def load_cells(bird):
    sheet = np.array(Image.open(os.path.join(ART, bird + '_poses.png')).convert('RGBA'))
    return {n: sheet[r * CELL:(r + 1) * CELL, c * CELL:(c + 1) * CELL].astype(float)
            for n, (c, r, _) in POSES.items()}


def shift(a, dx, dy):
    out = np.zeros_like(a)
    h, w = a.shape[:2]
    out[max(dy, 0):h + min(dy, 0), max(dx, 0):w + min(dx, 0)] = \
        a[max(-dy, 0):h + min(-dy, 0), max(-dx, 0):w + min(-dx, 0)]
    return out


def align(cell, ref, branch_y):
    """Shift `cell` so its branch and tail land on those of the neutral pose."""
    m, r = cell[branch_y:, :, 3] > 128, ref[branch_y:, :, 3] > 128
    best = (-1, 0, 0)
    for dy in range(-20, 21):
        for dx in range(-24, 25):
            same = int((shift(m, dx, dy) == r).sum())
            best = max(best, (same, dx, dy))
    return shift(cell, best[1], best[2]), best[1:]


def bird(prefix, spec):
    cells = load_cells(prefix)
    ref = cells['idle']
    source = [c for c, _ in spec['colours']]
    colours = [c for _, c in spec['colours']] + [(0, 0, 0)]     # last entry = transparent
    x0, y0, x1, y1 = spec['crop']
    size = (round((x1 - x0) * spec['scale']), round((y1 - y0) * spec['scale']))
    frames = {}
    for name, (_, _, part) in POSES.items():
        cell = ref
        if part:
            cell, moved = align(cells[name], ref, spec['branch_y'])
            print('%-8s shifted %s' % (name, moved))
            cut = spec['head_y'] if part == 'head' else spec['branch_y']
            cell = np.concatenate([cell[:cut], ref[cut:]])
        im = cell[y0:y1, x0:x1]
        a = im[..., 3:] / 255
        prem = Image.fromarray(np.concatenate([im[..., :3] * a, im[..., 3:]], -1).round().astype(np.uint8), 'RGBA')
        small = np.array(prem.resize(size, Image.BOX)).astype(float)
        alpha = small[..., 3:] / 255
        rgb = np.clip(small[..., :3] / np.maximum(alpha, 1 / 255), 0, 255)
        idx = nearest(rgb, source)
        idx[rgb.max(-1) < spec['black']] = 0
        idx[alpha[..., 0] < 0.5] = len(colours) - 1
        frame = np.full((BIRD_H, BIRD_W), len(colours) - 1, np.uint8)
        frame[BIRD_H - size[1]:, :size[0]] = idx
        frames[name] = frame
    # One common horizontal crop for all poses with folded wings.
    solid = np.zeros(BIRD_W, bool)
    for n, f in frames.items():
        if n not in WIDE:
            solid |= (f != len(colours) - 1).any(0)
    lo, hi = np.where(solid)[0][[0, -1]]
    lo -= lo % 2
    hi = lo + -(-(hi + 1 - lo) // 8) * 8              # a whole number of 4-byte rows
    for n, f in frames.items():
        save_indexed('%s_%s.png' % (prefix, n), np.ascontiguousarray(f if n in WIDE else f[:, lo:hi]), colours, True)
    print('%s: BIRD_W %d  BIRD_H %d  folded_x %d' % (prefix, BIRD_W, BIRD_H, lo))


def jungle():
    im = Image.open(os.path.join(ART, 'jungle.png')).convert('RGB')
    w = round(im.height * CONTENT_W / SCREEN_H)
    left = (im.width - w) // 2
    im = im.crop((left, 0, left + w, im.height)).resize((CONTENT_W, SCREEN_H), Image.BOX)
    index = nearest(np.array(im), [source for source, _ in JUNGLE])
    save_indexed('jungle_bg.png', index, [colour for _, colour in JUNGLE], False)


# --- Action-bar icons: white on the bar, drawn on the pixel grid -------------

def icon(name, draw):
    im = Image.new('P', (22, 22), 1)
    im.putpalette([255, 255, 255, 0, 0, 0])
    draw(ImageDraw.Draw(im))
    im.save(os.path.join(HERE, name), transparency=1, bits=1)
    print('wrote', name)


def draw_ask(d):                       # speech bubble with a question mark
    d.rounded_rectangle([0, 1, 21, 16], 4, fill=0)
    d.polygon([(4, 16), (4, 21), (10, 16)], fill=0)
    for box in ([8, 4, 13, 5], [7, 5, 8, 6], [13, 5, 14, 8], [11, 8, 13, 9], [10, 9, 11, 10], [10, 12, 11, 13]):
        d.rectangle(box, fill=1)


def draw_talk(d):                      # microphone
    d.rounded_rectangle([7, 0, 14, 12], 3, fill=0)
    d.line([(4, 8), (4, 11), (7, 15), (14, 15), (17, 11), (17, 8)], fill=0, width=2)
    d.rectangle([10, 15, 11, 19], fill=0)
    d.rectangle([6, 19, 15, 20], fill=0)


def draw_phrases(d):                   # list
    for y in (3, 9, 15):
        d.rectangle([1, y, 3, y + 2], fill=0)
        d.rectangle([6, y, 20, y + 2], fill=0)


def draw_stop(d):
    d.rounded_rectangle([4, 4, 17, 17], 2, fill=0)


if __name__ == '__main__':
    for name, spec in BIRDS.items():
        bird(name, spec)
    jungle()
    icon('action_ask.png', draw_ask)
    icon('action_talk.png', draw_talk)
    icon('action_phrases.png', draw_phrases)
    icon('action_stop.png', draw_stop)
