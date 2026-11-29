/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * PDF documents rendered for the printer with poppler (src/sp211_pdf.cc),
 * built only with PDF support (HAVE_POPPLER, "make PDF=yes"). No PAPPL here:
 * the unit test (tests/test_pdf.c) uses it as the application does.
 *
 * Each page is rendered in 8-bit gray, 255 for white, as a PWG raster in
 * sgray_8 carries it, on a sheet of the job's size and resolution. The
 * application gives the sheet's lines to the same raster callbacks as a
 * raster sent by a client.
 *
 * Placement of a page on the sheet (sp211_pdf_place()):
 *   - a landscape page on a portrait sheet (or the other way round) is turned
 *     90 degrees counter-clockwise, as IPP's "landscape"; the page's own
 *     /Rotate is applied first. orientation-requested is not used: a PDF
 *     page has its own orientation;
 *   - print-scaling: "fit" scales the page into the imageable area (the sheet
 *     less its margins), "fill" covers the whole sheet and crops what goes
 *     over, "none" prints it at its actual size, cropped if needed. "auto"
 *     and "auto-fit" are "fit" for a page larger than the imageable area,
 *     "none" otherwise. The page is centered in the imageable area ("fill":
 *     on the sheet).
 * Antialiasing is off: at 600 dpi the printer's own halftoning makes the
 * edges, and the output is the same on every machine.
 */
#ifndef SP211_PDF_H
#define SP211_PDF_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct sp211_pdf sp211_pdf;

typedef enum {
  SP211_PDF_AUTO, /* "auto" and "auto-fit" */
  SP211_PDF_FIT,
  SP211_PDF_FILL,
  SP211_PDF_NONE,
} sp211_pdf_scaling;

/* The sheet a page is printed on. */
typedef struct {
  unsigned width, height;            /* pixels */
  unsigned xres, yres;               /* pixels per inch */
  unsigned left, top, right, bottom; /* margins, pixels: the rest is the imageable area */
  sp211_pdf_scaling scaling;
} sp211_pdf_sheet;

/* Where a page goes on the sheet. */
typedef struct {
  int rotate;              /* degrees clockwise added to the page's own /Rotate: 0 or 270 */
  int page_rotate;         /* the page's own /Rotate: 0, 90, 180 or 270 */
  sp211_pdf_scaling scaling; /* the one applied: SP211_PDF_FIT, _FILL or _NONE */
  double scale;            /* 1 for the actual size */
  int x, y;                /* top left corner of the page on the sheet, pixels;
                            * negative when the page is cropped */
  int w, h;                /* size of the rendered page, pixels */
} sp211_pdf_placement;

/* Receives each line of the sheet, from top to bottom: y, then width gray
 * values (255 = white). Returns 0 to stop the rendering. */
typedef int (*sp211_pdf_line_cb)(void *data, unsigned y, const unsigned char *line);

/* Opens a PDF file. Returns NULL with a message in error if it cannot be
 * read, is encrypted with a password, or has no page. */
sp211_pdf *sp211_pdf_open(const char *path, char *error, size_t errorsize);
void sp211_pdf_close(sp211_pdf *pdf);

int sp211_pdf_pages(const sp211_pdf *pdf);

/* Placement of page (from 1) on sheet. Returns 0, or -1 for a page that
 * cannot be read or a sheet without imageable area. */
int sp211_pdf_place(const sp211_pdf *pdf, int page, const sp211_pdf_sheet *sheet,
                    sp211_pdf_placement *place);

/* Renders page (from 1) as placed by sp211_pdf_place() and gives every line
 * of the sheet to cb, white outside the page. The page is rendered in bands
 * of a few megabytes, so that memory does not grow with the resolution.
 * Returns 0 once every line is given, 1 when cb stopped the rendering, -1 if
 * poppler cannot render the page or memory runs out. */
int sp211_pdf_render(const sp211_pdf *pdf, int page, const sp211_pdf_sheet *sheet,
                     const sp211_pdf_placement *place, sp211_pdf_line_cb cb, void *data);

#ifdef __cplusplus
}
#endif

#endif
