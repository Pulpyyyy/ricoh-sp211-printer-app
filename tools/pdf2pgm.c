/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Renders a PDF document as the application's PDF filter would
 * (src/sp211_pdf.h), on A4 sheets with the printer's 12 pt margins, and
 * writes each sheet as a PGM image (255 = white). A tool to compare the PDF
 * filter with other renderers (.github/workflows/pdf-compare.yml); it sends
 * nothing to a printer.
 *
 *   pdf2pgm FILE.pdf DPI auto|fit|fill|none OUT-PREFIX
 *
 * writes OUT-PREFIX-1.pgm, OUT-PREFIX-2.pgm... and prints, for each page, its
 * placement and the time it took.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "sp211_config.h"
#include "sp211_pdf.h"

typedef struct {
  FILE *f;
  unsigned width;
} out_t;

static int put_line(void *data, unsigned y, const unsigned char *line) {
  (void)y;
  out_t *o = data;
  return fwrite(line, 1, o->width, o->f) == o->width;
}

static double now(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec + ts.tv_nsec / 1e9;
}

int main(int argc, char *argv[]) {
  if (argc != 5) {
    fprintf(stderr, "usage: pdf2pgm FILE.pdf DPI auto|fit|fill|none OUT-PREFIX\n");
    return 2;
  }
  unsigned dpi = (unsigned)atoi(argv[2]);
  sp211_pdf_scaling scaling = !strcmp(argv[3], "fit")    ? SP211_PDF_FIT
                              : !strcmp(argv[3], "fill") ? SP211_PDF_FILL
                              : !strcmp(argv[3], "none") ? SP211_PDF_NONE
                                                         : SP211_PDF_AUTO;
  char error[256];
  sp211_pdf *pdf = sp211_pdf_open(argv[1], error, sizeof error);
  if (!pdf) {
    fprintf(stderr, "pdf2pgm: %s: %s\n", argv[1], error);
    return 1;
  }
  /* A4 (21000 x 29700 hundredths of mm), as PAPPL sizes the raster */
  sp211_pdf_sheet sheet;
  memset(&sheet, 0, sizeof sheet);
  sheet.width = (unsigned)(21000LL * dpi / 2540);
  sheet.height = (unsigned)(29700LL * dpi / 2540);
  sheet.xres = sheet.yres = dpi;
  sheet.left = sheet.right = sheet.top = sheet.bottom = SP211_MARGIN_PT * dpi / 72;
  sheet.scaling = scaling;

  int status = 0;
  for (int page = 1; page <= sp211_pdf_pages(pdf); page++) {
    sp211_pdf_placement place;
    if (sp211_pdf_place(pdf, page, &sheet, &place)) {
      fprintf(stderr, "pdf2pgm: page %d cannot be read\n", page);
      status = 1;
      continue;
    }
    char name[1024];
    snprintf(name, sizeof name, "%s-%d.pgm", argv[4], page);
    out_t o = {fopen(name, "wb"), sheet.width};
    if (!o.f) {
      perror(name);
      status = 1;
      break;
    }
    fprintf(o.f, "P5\n%u %u\n255\n", sheet.width, sheet.height);
    double t0 = now();
    int r = sp211_pdf_render(pdf, page, &sheet, &place, put_line, &o);
    double t = now() - t0;
    fclose(o.f);
    printf("page %d: sheet %ux%u at %u dpi, turned %d, scaling %s, %.1f %%, at %d,%d, %dx%d, "
           "%.2f s%s\n",
           page, sheet.width, sheet.height, dpi, place.rotate,
           place.scaling == SP211_PDF_FIT    ? "fit"
           : place.scaling == SP211_PDF_FILL ? "fill"
                                             : "none",
           100 * place.scale, place.x, place.y, place.w, place.h, t, r ? " FAILED" : "");
    if (r) status = 1;
  }
  sp211_pdf_close(pdf);
  return status;
}
