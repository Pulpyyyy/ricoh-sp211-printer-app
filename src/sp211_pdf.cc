/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * PDF pages rendered in 8-bit gray with poppler's C++ interface,
 * poppler-cpp (see src/sp211_pdf.h).
 *
 * poppler-cpp rather than poppler-glib: it renders with poppler's own
 * Splash rasterizer straight into 8-bit gray, and needs nothing but
 * libpoppler, which needs FreeType, Fontconfig, libjpeg and zlib. poppler-glib
 * renders through cairo, in RGB only, and brings GLib, cairo and pixman:
 * several megabytes more on a router, where OpenWrt's feeds have neither
 * cairo nor poppler.
 */
#include "sp211_pdf.h"

#include <poppler-document.h>
#include <poppler-global.h>
#include <poppler-image.h>
#include <poppler-page-renderer.h>
#include <poppler-page.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

struct sp211_pdf {
  poppler::document *doc;
};

namespace {

/* Largest band of a page rendered at once, in bytes: about a quarter of an
 * A4 page at 600 dpi. Each band runs the page's drawing again, so smaller
 * bands cost more time. */
const size_t BAND_BYTES = 8u << 20;

void set_error(char *error, size_t size, const char *message) {
  if (error && size) std::snprintf(error, size, "%s", message);
}

int own_rotation(const poppler::page &p) {
  switch (p.orientation()) {
  case poppler::page::landscape:
    return 90;
  case poppler::page::upside_down:
    return 180;
  case poppler::page::seascape:
    return 270;
  default:
    return 0;
  }
}

} // namespace

extern "C" sp211_pdf *sp211_pdf_open(const char *path, char *error, size_t errorsize) {
  try {
    if (!poppler::page_renderer::can_render()) {
      set_error(error, errorsize, "poppler was built without its rasterizer");
      return nullptr;
    }
    poppler::document *doc = poppler::document::load_from_file(path);
    if (!doc) {
      set_error(error, errorsize, "not a PDF file, or damaged");
      return nullptr;
    }
    if (doc->is_locked()) {
      delete doc;
      set_error(error, errorsize, "the document is protected by a password");
      return nullptr;
    }
    if (doc->pages() < 1) {
      delete doc;
      set_error(error, errorsize, "the document has no page");
      return nullptr;
    }
    sp211_pdf *pdf = new sp211_pdf;
    pdf->doc = doc;
    return pdf;
  } catch (...) {
    set_error(error, errorsize, "out of memory");
    return nullptr;
  }
}

extern "C" void sp211_pdf_close(sp211_pdf *pdf) {
  if (!pdf) return;
  delete pdf->doc;
  delete pdf;
}

extern "C" int sp211_pdf_pages(const sp211_pdf *pdf) { return pdf ? pdf->doc->pages() : 0; }

extern "C" int sp211_pdf_place(const sp211_pdf *pdf, int page, const sp211_pdf_sheet *sheet,
                               sp211_pdf_placement *place) {
  if (!pdf || page < 1 || page > pdf->doc->pages()) return -1;
  if (!sheet->xres || !sheet->yres || sheet->left + sheet->right >= sheet->width ||
      sheet->top + sheet->bottom >= sheet->height)
    return -1;
  try {
    std::unique_ptr<poppler::page> p(pdf->doc->create_page(page - 1));
    if (!p) return -1;
    poppler::rectf box = p->page_rect(poppler::crop_box);
    double pw = box.width(), ph = box.height(); /* points, before /Rotate */
    if (!(pw > 0 && ph > 0)) return -1;
    place->page_rotate = own_rotation(*p);
    if (place->page_rotate == 90 || place->page_rotate == 270) std::swap(pw, ph);

    /* a landscape page on a portrait sheet, or the other way round */
    place->rotate = (pw != ph && (pw > ph) != (sheet->width > sheet->height)) ? 270 : 0;
    if (place->rotate) std::swap(pw, ph);

    int iw = (int)(sheet->width - sheet->left - sheet->right);
    int ih = (int)(sheet->height - sheet->top - sheet->bottom);
    double w1 = pw * sheet->xres / 72.0, h1 = ph * sheet->yres / 72.0; /* actual size, pixels */
    sp211_pdf_scaling scaling = sheet->scaling;
    if (scaling == SP211_PDF_AUTO)
      scaling = w1 > iw + 0.5 || h1 > ih + 0.5 ? SP211_PDF_FIT : SP211_PDF_NONE;
    place->scaling = scaling;
    if (scaling == SP211_PDF_FIT)
      place->scale = std::min(iw / w1, ih / h1);
    else if (scaling == SP211_PDF_FILL)
      place->scale = std::max(sheet->width / w1, sheet->height / h1);
    else
      place->scale = 1.0;
    /* rounded as poppler rounds the size of a page it renders */
    place->w = std::max(1, (int)(w1 * place->scale + 0.5));
    place->h = std::max(1, (int)(h1 * place->scale + 0.5));

    if (scaling == SP211_PDF_FILL) {
      place->x = ((int)sheet->width - place->w) / 2;
      place->y = ((int)sheet->height - place->h) / 2;
    } else {
      place->x = (int)sheet->left + (iw - place->w) / 2;
      place->y = (int)sheet->top + (ih - place->h) / 2;
    }
    return 0;
  } catch (...) {
    return -1;
  }
}

extern "C" int sp211_pdf_render(const sp211_pdf *pdf, int page, const sp211_pdf_sheet *sheet,
                                const sp211_pdf_placement *place, sp211_pdf_line_cb cb,
                                void *data) {
  if (!pdf || page < 1 || page > pdf->doc->pages() || !sheet->width) return -1;
  try {
    std::unique_ptr<poppler::page> p(pdf->doc->create_page(page - 1));
    if (!p) return -1;
    poppler::page_renderer renderer;
    renderer.set_image_format(poppler::image::format_gray8);
    renderer.set_paper_color(0xffffffff);
    renderer.set_render_hints(0); /* no antialiasing, no font hinting */
    const double xres = sheet->xres * place->scale, yres = sheet->yres * place->scale;
    const poppler::rotation_enum rotate =
        place->rotate == 270 ? poppler::rotate_270 : poppler::rotate_0;

    /* the part of the page on the sheet, in pixels of the rendered page */
    const int px0 = std::max(0, -place->x);
    const int px1 = std::min(place->w, (int)sheet->width - place->x);
    const int py0 = std::max(0, -place->y);
    const int py1 = std::min(place->h, (int)sheet->height - place->y);
    const int cols = px1 - px0;
    const int band = cols > 0 ? (int)std::max<size_t>(1, BAND_BYTES / (size_t)cols) : 0;

    std::vector<unsigned char> line(sheet->width);
    poppler::image img;
    int img_y = 0, img_rows = 0; /* rows of the page the band holds */
    for (unsigned y = 0; y < sheet->height; y++) {
      std::fill(line.begin(), line.end(), 255);
      const int py = (int)y - place->y; /* row of the rendered page */
      if (cols > 0 && py >= py0 && py < py1) {
        if (py >= img_y + img_rows) {
          const int rows = std::min(band, py1 - py);
          img = renderer.render_page(p.get(), xres, yres, px0, py, cols, rows, rotate);
          if (!img.is_valid() || img.format() != poppler::image::format_gray8 ||
              img.width() < 1 || img.height() < 1)
            return -1;
          img_y = py;
          img_rows = std::min(rows, img.height());
        }
        const unsigned char *src = reinterpret_cast<const unsigned char *>(img.const_data()) +
                                   (size_t)(py - img_y) * (size_t)img.bytes_per_row();
        std::memcpy(&line[(size_t)(place->x + px0)], src, (size_t)std::min(cols, img.width()));
      }
      if (!cb(data, y, line.data())) return 1;
    }
    return 0;
  } catch (...) {
    return -1;
  }
}
