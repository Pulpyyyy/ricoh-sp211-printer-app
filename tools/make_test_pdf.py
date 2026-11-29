#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Writes a small test PDF, the same bytes every time.

    python3 tools/make_test_pdf.py OUT.pdf

Page 1, A4 portrait, and page 2, A4 landscape, hold what shows the
differences between two renderers: text in Helvetica, one of the 14 standard
fonts that a PDF does not embed (the renderer takes a font of the machine),
at 6, 10 and 24 pt; lines from 0.1 to 2 pt wide; gray squares from 10 to
100 % ink; marks 6 mm from each edge, inside the 12 pt margins.
"""
import sys


def page_content(w, h, label):
    ops = []
    # marks in the four corners, 6 mm (17 pt) from the edges
    for x, y in ((17, 17), (w - 27, 17), (17, h - 27), (w - 27, h - 27)):
        ops.append(f"0 g {x} {y} 10 10 re f")
    # gray squares, 10 % to 100 % ink
    for i in range(10):
        ops.append(f"{1 - (i + 1) / 10:.2f} g {60 + i * 45} {h - 160} 40 40 re f")
    # lines from 0.1 to 2 pt
    for i, lw in enumerate((0.1, 0.25, 0.5, 1, 2)):
        y = h - 220 - i * 20
        ops.append(f"0 G {lw} w 60 {y} m {w - 60} {y} l S")
    # a thin grid, 1 mm apart
    ops.append("0 G 0.2 w")
    for i in range(21):
        ops.append(f"{60 + i * 2.835:.3f} {h - 420} m {60 + i * 2.835:.3f} {h - 363.3} l S")
        ops.append(f"60 {h - 420 + i * 2.835:.3f} m 116.7 {h - 420 + i * 2.835:.3f} l S")
    # text
    y = h - 470
    for size in (6, 10, 24):
        ops.append(f"BT /F1 {size} Tf 0 g 60 {y} Td ({label}: The quick brown fox jumps "
                   f"over the lazy dog 0123456789) Tj ET")
        y -= size * 2.2
    return "\n".join(ops).encode("ascii")


def main():
    out = sys.argv[1]
    pages = [(595, 842, "A4 portrait"), (842, 595, "A4 landscape")]
    objs = []  # bodies of objects 1..n
    objs.append(b"<< /Type /Catalog /Pages 2 0 R >>")
    kids = " ".join(f"{4 + 2 * i} 0 R" for i in range(len(pages)))
    objs.append(f"<< /Type /Pages /Kids [{kids}] /Count {len(pages)} >>".encode())
    objs.append(b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>")
    for i, (w, h, label) in enumerate(pages):
        content = page_content(w, h, label)
        objs.append(f"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 {w} {h}] "
                    f"/Resources << /Font << /F1 3 0 R >> >> /Contents {5 + 2 * i} 0 R >>".encode())
        objs.append(b"<< /Length %d >>\nstream\n" % len(content) + content + b"\nendstream")
    data = bytearray(b"%PDF-1.4\n")
    offsets = []
    for n, body in enumerate(objs, 1):
        offsets.append(len(data))
        data += b"%d 0 obj\n" % n + body + b"\nendobj\n"
    xref = len(data)
    data += b"xref\n0 %d\n0000000000 65535 f \n" % (len(objs) + 1)
    for off in offsets:
        data += b"%010d 00000 n \n" % off
    data += b"trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%d\n%%%%EOF\n" % (len(objs) + 1, xref)
    with open(out, "wb") as f:
        f.write(data)


if __name__ == "__main__":
    main()
