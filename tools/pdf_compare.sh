#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Compares the PDF filter (poppler, src/sp211_pdf.cc) with Ghostscript, which
# CUPS's gstoraster filter runs on a client to turn a PDF into raster: the
# same test PDF (tools/make_test_pdf.py) at 600 and 1200 dpi, both at actual
# size, then the time, the memory and the pixels. Nothing is sent to a
# printer.
#
#   sh tools/pdf_compare.sh [OUT-DIR]
#
# Needs make, gcc, g++, libpoppler-cpp-dev, ghostscript, python3 with numpy
# and Pillow, and GNU time (/usr/bin/time). Prints a Markdown report and
# writes the images (PGM and PNG) to OUT-DIR, build/pdf-compare by default.
# Ghostscript renders without antialiasing, as the filter does; the client's
# own steps before it (pdftopdf, the options of the queue) are left out.

set -eu
OUT=${1:-build/pdf-compare}
mkdir -p "$OUT"
make build/pdf2pgm >&2
python3 tools/make_test_pdf.py "$OUT/test.pdf"

# runs a command, keeps its output in $OUT/LABEL.log, and "seconds, KB" in $M
measure() {
  label=$1
  shift
  /usr/bin/time -f "%e s, %M KB" -o "$OUT/$label.time" "$@" > "$OUT/$label.log"
  M=$(cat "$OUT/$label.time")
}

ROWS=$OUT/rows.md
: > "$ROWS"
TIMES=$OUT/times.md
: > "$TIMES"
for dpi in 600 1200; do
  measure "poppler$dpi" ./build/pdf2pgm "$OUT/test.pdf" "$dpi" none "$OUT/poppler$dpi"
  echo "| $dpi dpi | poppler (filter) | $M |" >> "$TIMES"
  measure "gs$dpi" gs -q -dSAFER -dBATCH -dNOPAUSE -sDEVICE=pgmraw -r"$dpi" \
    -dTextAlphaBits=1 -dGraphicsAlphaBits=1 -sOutputFile="$OUT/gs$dpi-%d.pgm" "$OUT/test.pdf"
  echo "| $dpi dpi | Ghostscript | $M |" >> "$TIMES"
  for page in 1 2; do
    python3 tools/compare_pgm.py "$OUT/gs$dpi-$page.pgm" "$OUT/poppler$dpi-$page.pgm" \
      "page $page, $dpi dpi" "$OUT/page$page-$dpi" >> "$ROWS"
  done
done
./build/pdf2pgm "$OUT/test.pdf" 600 auto "$OUT/auto" > "$OUT/auto.log"
rm -f "$OUT"/auto-*.pgm

cat <<EOF
## PDF filter (poppler) against Ghostscript

Test PDF: tools/make_test_pdf.py, 2 A4 pages (portrait, landscape), text in
Helvetica (not embedded), lines of 0.1 to 2 pt, gray squares.

Helvetica is drawn by poppler with: $(fc-match Helvetica 2>/dev/null || echo unknown)

### Time and memory, both pages

| resolution | renderer | time, peak memory |
|---|---|---|
$(cat "$TIMES")

### Pixels, Ghostscript (A) against poppler (B), actual size

"differ": black against white (a difference of 128 or more).

| page | ink A % | ink B % | mean difference (0-255) | pixels that differ % |
|---|---|---|---|---|
$(cat "$ROWS")

### Where the filter puts the pages with print-scaling=auto (600 dpi)

\`\`\`
$(cat "$OUT/auto.log")
\`\`\`
EOF
