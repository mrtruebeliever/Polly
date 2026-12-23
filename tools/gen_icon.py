#!/usr/bin/env python3
"""Generates Polly's launcher menu icon: the scarlet macaw on its perch.

The launcher draws menu icons in four greys (black, dark grey, light grey,
white) on white, so the icon is crisp pixel art in Pebble palette colours
chosen for their grey level, with every part outlined in black; pale colours
without an outline would vanish.

In Dark Mode the launcher shows the negative of it (black and white swap, the
two greys swap). So open_up() keeps the black lines, leaves the light parts
transparent and gives the crest, the back of the head and the wing one tone.

Output:
  resources/images/menu_icon.png   25x25 on transparent

Run from the project root (needs Pillow):  python3 tools/gen_icon.py
"""
import os

from PIL import Image

N = 25
PAL = {
    "K": (0x00, 0x00, 0x00), "W": (0xFF, 0xFF, 0xFF), "L": (0xAA, 0xAA, 0xAA),
    "D": (0x55, 0x55, 0x55), "R": (0xFF, 0x00, 0x00), "r": (0xAA, 0x00, 0x00),
    "o": (0xFF, 0x55, 0x55), "Y": (0xFF, 0xFF, 0x00), "y": (0xFF, 0xAA, 0x00),
    "i": (0xFF, 0xFF, 0x55), "A": (0xAA, 0xAA, 0x55), "a": (0x55, 0x55, 0x00),
    "S": (0xFF, 0xAA, 0x55), "s": (0xFF, 0x55, 0x00), "N": (0xAA, 0x55, 0x00),
    "n": (0x55, 0x00, 0x00), "b": (0x00, 0x00, 0x55), "B": (0x00, 0x55, 0xAA),
    "c": (0x00, 0x55, 0xFF), "C": (0xAA, 0xFF, 0xFF), "E": (0x00, 0xFF, 0xAA),
    "e": (0x00, 0xAA, 0x55), "p": (0x00, 0x55, 0x00), "M": (0x55, 0xAA, 0x00),
    "Z": (0xAA, 0xFF, 0x55), "T": (0xAA, 0xFF, 0xAA), "m": (0xAA, 0x00, 0xAA),
    "P": (0x00, 0xAA, 0x00), "G": (0x55, 0xAA, 0xAA), "g": (0x00, 0x55, 0x55),
}


def disc(cx, cy, r):
    return {(x, y) for y in range(N) for x in range(N) if (x - cx) ** 2 + (y - cy) ** 2 <= r * r}


def ell(cx, cy, rx, ry):
    return {(x, y) for y in range(N) for x in range(N)
            if ((x - cx) / rx) ** 2 + ((y - cy) / ry) ** 2 <= 1}


def rect(x0, y0, x1, y1):
    return {(x, y) for y in range(y0, y1 + 1) for x in range(x0, x1 + 1)}


def part(g, cells, shade, diag=False):
    nb = [(1, 0), (-1, 0), (0, 1), (0, -1)] + ([(1, 1), (-1, -1), (1, -1), (-1, 1)] if diag else [])
    for (x, y) in cells:
        for dx, dy in nb:
            p = (x + dx, y + dy)
            if p not in cells and 0 <= p[0] < N and 0 <= p[1] < N:
                g[p[1]][p[0]] = "K"
    for (x, y) in cells:
        if 0 <= x < N and 0 <= y < N:
            g[y][x] = shade(x, y) if callable(shade) else shade


def new():
    return [["."] * N for _ in range(N)]


def to_img(g):
    img = Image.new("RGBA", (N, N), (0, 0, 0, 0))
    for y in range(N):
        for x in range(N):
            if g[y][x] != ".":
                img.putpixel((x, y), PAL[g[y][x]] + (255,))
    return img



def art():
    """Facing left like the parrot in the app: big hooked beak, white face, swept crest."""
    g = new()
    # tail under the perch
    part(g, {(x, y) for y in range(21, 25) for x in range(12, 17)}, lambda x, y: "B" if x in (12, 16) else "R")
    # body with wing
    part(g, ell(13.5, 16.5, 5.5, 5.5), "R")
    part(g, ell(17, 17, 3.6, 4.2), lambda x, y: "r" if y < 15 else ("Y" if y < 18 else "B"))
    # crest: three feathers swept back
    crest = {(16, 1), (17, 1), (18, 1), (17, 2), (18, 2), (17, 3), (18, 4), (19, 4), (20, 4), (21, 4),
             (18, 5), (19, 5), (20, 5), (18, 7), (19, 7), (20, 8), (19, 8), (18, 8)}
    part(g, crest, "R")
    head = disc(13, 8, 6.2)
    part(g, head, "R")
    for (x, y) in crest:
        g[y][x] = "R"
    # white face + eye
    for (x, y) in ell(13, 8, 3.4, 3.4):
        g[y][x] = "W"
    for (x, y) in disc(13, 8, 1.5):
        g[y][x] = "K"
    g[7][13] = "W"
    # beak: pale hooked upper, dark lower
    part(g, {(6, 11), (7, 11), (8, 11), (6, 12), (7, 12), (8, 12)}, "D")
    part(g, ell(5.5, 7.5, 3.6, 2.6) | {(2, 9), (3, 9), (2, 10), (3, 10), (3, 11)}, "W")
    # feet on a perch
    part(g, rect(5, 22, 21, 22), "N")
    for x in (11, 15):
        g[21][x] = "D"
        g[22][x] = "D"
    return g


def open_up(g):
    head = disc(13, 8, 6.2)
    out = new()
    for y in range(N):
        for x in range(N):
            c = g[y][x]
            cap = c == "R" and y < 14 and ((x, y) not in head or (x - 11.2) ** 2 + (y - 9.6) ** 2 > 27)
            out[y][x] = "K" if c == "K" else "." if c in ".WR" and not cap else "D"
    return out


def main():
    os.makedirs("resources/images", exist_ok=True)
    to_img(open_up(art())).save("resources/images/menu_icon.png")
    print("wrote resources/images/menu_icon.png (25x25)")


if __name__ == "__main__":
    main()
