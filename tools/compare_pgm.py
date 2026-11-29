#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Compares two renderings of the same page, as PGM images (255 = white).

    python3 tools/compare_pgm.py A.pgm B.pgm LABEL OUT-PREFIX

The images may differ by a pixel or two in size and place, and B may be
turned a quarter turn (a landscape page on a portrait sheet): the best of
the quarter turns and of the shifts of up to 3 pixels is kept. Prints one
Markdown table row:

    | LABEL | ink A % | ink B % | mean difference | pixels that differ % |

where "differ" means a difference of 128 or more, black against white. Writes
OUT-PREFIX.png: A, B and their difference side by side at 100 dpi, and
OUT-PREFIX-text.png: the text of the page at full size, A above B.
Needs numpy and Pillow.
"""
import sys

import numpy as np
from PIL import Image


def read_pgm(path):
    with open(path, "rb") as f:
        data = f.read()
    fields, pos = [], 0
    while len(fields) < 4:
        while data[pos:pos + 1].isspace():
            pos += 1
        if data[pos:pos + 1] == b"#":
            pos = data.index(b"\n", pos)
            continue
        end = pos
        while not data[end:end + 1].isspace():
            end += 1
        fields.append(data[pos:end])
        pos = end
    if fields[0] != b"P5" or fields[3] != b"255":
        raise SystemExit(f"{path}: not an 8-bit PGM")
    w, h = int(fields[1]), int(fields[2])
    return np.frombuffer(data, np.uint8, w * h, pos + 1).reshape(h, w)


def best_match(a, b):
    best = None
    for k in (0, 1, 3):
        r = np.rot90(b, k)
        if abs(r.shape[0] - a.shape[0]) > 8 or abs(r.shape[1] - a.shape[1]) > 8:
            continue
        for dy in range(-3, 4):
            for dx in range(-3, 4):
                # a[y, x] against r[y + dy, x + dx], on the part both cover
                y0, x0 = max(0, -dy), max(0, -dx)
                y1 = min(a.shape[0], r.shape[0] - dy)
                x1 = min(a.shape[1], r.shape[1] - dx)
                pa = a[y0:y1, x0:x1]
                pb = r[y0 + dy:y1 + dy, x0 + dx:x1 + dx]
                # a sample of the lines, to choose quickly
                d = np.abs(pa[::16].astype(np.int16) - pb[::16]).mean()
                if best is None or d < best[0]:
                    best = (d, pa, pb)
    if best is None:
        raise SystemExit("the two images do not have the same size")
    return best[1], best[2]


def main():
    a_path, b_path, label, out = sys.argv[1:5]
    a, b = best_match(read_pgm(a_path), read_pgm(b_path))
    diff = np.abs(a.astype(np.int16) - b)
    ink_a = 100 * (255 - a.astype(np.float64)).mean() / 255
    ink_b = 100 * (255 - b.astype(np.float64)).mean() / 255
    differ = 100 * (diff >= 128).mean()
    print(f"| {label} | {ink_a:.3f} | {ink_b:.3f} | {diff.mean():.3f} | {differ:.3f} |")

    h, w = a.shape
    step = max(1, round(w / (210 / 25.4 * 100)))  # about 100 dpi
    small = [Image.fromarray(np.ascontiguousarray(x[::step, ::step]))
             for x in (a, b, (255 - np.minimum(diff, 255)).astype(np.uint8))]
    sheet = Image.new("L", (sum(s.width for s in small) + 20, small[0].height), 128)
    x = 0
    for s in small:
        sheet.paste(s, (x, 0))
        x += s.width + 10
    sheet.save(out + ".png")

    # the lines of text (tools/make_test_pdf.py), first 40 % of the width
    t0 = int(h * (0.52 if h > w else 0.75))
    t1 = int(h * (0.64 if h > w else 0.93))
    crop = [Image.fromarray(np.ascontiguousarray(x[t0:t1, : int(w * 0.4)])) for x in (a, b)]
    text = Image.new("L", (crop[0].width, crop[0].height * 2 + 10), 128)
    text.paste(crop[0], (0, 0))
    text.paste(crop[1], (0, crop[0].height + 10))
    text.save(out + "-text.png")


if __name__ == "__main__":
    main()
