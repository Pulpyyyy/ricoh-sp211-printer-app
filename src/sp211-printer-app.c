/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * sp211-printer-app - IPP Everywhere Printer Application for the Ricoh SP 211.
 *
 * Built on PAPPL: PAPPL is the IPP server (IPP Everywhere, AirPrint, Mopria,
 * DNS-SD, web interface, spooling) and turns the documents it accepts into
 * raster lines. This file only describes the printer and turns those lines
 * into the printer's "lilo2" stream with the shared encoder (src/lilo2.c).
 *
 * The printer's status is read over USB with vendor control requests
 * (src/sp211_usb.c), between jobs: toner level (printer-supply, marker-*),
 * toner-low, toner-empty, offline (the queue is then stopped until the
 * printer answers again), the printer's own page counter, published as
 * printer-impressions-completed, and its firmware version, published first
 * in printer-firmware-string-version.
 *
 * During a job and after its data is sent, the status packets that the
 * printer sends on its bulk IN endpoint are read (src/sp211_track.h): out of
 * paper (media-empty, and media-needed while the job waits for paper), the
 * pages the printer has finished, and the end of the job. A job is only
 * completed once the printer has released it, so that a job the printer
 * holds (no paper, red LED) stays "processing" and auto power off waits for
 * it. Nothing is sent to the printer for this. A job whose data could not all
 * be sent, up to its last flush, is aborted (src/sp211_send.h). A stop of the
 * service while the printer holds a job aborts it at once, and keeps the jobs
 * waiting for the next start (src/sp211_restart.h). Not tried on the printer
 * yet.
 *
 * Toner save (the encoder halves the ink values) is a setting of the printer,
 * the vendor option "toner-save", off by default: a checkbox in the web
 * interface, "toner-save-default" over IPP. A job asks for it with
 * print-quality=draft; print-quality=high prints without it; with
 * print-quality=normal the job follows the setting (sp211_toner_save()).
 * Not tried on paper yet.
 *
 * A page is printed at 1200x600 dpi (the encoder's "hires" mode) when its
 * raster has 1200 dots per inch across, at 600x600 dpi otherwise; rasters of
 * 300 and 1200 lines per inch are brought to the printer's 600. Clients are
 * offered 600x600 (draft and normal) and 1200x1200 (high), see driver_cb().
 * Not tried on paper yet.
 *
 * With MQTT_HOST set, the printer is also published to Home Assistant over
 * MQTT, with a power switch that a plug can follow (src/sp211_mqtt.c).
 *
 *   sp211-printer-app server -o server-port=8632 -o spool-directory=DIR
 *   sp211-printer-app add -d NAME -m ricoh_sp211 -v DEVICE-URI
 *   sp211-printer-app --help
 *
 * PAPPL is under the Apache License 2.0, which is compatible with version 3
 * of the GNU GPL only: a binary linked with it is distributed under
 * GPL-3.0-or-later (see NOTICE.md).
 */

#include <errno.h>
#include <fcntl.h>
#include <pappl/pappl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

#include "lilo2.h"
#include "sp211_app.h"
#include "sp211_config.h"
#include "sp211_mqtt.h"
#include "sp211_restart.h"
#include "sp211_send.h"
#include "sp211_status.h"
#include "sp211_track.h"
#include "sp211_usb.h"
#include "sp211_usbdev.h"

#define VERSION SP211_APP_VERSION
#define DRIVER_NAME "ricoh_sp211"
#define DRIVER_DESC "Ricoh SP 211"
#define DEVICE_ID "MFG:RICOH;MDL:SP 211;"
#define TONER_SAVE "toner-save" /* the vendor option; PAPPL adds "-default" */

/* 12 pt margins on every side, as in the original CUPS driver, in hundredths
 * of mm (SP211_MARGIN_PT, in raster pixels: sp211_raster_layout_for()) */
#define MARGIN_HMM 423

typedef struct {
  const char *ipp; /* IPP keyword */
  const char *ppd; /* keyword of the original driver's PPD, which the lilo2 helpers take */
} map_t;

/* Paper sizes the printer accepts, with their IPP names. */
static const map_t sizes[] = {
  {"iso_a4_210x297mm", "A4"},       {"na_letter_8.5x11in", "Letter"},
  {"na_legal_8.5x14in", "Legal"},   {"iso_a5_148x210mm", "A5"},
  {"iso_a6_105x148mm", "A6"},       {"jis_b5_182x257mm", "B5"},
  {"na_invoice_5.5x8.5in", "HalfLetter"}, {"na_foolscap_8.5x13in", "Foolscap"},
};
static const map_t types[] = {
  {"stationery", "PlainRecycled"},           {"stationery-recycled", "Recycled"},
  {"stationery-heavyweight", "Thick"},       {"stationery-lightweight", "Thin"},
  {"stationery-letterhead", "Letterhead"},   {"stationery-preprinted", "Preprinted"},
  {"stationery-prepunched", "Prepunched"},   {"stationery-bond", "Bond"},
  {"stationery-colored", "Color"},           {"cardstock", "Cardstock"},
};
static const map_t sources[] = {{"main", "Tray1"}, {"manual", "Manual"}};

#define COUNT(a) (sizeof(a) / sizeof *(a))

static const char *map_lookup(const map_t *m, size_t n, const char *ipp) {
  for (size_t i = 0; ipp && i < n; i++)
    if (!strcmp(m[i].ipp, ipp)) return m[i].ppd;
  return NULL;
}

static pappl_pr_driver_t drivers[] = {{DRIVER_NAME, DRIVER_DESC, DEVICE_ID, NULL}};

/* ---- toner save ---------------------------------------------------------- */

bool sp211_app_get_toner_save(pappl_printer_t *printer) {
  /* a copy of the driver's attributes, where PAPPL keeps vendor defaults */
  ipp_t *attrs = papplPrinterGetDriverAttributes(printer);
  ipp_attribute_t *attr = ippFindAttribute(attrs, TONER_SAVE "-default", IPP_TAG_BOOLEAN);
  bool on = attr && ippGetBoolean(attr, 0);
  ippDelete(attrs);
  return on;
}

bool sp211_app_set_toner_save(pappl_printer_t *printer, bool on) {
  pappl_pr_driver_data_t data;
  if (!papplPrinterGetDriverData(printer, &data)) return false;
  cups_option_t *vendor = NULL;
  int num = (int)cupsAddOption(TONER_SAVE, on ? "true" : "false", 0, &vendor);
  /* the other defaults are written back unchanged; PAPPL saves its state */
  bool ok = papplPrinterSetDriverDefaults(printer, &data, num, vendor);
  cupsFreeOptions(num, vendor);
  return ok;
}

/* ---- one job ------------------------------------------------------------ */

/* A job followed on the printer through its status packets. */
typedef struct {
  sp211_track t;
  sp211_stream s;      /* status packets split across reads */
  int changed;         /* SP211_TRACK_CHANGED_* not published yet */
  bool said_paper_out; /* "out of paper" was logged */
  bool said_silent;    /* "no status while the printer holds the job" was logged */
  time_t now;          /* CLOCK_MONOTONIC seconds (mono_now()) */
} follow_t;

static bool wait_for_printer(pappl_job_t *job, pappl_device_t *device);
static void follow_start(pappl_job_t *job, follow_t *f);
static void follow_poll(pappl_job_t *job, pappl_device_t *device, follow_t *f);
static bool follow_to_end(pappl_job_t *job, pappl_device_t *device, follow_t *f);

typedef struct {
  lilo2_buf out;       /* encoded data not yet sent to the printer */
  lilo2_job hdr;       /* the job header; it goes out with the first page,
                        * whose resolution it gives */
  bool hdr_written;
  lilo2_page pg;       /* page being encoded */
  int pages;           /* pages started in the job (sp211_next_page_number()) */
  sp211_raster_layout layout; /* how the raster of this page is printed */
  unsigned x0, y0;     /* top left corner of the imageable area, in raster pixels */
  unsigned w;          /* imageable width, in raster pixels and in printed dots */
  unsigned rows;       /* imageable height, in raster lines */
  unsigned h;          /* imageable height, in printed lines (600 per inch) */
  unsigned lines;      /* printed lines given to the encoder for this page */
  bool pending;        /* ink holds the first of two raster lines that make one
                        * printed line, the other one not seen yet */
  unsigned char *ink;  /* the printed line being made: 8-bit ink values (255 = black) */
  unsigned char *row;  /* one raster line of the imageable area, as ink values */
  int toner_save;      /* chosen when the job starts, the same for all its pages */
  follow_t follow;     /* the job on the printer */
} job_data_t;

/* Data goes to the printer in pieces smaller than PAPPL's device write buffer
 * (8192 bytes). papplDeviceWrite() given more than the buffer holds first
 * flushes the buffer, even when it is empty, which sends a zero-length USB
 * transfer (PAPPL 1.3.1 to 1.4.12). The SP 211 then keeps the job without
 * printing it and refuses all further data until it is switched off.
 * Pieces smaller than the buffer are always buffered, and PAPPL only flushes
 * a buffer that holds data. Fixed upstream after 1.4.12 (PAPPL issue #434,
 * commit bc29de974); this can go once that fix is in the PAPPL used. */
#define SEND_PIECE 2048

static bool send_out(pappl_device_t *device, job_data_t *jd) {
  bool ok = true;
  for (size_t off = 0; ok && off < jd->out.len; off += SEND_PIECE) {
    size_t n = jd->out.len - off < SEND_PIECE ? jd->out.len - off : SEND_PIECE;
    ok = papplDeviceWrite(device, jd->out.d + off, n) == (ssize_t)n;
  }
  jd->out.len = 0;
  return ok;
}

static void free_job_data(pappl_job_t *job, job_data_t *jd) {
  if (!jd) return;
  lilo2_buf_free(&jd->out);
  free(jd->ink);
  free(jd->row);
  free(jd);
  papplJobSetData(job, NULL);
}

/* The job header goes out with the first page, or at the end of a job
 * without pages: it holds the resolution, which only the pages give (a
 * client's raster carries its own). */
static void write_job_header(job_data_t *jd) {
  if (jd->hdr_written) return;
  lilo2_job_header(&jd->out, &jd->hdr);
  jd->hdr_written = true;
}

static bool sp211_rstartjob(pappl_job_t *job, pappl_pr_options_t *options,
                            pappl_device_t *device) {
  /* before anything is sent: the printer may have been switched off and on
   * since an earlier job */
  if (!wait_for_printer(job, device)) return false;
  job_data_t *jd = calloc(1, sizeof *jd);
  if (!jd) return false;
  papplJobSetData(job, jd);

  lilo2_job *hdr = &jd->hdr;
  /* The printer makes the copies of a client's raster; PAPPL sends the page of
   * a JPEG or PNG image once for each copy (sp211_header_copies()). */
  const char *format = papplJobGetFormat(job);
  hdr->copies = sp211_header_copies(format, options->copies);
  papplLogJob(job, PAPPL_LOGLEVEL_INFO, "%s: copies %d, %d in the job header",
              format ? format : "?", options->copies, hdr->copies);
  /* options->vendor only holds the attributes the job carries, not the
   * printer's defaults */
  jd->toner_save = sp211_toner_save((int)options->print_quality,
                                    cupsGetOption(TONER_SAVE, options->num_vendor, options->vendor),
                                    sp211_app_get_toner_save(papplJobGetPrinter(job)));
  hdr->toner_save = jd->toner_save;
  papplLogJob(job, PAPPL_LOGLEVEL_INFO, "toner save %s (print-quality %s)",
              jd->toner_save ? "on" : "off",
              ippEnumString("print-quality", (int)options->print_quality));
  /* the job's own strings, which last as long as the job */
  hdr->title = papplJobGetName(job);
  hdr->user = papplJobGetUsername(job);
  time_t t = papplJobGetTimeCreated(job);
  struct tm lt;
  localtime_r(&t, &lt);
  hdr->ctime = (uint32_t)(t + lt.tm_gmtoff); /* the printer shows local time */
  follow_start(job, &jd->follow);
  return true;
}

static bool sp211_rstartpage(pappl_job_t *job, pappl_pr_options_t *options,
                             pappl_device_t *device, unsigned pappl_page) {
  (void)device;
  (void)pappl_page; /* its origin depends on the PAPPL version */
  job_data_t *jd = papplJobGetData(job);
  if (!jd) return false;
  int page = sp211_next_page_number(&jd->pages);
  const cups_page_header2_t *hd = &options->header;

  unsigned fw = hd->cupsWidth, fh = hd->cupsHeight;
  unsigned xres = hd->HWResolution[0], yres = hd->HWResolution[1];
  sp211_raster_layout *l = &jd->layout;
  if (!sp211_raster_layout_for(xres, yres, l)) {
    papplLogJob(job, PAPPL_LOGLEVEL_ERROR, "page %d: unsupported resolution %dx%d", page,
                (int)xres, (int)yres);
    return false;
  }
  /* 600 or 1200 dots across is a setting of the whole job */
  if (jd->hdr_written && l->hires != jd->hdr.hires) {
    papplLogJob(job, PAPPL_LOGLEVEL_ERROR,
                "page %d: %dx%d dpi, while the job started at %s dots per inch across", page,
                (int)xres, (int)yres, jd->hdr.hires ? "1200" : "600");
    return false;
  }

  /* The raster covers the whole sheet; the printer takes the imageable area.
   * Its lines may be printed twice (300 lines per inch) or two by two (1200
   * lines per inch): the printer prints 600 lines per inch. */
  jd->x0 = fw > 2 * l->margin_x ? l->margin_x : 0;
  jd->y0 = fh > 2 * l->margin_y ? l->margin_y : 0;
  jd->w = fw - 2 * jd->x0;
  jd->rows = fh - 2 * jd->y0;
  jd->h = (jd->rows * l->repeat + l->merge - 1) / l->merge;
  jd->lines = 0;
  jd->pending = false;

  free(jd->ink);
  free(jd->row);
  jd->ink = calloc(jd->w, 1);
  jd->row = calloc(jd->w, 1);
  if (!jd->ink || !jd->row) return false;

  /* The paper size is the one of the page received: a client that sends a
   * raster often leaves "media" out of the request, which then holds the
   * printer's default. */
  int width_hmm = (int)((long long)fw * 2540 / xres);
  int length_hmm = (int)((long long)fh * 2540 / yres);
  pwg_media_t *pwg = pwgMediaForSize(width_hmm, length_hmm);
  const char *size_name = pwg ? pwg->pwg : options->media.size_name;
  const char *size = map_lookup(sizes, COUNT(sizes), size_name);
  const char *type = map_lookup(types, COUNT(types), options->media.type);
  const char *source = map_lookup(sources, COUNT(sources), options->media.source);

  memset(&jd->pg, 0, sizeof jd->pg);
  jd->pg.width = jd->w;
  jd->pg.height = jd->h;
  jd->pg.page_w_pt = (unsigned)((long long)(pwg ? pwg->width : width_hmm) * 72 / 2540);
  jd->pg.page_h_pt = (unsigned)((long long)(pwg ? pwg->length : length_hmm) * 72 / 2540);
  jd->pg.paper = size ? lilo2_paper_code(size) : LILO2_PAPER_UNSPECIFIED;
  jd->pg.tray = lilo2_tray_code(source);
  jd->pg.media = lilo2_media_code(type);
  jd->pg.flags = LILO2_PAGE_NORMAL;
  jd->pg.pageno = page; /* from 1 */
  jd->pg.toner_save = jd->toner_save;

  papplLogJob(job, PAPPL_LOGLEVEL_INFO,
              "page %d: raster %dx%d at %dx%d dpi, %d bits, color space %d, size %s (%s), "
              "source %s, type %s, copies %d",
              page, (int)fw, (int)fh, (int)xres, (int)yres,
              (int)hd->cupsBitsPerPixel, (int)hd->cupsColorSpace, size_name, size ? size : "?",
              options->media.source, options->media.type, options->copies);

  if (!jd->hdr_written) {
    jd->hdr.hires = l->hires;
    papplLogJob(job, PAPPL_LOGLEVEL_INFO, "printing at %s dpi", l->hires ? "1200x600" : "600x600");
    write_job_header(jd);
  }
  return lilo2_page_begin(&jd->pg, &jd->out) == 0;
}

/* Gives the printed line in ink to the encoder. */
static void put_ink(job_data_t *jd) {
  lilo2_page_line(&jd->pg, jd->ink);
  jd->lines++;
}

static bool sp211_rwriteline(pappl_job_t *job, pappl_pr_options_t *options,
                             pappl_device_t *device, unsigned y, const unsigned char *line) {
  job_data_t *jd = papplJobGetData(job);
  if (!jd) return false;
  if (y < jd->y0 || y - jd->y0 >= jd->rows) return true; /* outside the imageable area */

  const cups_page_header2_t *hd = &options->header;
  const sp211_raster_layout *l = &jd->layout;
  /* 8 bits or more: the header never says 1 bit (see driver_cb()) */
  unsigned step = hd->cupsBitsPerPixel / 8; /* bytes per pixel */
  /* white-is-high spaces (sGray, W) store paper as 255 */
  int white_high = hd->cupsColorSpace == CUPS_CSPACE_SW || hd->cupsColorSpace == CUPS_CSPACE_W;
  unsigned r = y - jd->y0;               /* raster line in the imageable area */
  unsigned at = r * l->repeat / l->merge; /* the first printed line it makes */

  /* a first half whose second half did not come is printed alone */
  if (jd->pending && at != jd->lines) {
    put_ink(jd);
    jd->pending = false;
  }
  /* missing lines (none expected) are left white */
  while (jd->lines < at) {
    memset(jd->ink, 0, jd->w);
    put_ink(jd);
  }

  for (unsigned x = 0; x < jd->w; x++) {
    unsigned sx = x + jd->x0;
    if (sx >= hd->cupsWidth) { jd->row[x] = 0; continue; }
    unsigned v = line[sx * step];
    jd->row[x] = (unsigned char)(white_high ? 255 - v : v);
  }

  if (jd->pending) { /* second half: the higher ink value of the two lines */
    for (unsigned x = 0; x < jd->w; x++)
      if (jd->row[x] > jd->ink[x]) jd->ink[x] = jd->row[x];
    put_ink(jd);
    jd->pending = false;
  } else {
    memcpy(jd->ink, jd->row, jd->w);
    if (l->merge == 2 && r % 2 == 0)
      jd->pending = true;
    else
      for (unsigned i = 0; i < l->repeat; i++) put_ink(jd);
  }

  /* keep the buffer small: send each band once the encoder has written it */
  if (jd->out.len >= 65536) return send_out(device, jd);
  return true;
}

static bool sp211_rendpage(pappl_job_t *job, pappl_pr_options_t *options,
                           pappl_device_t *device, unsigned page) {
  (void)options;
  (void)page;
  job_data_t *jd = papplJobGetData(job);
  if (!jd) return false;
  if (jd->pending) { /* the last line of an odd number of raster lines */
    put_ink(jd);
    jd->pending = false;
  }
  memset(jd->ink, 0, jd->w);
  while (jd->lines < jd->h) put_ink(jd); /* the encoder needs every line of the page */
  lilo2_page_end(&jd->pg);
  if (!send_out(device, jd)) return false;
  follow_poll(job, device, &jd->follow); /* between pages, every few seconds */
  return true;
}

static bool sp211_rendjob(pappl_job_t *job, pappl_pr_options_t *options,
                          pappl_device_t *device) {
  (void)options;
  job_data_t *jd = papplJobGetData(job);
  if (!jd) return false;
  write_job_header(jd); /* a job without pages */
  lilo2_job_end(&jd->out);
  bool ok = send_out(device, jd);
  /* completed only once the printer has released the job */
  ok = follow_to_end(job, ok ? device : NULL, &jd->follow) && ok;
  free_job_data(job, jd);
  return ok;
}

#define COPY_BUFFER 65536

/* A document already in the printer's own format is sent unchanged, so neither
 * print-quality nor the toner save setting applies to it. The buffer is on the
 * heap: this runs in a job thread, and musl gives a thread 128 KB of stack by
 * default. */
static bool sp211_printfile(pappl_job_t *job, pappl_pr_options_t *options,
                            pappl_device_t *device) {
  (void)options;
  if (!wait_for_printer(job, device)) return false; /* as in sp211_rstartjob() */
  FILE *f = fopen(papplJobGetFilename(job), "rb");
  if (!f) return false;
  unsigned char *buf = malloc(COPY_BUFFER);
  follow_t *follow = calloc(1, sizeof *follow);
  if (!buf || !follow) {
    free(buf);
    free(follow);
    fclose(f);
    return false;
  }
  follow_start(job, follow);
  size_t n;
  bool ok = true;
  while (ok && (n = fread(buf, 1, COPY_BUFFER, f)) > 0)
    ok = papplDeviceWrite(device, buf, n) == (ssize_t)n;
  free(buf);
  fclose(f);
  /* completed only once the printer has released the job */
  ok = follow_to_end(job, ok ? device : NULL, follow) && ok;
  free(follow);
  return ok;
}

/* ---- printer status ---------------------------------------------------- */

#define STATUS_MIN_INTERVAL 30 /* seconds between two reads asked by clients */
#define STATUS_TIMER 60        /* seconds between two reads without any client */
#define STATUS_TICK 5          /* the timer's period; also the read period while polling soon */
#define POLL_SOON_SECONDS 180  /* how long sp211_app_poll_soon() lasts */

/* One printer per application: the state below is shared, under status_lock. */
static pthread_mutex_t status_lock = PTHREAD_MUTEX_INITIALIZER;
static time_t status_last;       /* last read attempt */
static time_t poll_until;        /* read every STATUS_TICK seconds until then */
static bool misfeeds_due = true; /* read the misfeed counters at the next read */
static sp211_app_status app_status = {.toner_percent = -1};
static int offline_reads;        /* consecutive reads that found no printer, whoever asked */
/* We stopped the queue because the printer could not be reached; also kept in
 * STATE-FILE.offline (src/sp211_restart.h). Read back by system_cb(), then
 * used by status_timer() only. */
static bool stopped_offline;
/* that stop, while it waits for a job to end; status_timer() only, and not
 * kept across a restart, after which no job is processing */
static sp211_pending_stop pending_stop;

static char state_file[1024]; /* PAPPL's state file, set by system_cb() */

void sp211_app_get_status(sp211_app_status *st) {
  pthread_mutex_lock(&status_lock);
  *st = app_status;
  pthread_mutex_unlock(&status_lock);
}

void sp211_app_poll_soon(void) {
  pthread_mutex_lock(&status_lock);
  poll_until = time(NULL) + POLL_SOON_SECONDS;
  pthread_mutex_unlock(&status_lock);
}

/* ---- the job on the printer ----------------------------------------------
 * The printer sends a status packet every 3.5 s while its bulk IN endpoint is
 * read: between the pages of a job (every SP211_TRACK_SEND_READ_EVERY s) and
 * after its last byte, until the printer has released the job. Each read
 * waits about one second (src/sp211_usbdev.c). Only reads: nothing is sent.
 * A printer that sends nothing (no read endpoint) finishes its jobs once
 * their data is sent, as before. Not tried on the printer yet. */

#define FOLLOW_READ 512 /* bytes per read: up to 8 packets */

/* Seconds of a clock that NTP does not move: the tracking's delays. */
static time_t mono_now(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec;
}

static void sleep_seconds(int s) {
  struct timespec ts = {s, 0};
  nanosleep(&ts, NULL);
}

/* The end of the service. PAPPL (1.3.1 to 1.4.13) catches SIGTERM and SIGINT
 * in papplSystemRun() and keeps them to itself: papplSystemIsRunning() stays
 * true while it waits, up to 60 s, for the active jobs to end, and
 * papplSystemIsShutdown() only knows a Shutdown-System request (and the end
 * of papplSystemRun()). A job followed on the printer would then hold the
 * stop for 60 s and be saved as processing. So the two signals are chained
 * once PAPPL's handlers are in place: papplSystemRun() installs them as the
 * server starts, and every check below tries again until they are there
 * (status_timer() runs 5 s after the start). Ours notes the signal, then
 * calls PAPPL's. Read from the sources of PAPPL 1.3.1 and 1.4.13 (system.c),
 * not tried on a running service yet. */
static volatile sig_atomic_t stop_signal;
static void (*pappl_sigterm)(int), (*pappl_sigint)(int);

static void on_stop_signal(int sig) {
  stop_signal = 1;
  void (*h)(int) = sig == SIGINT ? pappl_sigint : pappl_sigterm;
  if (h) h(sig);
}

static bool is_handler(const struct sigaction *sa) {
  return !(sa->sa_flags & SA_SIGINFO) && sa->sa_handler != SIG_DFL && sa->sa_handler != SIG_IGN &&
         sa->sa_handler != on_stop_signal;
}

/* Chains SIGTERM and SIGINT once PAPPL has set its handlers; does nothing
 * before, and after it has done it. */
static void hook_stop_signals(void) {
  static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
  static bool hooked;
  pthread_mutex_lock(&lock);
  struct sigaction term, intr;
  if (!hooked && !sigaction(SIGTERM, NULL, &term) && !sigaction(SIGINT, NULL, &intr) &&
      is_handler(&term)) {
    struct sigaction sa = term;
    sa.sa_handler = on_stop_signal;
    pappl_sigterm = term.sa_handler;
    if (is_handler(&intr)) {
      pappl_sigint = intr.sa_handler;
      sigaction(SIGINT, &sa, NULL);
    }
    sigaction(SIGTERM, &sa, NULL);
    hooked = true;
  }
  pthread_mutex_unlock(&lock);
}

/* True once the service has been asked to stop (SIGTERM, SIGINT or a
 * Shutdown-System request). */
static bool service_stopping(pappl_system_t *system) {
  hook_stop_signals();
  return stop_signal || papplSystemIsShutdown(system);
}

/* A job ends, or is not sent, while the service stops. PAPPL then starts
 * the next job waiting at once, and would send it to a printer that may
 * still hold this one: when jobs wait, the queue is stopped instead, so that
 * they stay pending and are printed after the next start, and a marker file
 * says so. PAPPL 1.4 saves the queue as stopped, 1.3.1 as idle:
 * status_timer() resumes it at the next start when it finds the marker, in
 * both cases. Without the marker, the queue is left running: it would
 * otherwise stay stopped after the restart. Called twice for one job, it
 * only writes the marker and stops the queue again. */
static void hold_queue_for_stop(pappl_job_t *job) {
  pappl_printer_t *printer = papplJobGetPrinter(job);
  int active = papplPrinterGetNumberOfActiveJobs(printer);
  if (!sp211_restart_hold_queue(active, papplPrinterGetState(printer) == IPP_PSTATE_STOPPED)) return;
  char marker[sizeof state_file + 16];
  sp211_restart_marker_path(state_file, marker, sizeof marker);
  FILE *fp = fopen(marker, "w");
  if (!fp) {
    papplLogJob(job, PAPPL_LOGLEVEL_WARN, "Unable to create '%s'; the queue is not stopped.", marker);
    return;
  }
  fclose(fp);
  papplPrinterPause(printer);
  papplLogJob(job, PAPPL_LOGLEVEL_INFO,
              "The service is stopping: the queue is stopped so that the jobs waiting (%d) are not "
              "sent now; they are printed after the next start.",
              active - 1);
}

/* At the start of a job, before anything is sent: PAPPL keeps the device of
 * an earlier job open while jobs wait, and the printer may have been switched
 * off and on since (sp211_usbdev_reopen()). Waits for it as PAPPL does when
 * it opens a device, one try every 5 s, until the job is canceled or the
 * service stops. Meanwhile the printer is "offline", which lets auto power on
 * (MQTT) switch it on. A job that starts, or still waits, while the service
 * stops is not sent: it is aborted, and the queue stopped for the others. */
static bool wait_for_printer(pappl_job_t *job, pappl_device_t *device) {
  pappl_printer_t *printer = papplJobGetPrinter(job);
  pappl_system_t *system = papplPrinterGetSystem(printer);
  bool waited = false;
  if (service_stopping(system)) {
    /* PAPPL starts the jobs waiting while it stops; this one would be sent
     * to a printer that may still hold the last one, and be cut off */
    papplLogJob(job, PAPPL_LOGLEVEL_WARN, "The service is stopping; the job was not sent.");
    papplJobSetMessage(job, "Not sent: the service was stopping.");
    hold_queue_for_stop(job);
    return false;
  }
  while (!sp211_usbdev_reopen(device)) {
    if (!waited) {
      papplLogJob(job, PAPPL_LOGLEVEL_WARN,
                  "The printer was switched off or disconnected; waiting for it.");
      papplJobSetMessage(job, "Waiting for the printer to be switched on.");
      pthread_mutex_lock(&status_lock);
      app_status.online = false;
      app_status.have_paper = false;
      pthread_mutex_unlock(&status_lock);
      papplPrinterSetReasons(printer, PAPPL_PREASON_OFFLINE,
                             PAPPL_PREASON_MEDIA_EMPTY | PAPPL_PREASON_MEDIA_NEEDED);
      waited = true;
    }
    for (int i = 0; i < 5; i++) {
      if (papplJobIsCanceled(job)) return false;
      if (service_stopping(system)) {
        papplLogJob(job, PAPPL_LOGLEVEL_WARN,
                    "The service is stopping before the printer is back; the job was not sent.");
        papplJobSetMessage(job, "Not sent: the service stopped while waiting for the printer.");
        hold_queue_for_stop(job);
        return false;
      }
      sleep_seconds(1);
    }
  }
  if (waited) {
    papplLogJob(job, PAPPL_LOGLEVEL_INFO, "The printer is back.");
    papplJobSetMessage(job, "%s", "");
    pthread_mutex_lock(&status_lock);
    app_status.online = true;
    pthread_mutex_unlock(&status_lock);
    papplPrinterSetReasons(printer, PAPPL_PREASON_NONE, PAPPL_PREASON_OFFLINE);
  }
  return true;
}

static void follow_packet(const sp211_status *st, void *data) {
  follow_t *f = data;
  f->changed |= sp211_track_packet(&f->t, st, f->now);
}

/* One read of the status endpoint, about one second at most. */
static void follow_read(pappl_device_t *device, follow_t *f) {
  unsigned char buf[FOLLOW_READ];
  ssize_t n = papplDeviceRead(device, buf, sizeof buf);
  f->now = mono_now();
  if (n < 0) {
    f->changed |= sp211_track_read_failed(&f->t, f->now);
    return;
  }
  sp211_track_read_ok(&f->t, f->now);
  if (n > 0) sp211_stream_feed(&f->s, buf, (size_t)n, follow_packet, f);
  f->changed |= sp211_track_tick(&f->t, f->now);
}

/* Publishes what the packets said: printer-state-reasons, job-state-message,
 * the log, and the state shared with MQTT. ended: the job's tracking is over
 * (finished, canceled, or its data could not be sent). */
static void follow_publish(pappl_job_t *job, follow_t *f, bool ended) {
  pappl_printer_t *printer = papplJobGetPrinter(job);
  const sp211_track *t = &f->t;
  int changed = f->changed;
  f->changed = 0;

  int moved = SP211_TRACK_CHANGED_PAPER | SP211_TRACK_CHANGED_HELD | SP211_TRACK_CHANGED_PHASE;
  if ((t->have_status || t->phase == SP211_TRACK_LOST) && ((changed & moved) || ended)) {
    /* media-needed only while the job is followed; media-empty as the last
     * packet said; both unknown once the printer is gone */
    unsigned r = ended ? sp211_track_reasons(t) & ~SP211_TRACK_MEDIA_NEEDED : sp211_track_reasons(t);
    pappl_preason_t add = PAPPL_PREASON_NONE;
    if (r & SP211_TRACK_MEDIA_EMPTY) add |= PAPPL_PREASON_MEDIA_EMPTY;
    if (r & SP211_TRACK_MEDIA_NEEDED) add |= PAPPL_PREASON_MEDIA_NEEDED;
    papplPrinterSetReasons(printer, add, (PAPPL_PREASON_MEDIA_EMPTY | PAPPL_PREASON_MEDIA_NEEDED) & ~add);
  }
  if (changed || ended) {
    char msg[160];
    papplJobSetMessage(job, "%s", sp211_track_message(t, msg, sizeof msg));
  }

  if ((changed & SP211_TRACK_CHANGED_PAPER) && t->have_status) {
    if (t->paper_out && !f->said_paper_out) {
      papplLogJob(job, PAPPL_LOGLEVEL_WARN,
                  "The printer is out of paper: load paper in tray 1, then press the Start key.");
      f->said_paper_out = true;
    } else if (!t->paper_out && f->said_paper_out) {
      papplLogJob(job, PAPPL_LOGLEVEL_INFO, "The printer has paper again.");
      f->said_paper_out = false;
    }
  }
  if ((changed & SP211_TRACK_CHANGED_PRINTED) && t->printed)
    papplLogJob(job, PAPPL_LOGLEVEL_INFO, "The printer has printed %u page%s.", (unsigned)t->printed,
                t->printed == 1 ? "" : "s");
  if (changed & SP211_TRACK_CHANGED_PHASE) {
    if (t->phase == SP211_TRACK_PRINTING)
      papplLogJob(job, PAPPL_LOGLEVEL_INFO, "Data sent; waiting for the printer to finish the job.");
    else if (t->phase == SP211_TRACK_DONE)
      papplLogJob(job, PAPPL_LOGLEVEL_INFO, "The printer has finished the job.");
    else if (t->phase == SP211_TRACK_NO_STATUS)
      papplLogJob(job, PAPPL_LOGLEVEL_WARN,
                  "The printer sent no status; the job is taken as printed once sent.");
    else if (t->phase == SP211_TRACK_LOST)
      papplLogJob(job, PAPPL_LOGLEVEL_ERROR,
                  "The printer was switched off or disconnected while it held the job; the job is lost.");
    else if (t->phase == SP211_TRACK_UNSENT)
      papplLogJob(job, PAPPL_LOGLEVEL_ERROR, "%s", SP211_TRACK_MSG_UNSENT);
    else if (t->phase == SP211_TRACK_STOPPED)
      papplLogJob(job, PAPPL_LOGLEVEL_WARN,
                  "The service is stopping before the printer has finished the job: the job is "
                  "aborted, and the printer may still print it.");
  }

  bool following = !ended && !sp211_track_finished(t);
  pthread_mutex_lock(&status_lock);
  if (t->phase == SP211_TRACK_LOST) {
    app_status.have_paper = false;
  } else if (t->have_status) {
    app_status.have_paper = true;
    app_status.paper_out = t->paper_out;
  }
  app_status.job_held = following && t->have_status && t->held;
  app_status.needs_paper = following && sp211_track_needs_paper(t);
  app_status.tracked_job = following ? papplJobGetID(job) : 0;
  app_status.have_printed = following && t->printed;
  app_status.printed = following ? t->printed : 0;
  pthread_mutex_unlock(&status_lock);
}

static void follow_start(pappl_job_t *job, follow_t *f) {
  memset(f, 0, sizeof *f);
  sp211_track_start(&f->t, mono_now());
  follow_publish(job, f, false);
}

/* While the job's data is sent: one read every few seconds. The data goes on
 * being sent when the service stops (as PAPPL does): a job cut in the middle
 * would leave the printer with half of it. */
static void follow_poll(pappl_job_t *job, pappl_device_t *device, follow_t *f) {
  if (!sp211_track_read_due(&f->t, mono_now())) return;
  follow_read(device, f);
  follow_publish(job, f, false);
}

/* After the last byte: flushes the end of the job and checks that all of it
 * reached the printer, then reads the printer until it has released the job,
 * it goes away, the job is canceled or the service stops (within about two
 * seconds: one read, then the check). device NULL: the data could not be
 * sent. Nothing to wait for when the data did not all reach the printer.
 * Returns false when the job must be aborted: that, the printer lost it
 * (switched off while it held it), or the service stopped before the printer
 * had released it, which may still print it; never "completed" then, and
 * never printed again after the restart. */
static bool follow_to_end(pappl_job_t *job, pappl_device_t *device, follow_t *f) {
  pappl_system_t *system = papplPrinterGetSystem(papplJobGetPrinter(job));
  /* the end of the job is still in PAPPL's buffer */
  bool delivered = device && sp211_usbdev_flush(device);
  f->changed |= sp211_send_end(&f->t, delivered, mono_now());
  follow_publish(job, f, false);
  while (device && !sp211_track_finished(&f->t)) {
    if (papplJobIsCanceled(job)) {
      if (f->t.held)
        papplLogJob(job, PAPPL_LOGLEVEL_WARN,
                    "Canceled while the printer holds the job: it keeps it until its Start key is "
                    "pressed or it is switched off.");
      break;
    }
    if (service_stopping(system)) {
      f->changed |= sp211_track_stop(&f->t);
      break;
    }
    follow_read(device, f);
    if (sp211_track_silent(&f->t, f->now) && !f->said_silent) {
      papplLogJob(job, PAPPL_LOGLEVEL_WARN,
                  "No status from the printer for %d s while it holds the job; still waiting.",
                  SP211_TRACK_SILENCE);
      f->said_silent = true;
    }
    follow_publish(job, f, false);
    if (f->t.failures) sleep_seconds(1); /* a failed read returns at once */
  }
  /* however the job ends (released, canceled, lost, never sent): if the
   * service stops, PAPPL would start the next job at once */
  if (service_stopping(system)) hold_queue_for_stop(job);
  bool failed = sp211_track_failed(&f->t);
  follow_publish(job, f, true);
  return !failed;
}

static void set_toner(pappl_printer_t *printer, int level) {
  pappl_supply_t s;
  memset(&s, 0, sizeof s);
  s.color = PAPPL_SUPPLY_COLOR_BLACK;
  papplCopyString(s.description, "Black Toner", sizeof s.description);
  s.is_consumed = true;
  s.level = level; /* -1: unknown */
  s.type = PAPPL_SUPPLY_TYPE_TONER_CARTRIDGE;
  papplPrinterSetSupplies(printer, 1, &s);
}

typedef enum { STATUS_SKIPPED, STATUS_OFFLINE, STATUS_ONLINE } status_result_t;

/* Reads toner, page counter and firmware from the printer and publishes
 * them; the misfeed counters too (about 3 s more) at start-up and after the
 * page counter moved. Not while a job prints: reading the registers then has
 * not been tested. */
static status_result_t update_status(pappl_printer_t *printer, bool force) {
  if (papplPrinterGetState(printer) == IPP_PSTATE_PROCESSING) return STATUS_SKIPPED;
  time_t now = time(NULL);
  pthread_mutex_lock(&status_lock);
  if (!force && status_last && now - status_last < STATUS_MIN_INTERVAL) {
    pthread_mutex_unlock(&status_lock);
    return STATUS_SKIPPED;
  }
  status_last = now;
  app_status.read = true;
  app_status.last_read = now;

  sp211_counters c;
  sp211_counters_init(&c);
  if (!sp211_usb_read_counters(papplPrinterGetDeviceURI(printer), misfeeds_due, &c)) {
    /* switched off, unplugged, or no permission on the USB device */
    app_status.online = false;
    app_status.have_paper = false; /* known again at the next job */
    offline_reads++;
    papplPrinterSetReasons(printer, PAPPL_PREASON_OFFLINE,
                           PAPPL_PREASON_MEDIA_EMPTY | PAPPL_PREASON_MEDIA_NEEDED);
    pthread_mutex_unlock(&status_lock);
    return STATUS_OFFLINE;
  }
  app_status.online = true;
  offline_reads = 0;
  pappl_preason_t add = PAPPL_PREASON_NONE, remove = PAPPL_PREASON_OFFLINE;
  if (c.toner_percent >= 0) {
    app_status.toner_percent = c.toner_percent;
    set_toner(printer, c.toner_percent);
    if (c.toner_percent == 0) {
      add |= PAPPL_PREASON_TONER_EMPTY;
      remove |= PAPPL_PREASON_TONER_LOW;
    } else if (c.toner_percent <= SP211_TONER_LOW_PERCENT) {
      add |= PAPPL_PREASON_TONER_LOW;
      remove |= PAPPL_PREASON_TONER_EMPTY;
    } else {
      remove |= PAPPL_PREASON_TONER_LOW | PAPPL_PREASON_TONER_EMPTY;
    }
  }
  papplPrinterSetReasons(printer, add, remove);

  /* printer-impressions-completed follows the printer's own counter. PAPPL
   * also adds the pages of each job: the difference brings it back. */
  if (c.have_pages) {
    int delta = (int)c.page_counter - papplPrinterGetImpressionsCompleted(printer);
    if (delta) papplPrinterSetImpressionsCompleted(printer, delta);
    if (app_status.have_pages && c.page_counter != app_status.pages) misfeeds_due = true;
    app_status.have_pages = true;
    app_status.pages = c.page_counter;
  }
  if (c.have_misfeeds) {
    app_status.have_misfeeds = true;
    app_status.misfeeds = c.misfeed_total;
    misfeeds_due = false;
  }
  if (c.firmware[0]) papplCopyString(app_status.firmware, c.firmware, sizeof app_status.firmware);
  pthread_mutex_unlock(&status_lock);
  return STATUS_ONLINE;
}

static bool app_status_cb(pappl_printer_t *printer) {
  update_status(printer, false);
  return true;
}

/* Fills printer-firmware-string-version (shown by Home Assistant as the
 * device's firmware): the printer's firmware first, then this application.
 * PAPPL adds its own libraries after these. Takes the system lock for
 * writing: call it only where PAPPL holds no system lock, i.e. not from a
 * timer, which runs under the read lock. */
static void set_versions(pappl_system_t *system, const char *firmware) {
  pappl_version_t v[2];
  int n = 0;
  memset(v, 0, sizeof v);
  if (firmware && firmware[0]) {
    papplCopyString(v[n].name, DRIVER_DESC, sizeof v[n].name);
    papplCopyString(v[n].sversion, firmware, sizeof v[n].sversion);
    unsigned short *d = v[n].version; /* "V1.06" -> 1.6 */
    sscanf(firmware + (firmware[0] == 'V' || firmware[0] == 'v'), "%hu.%hu", d, d + 1);
    n++;
  }
  papplCopyString(v[n].name, "sp211-printer-app", sizeof v[n].name);
  papplCopyString(v[n].sversion, VERSION, sizeof v[n].sversion);
  sscanf(VERSION, "%hu.%hu.%hu", v[n].version, v[n].version + 1, v[n].version + 2);
  n++;
  papplSystemSetVersions(system, n, v);
}

typedef struct {
  bool due; /* read the printer now */
  pappl_printer_t *printer;
  status_result_t result;
} timer_read_t;

static void status_each_printer(pappl_printer_t *printer, void *data) {
  timer_read_t *t = data;
  if (t->printer || strcmp(papplPrinterGetDriverName(printer), DRIVER_NAME)) return;
  t->printer = printer;
  if (t->due) t->result = update_status(printer, true);
}

/* Resumes a queue that the application stopped. papplPrinterResume() does
 * not make PAPPL save its state: 1.4.13 could keep the queue saved as
 * stopped, and load it back so once the marker is gone. Writing a setting
 * back unchanged makes PAPPL save (src/sp211_restart.h). */
static void resume_queue(pappl_printer_t *printer) {
  papplPrinterResume(printer);
  papplPrinterSetMaxCompletedJobs(printer, papplPrinterGetMaxCompletedJobs(printer));
}

/* Records that the application holds the queue stopped, or not any more. */
static void set_stopped_offline(pappl_printer_t *printer, bool on) {
  if (stopped_offline == on) return;
  stopped_offline = on;
  char marker[sizeof state_file + 16];
  sp211_restart_offline_path(state_file, marker, sizeof marker);
  if (!sp211_restart_set_marker(marker, on))
    papplLogPrinter(printer, PAPPL_LOGLEVEL_WARN, "Unable to %s '%s': %s",
                    on ? "create" : "remove", marker, strerror(errno));
}

static sp211_queue_state queue_state(pappl_printer_t *printer) {
  ipp_pstate_t s = papplPrinterGetState(printer);
  if (s == IPP_PSTATE_PROCESSING) return SP211_QUEUE_PROCESSING;
  return s == IPP_PSTATE_STOPPED ? SP211_QUEUE_STOPPED : SP211_QUEUE_IDLE;
}

typedef struct {
  int processing; /* the ID of the job processing, 0 if none */
  bool waiting;   /* a job is pending */
} queue_jobs_t;

static void look_at_job(pappl_job_t *job, void *data) {
  queue_jobs_t *jobs = data;
  ipp_jstate_t s = papplJobGetState(job);
  if (s == IPP_JSTATE_PROCESSING)
    jobs->processing = papplJobGetID(job);
  else if (s == IPP_JSTATE_PENDING)
    jobs->waiting = true;
}

/* Reads the queue, then its jobs (the order matters: src/sp211_restart.h),
 * and follows a pending stop with them. */
static void look_at_queue(pappl_printer_t *printer, sp211_offline_input *in) {
  in->queue = queue_state(printer);
  queue_jobs_t jobs = {0, false};
  papplPrinterIterateActiveJobs(printer, look_at_job, &jobs, 1, 0);
  in->job_processing = jobs.processing != 0;
  in->lifted = sp211_restart_follow_stop(&pending_stop, in->queue, jobs.processing, jobs.waiting);
  in->stop_pending = pending_stop.on;
}

/* Stops the queue of a printer that cannot be reached, and resumes the queue
 * so stopped once it answers (sp211_restart_offline_step()). */
static void follow_reachability(pappl_printer_t *printer, bool stopping) {
  sp211_offline_input in = {.held = stopped_offline, .stopping = stopping};
  pthread_mutex_lock(&status_lock);
  in.read = app_status.read;
  in.online = app_status.online;
  in.offline_reads = offline_reads;
  pthread_mutex_unlock(&status_lock);
  look_at_queue(printer, &in);

  switch (sp211_restart_offline_step(&in)) {
    case SP211_OFFLINE_STOP:
      papplLogPrinter(printer, PAPPL_LOGLEVEL_INFO, "Printer not reachable, stopping the queue.");
      set_stopped_offline(printer, true); /* first: the process may end here */
      papplPrinterPause(printer);
      /* a job may have started just now: PAPPL then stops the queue when it
       * ends. The queue stays ours, and is left alone until then: resuming it
       * now would show it idle while it prints (src/sp211_restart.h) */
      pending_stop = (sp211_pending_stop){.on = true};
      look_at_queue(printer, &in);
      if (pending_stop.on)
        papplLogPrinter(printer, PAPPL_LOGLEVEL_INFO,
                        "A job has just started: the queue stops when it ends.");
      break;
    case SP211_OFFLINE_RESUME:
      papplLogPrinter(printer, PAPPL_LOGLEVEL_INFO, "Printer reachable again, resuming the queue.");
      /* first: a marker left behind could lift a later stop made by hand */
      set_stopped_offline(printer, false);
      resume_queue(printer);
      break;
    case SP211_OFFLINE_FORGET:
      set_stopped_offline(printer, false);
      break;
    case SP211_OFFLINE_NONE:
      break;
  }
}

/* Runs every STATUS_TICK seconds and reads the printer when nobody else did
 * for STATUS_TIMER seconds, or every tick while sp211_app_poll_soon() asked
 * for it. Reads also happen when clients ask for the printer's state
 * (app_status_cb(), every 30 s at most): whoever made them, two reads in a
 * row that cannot reach the printer stop it (jobs then wait in the queue),
 * and a read that reaches it again resumes it, also after a restart; a queue
 * that someone else stopped is left alone. PAPPL runs timers under the system
 * read lock, which pause, resume and the printer's setters do not take. */
static bool status_timer(pappl_system_t *system, void *data) {
  (void)data;
  static bool resume_checked;
  bool stopping = service_stopping(system); /* also chains the stop signals */
  time_t now = time(NULL);
  timer_read_t t = {false, NULL, STATUS_SKIPPED};
  pthread_mutex_lock(&status_lock);
  t.due = now - status_last >= STATUS_TIMER || (now < poll_until && now - status_last >= STATUS_TICK);
  pthread_mutex_unlock(&status_lock);
  papplSystemIteratePrinters(system, status_each_printer, &t);
  if (!t.printer) return true;

  if (!resume_checked && !stopping) {
    /* the queue stopped by hold_queue_for_stop() when the service last
     * stopped; here, the server runs: resuming it before would end the jobs
     * waiting at once (PAPPL starts them, cannot open the device while it
     * is not running, and takes them off the queue) */
    resume_checked = true;
    char marker[sizeof state_file + 16];
    sp211_restart_marker_path(state_file, marker, sizeof marker);
    if (!access(marker, F_OK)) {
      if (unlink(marker))
        papplLogPrinter(t.printer, PAPPL_LOGLEVEL_WARN, "Unable to remove '%s'.", marker);
      /* PAPPL 1.4 loads the queue back stopped. PAPPL 1.3.1 loads it back
       * idle, and starts no job until something else happens: resuming it
       * (state idle, then PAPPL looks for a job to start, in both versions)
       * starts the jobs waiting. Not while a job already prints: the queue
       * runs then, and PAPPL looks for the next job when it ends. */
      if (papplPrinterGetState(t.printer) != IPP_PSTATE_PROCESSING) {
        papplLogPrinter(t.printer, PAPPL_LOGLEVEL_INFO,
                        "Resuming the queue stopped when the service last stopped.");
        resume_queue(t.printer);
      }
    }
  }

  follow_reachability(t.printer, stopping);
  pthread_mutex_lock(&status_lock);
  app_status.stopped_offline = stopped_offline;
  pthread_mutex_unlock(&status_lock);
  return true;
}

/* ---- printer description ------------------------------------------------- */

static void set_media(pappl_media_col_t *m, const char *size, const char *source) {
  pwg_media_t *pwg = pwgMediaForPWG(size);
  memset(m, 0, sizeof *m);
  papplCopyString(m->size_name, size, sizeof m->size_name);
  if (pwg) {
    m->size_width = pwg->width;
    m->size_length = pwg->length;
  }
  m->bottom_margin = m->left_margin = m->right_margin = m->top_margin = MARGIN_HMM;
  papplCopyString(m->source, source, sizeof m->source);
  papplCopyString(m->type, "stationery", sizeof m->type);
}

static bool driver_cb(pappl_system_t *system, const char *driver_name, const char *device_uri,
                      const char *device_id, pappl_pr_driver_data_t *data, ipp_t **attrs,
                      void *cbdata) {
  (void)system;
  (void)device_uri;
  (void)device_id;
  (void)cbdata;
  if (strcmp(driver_name, DRIVER_NAME)) return false;

  /* Toner save, a boolean vendor option, off by default. The value saved in
   * the state file replaces this default when it is loaded. PAPPL itself
   * announces print-quality-supported: draft, normal and high. */
  if (!*attrs) *attrs = ippNew();
  ippAddBoolean(*attrs, IPP_TAG_PRINTER, TONER_SAVE "-supported", 1);
  ippAddBoolean(*attrs, IPP_TAG_PRINTER, TONER_SAVE "-default", 0);
  data->num_vendor = 1;
  data->vendor[0] = TONER_SAVE;

  data->printfile_cb = sp211_printfile;
  data->rstartjob_cb = sp211_rstartjob;
  data->rstartpage_cb = sp211_rstartpage;
  data->rwriteline_cb = sp211_rwriteline;
  data->rendpage_cb = sp211_rendpage;
  data->rendjob_cb = sp211_rendjob;
  data->status_cb = app_status_cb;
  data->format = "application/vnd.ricoh-lilo2";

  papplCopyString(data->make_and_model, DRIVER_DESC, sizeof data->make_and_model);
  data->ppm = 22;
  data->kind = PAPPL_KIND_DOCUMENT;
  data->has_supplies = true;

  data->color_supported = PAPPL_COLOR_MODE_AUTO | PAPPL_COLOR_MODE_MONOCHROME;
  data->color_default = PAPPL_COLOR_MODE_MONOCHROME;
  data->content_default = PAPPL_CONTENT_AUTO;
  data->quality_default = IPP_QUALITY_NORMAL;
  data->scaling_default = PAPPL_SCALING_AUTO;
  /* Gray in, so that the encoder dithers exactly like Ricoh's driver.
   * No 1-bit type (black_1): for such a page, PAPPL 1.3.1 and 1.4.13
   * (_papplJobProcessRaster()) keep their own 8-bit header in the options
   * instead of the page's, and pass the packed lines through unconverted. The
   * callbacks get neither the width, the resolution nor the color space of the
   * page, nor any sign that it has 1 bit: they cannot read it. */
  data->raster_types = PAPPL_PWG_RASTER_TYPE_SGRAY_8;

  data->duplex = PAPPL_DUPLEX_NONE; /* manual duplex: not in this version */
  data->sides_supported = PAPPL_SIDES_ONE_SIDED;
  data->sides_default = PAPPL_SIDES_ONE_SIDED;

  /* The pages are printed at 600x600 or 1200x600 dpi, whatever the raster
   * received (sp211_raster_layout_for()). Offered to clients: 600x600,
   * 600x600 and 1200x1200, for draft, normal and high (sp211_resolutions).
   *   - 1200x600 itself is not offered: PAPPL builds urf-supported from the
   *     dots across only, and its fit and fill scaling of the JPEG and PNG
   *     images it renders ignores the ratio of two different resolutions;
   *   - urf-supported is made from the last two entries: RS600-1200. CUPS
   *     clients read it first (ppd-cache.c) and render 600x300 for draft,
   *     600x600 for normal and 1200x1200 for high. From the CUPS 2.4
   *     sources, not checked with a client: in Apple raster, which holds a
   *     single resolution, they send the draft as 600x600 with each line
   *     twice; only as PWG raster does it arrive at 600x300.
   * See "Resolution" in README.md. */
  data->num_resolution = SP211_NUM_RESOLUTIONS;
  for (int i = 0; i < SP211_NUM_RESOLUTIONS; i++)
    data->x_resolution[i] = data->y_resolution[i] = sp211_resolutions[i];
  /* the default is the one of normal quality */
  data->x_default = data->y_default = sp211_resolutions[SP211_NUM_RESOLUTIONS / 2];

  data->left_right = MARGIN_HMM;
  data->bottom_top = MARGIN_HMM;
  data->num_media = (int)COUNT(sizes);
  for (size_t i = 0; i < COUNT(sizes); i++) data->media[i] = sizes[i].ipp;
  data->num_source = (int)COUNT(sources);
  for (size_t i = 0; i < COUNT(sources); i++) data->source[i] = sources[i].ipp;
  data->num_type = (int)COUNT(types);
  for (size_t i = 0; i < COUNT(types); i++) data->type[i] = types[i].ipp;

  set_media(&data->media_default, "iso_a4_210x297mm", "main");
  set_media(&data->media_ready[0], "iso_a4_210x297mm", "main");
  set_media(&data->media_ready[1], "iso_a4_210x297mm", "manual");
  return true;
}

/* True if value is word, ignoring case and trailing spaces. */
static bool id_value_is(const char *value, const char *word) {
  size_t n = strlen(word);
  if (!value || strncasecmp(value, word, n)) return false;
  while (value[n] == ' ') n++;
  return value[n] == '\0';
}

/* Printers found on USB (or by "autoadd") that this application drives. The
 * SP 211 reports "MFG:RICOH ;...;MODEL:SP 211;": a space after RICOH, and the
 * long key names that IEEE 1284 also allows (MANUFACTURER, MODEL). */
static const char *autoadd_cb(const char *device_info, const char *device_uri,
                              const char *device_id, void *data) {
  (void)device_info;
  (void)device_uri;
  (void)data;
  cups_option_t *pairs = NULL;
  int n = device_id ? papplDeviceParseID(device_id, &pairs) : 0;
  const char *mfg = cupsGetOption("MFG", n, pairs);
  const char *mdl = cupsGetOption("MDL", n, pairs);
  if (!mfg) mfg = cupsGetOption("MANUFACTURER", n, pairs);
  if (!mdl) mdl = cupsGetOption("MODEL", n, pairs);
  bool match = id_value_is(mfg, "RICOH") && id_value_is(mdl, "SP 211");
  cupsFreeOptions(n, pairs);
  return match ? DRIVER_NAME : NULL;
}

/* ---- system ------------------------------------------------------------- */

/* Whether the server also listens on IPv6 when LISTEN_IPV6 does not say. Not:
 * the web interface asks for no password, and an IPv6 address is often reachable
 * from the Internet. */
#define LISTEN_IPV6_DEFAULT 0

/* Listens on the network: IPv4, plus IPv6 if LISTEN_IPV6 says yes. The
 * addresses are named because PAPPL's default (NULL) differs: IPv4 alone in
 * 1.3.1, both in 1.4. PAPPL's "listen-hostname" option has no effect here: only
 * the system callback that this one replaces reads it. */
static void add_listeners(pappl_system_t *system) {
  const char *value = getenv("LISTEN_IPV6");
  int ipv6 = sp211_parse_bool(value, LISTEN_IPV6_DEFAULT);
  if (ipv6 < 0) {
    papplLog(system, PAPPL_LOGLEVEL_WARN, "LISTEN_IPV6 is neither yes nor no: ignored.");
    ipv6 = LISTEN_IPV6_DEFAULT;
  }
  papplSystemAddListeners(system, "0.0.0.0");
  if (ipv6) papplSystemAddListeners(system, "[::]");
}

static pappl_system_t *system_cb(int num_options, cups_option_t *options, void *data) {
  const char *val;
  const char *spooldir = cupsGetOption("spool-directory", num_options, options);
  const char *logfile = cupsGetOption("log-file", num_options, options);
  const char *hostname = cupsGetOption("server-hostname", num_options, options);
  const char *name = cupsGetOption("server-name", num_options, options);
  int port = 0;
  pappl_loglevel_t loglevel = PAPPL_LOGLEVEL_WARN;
  /* A server that PAPPL starts by itself for a command, when none runs, is
   * reached through its local socket only: it does not listen to the network.
   * It stays running with the outputs of that command, which would leave a
   * "$(sp211-printer-app devices)" waiting for ever (PAPPL 1.4 starts one for
   * "devices" too): they are let go. */
  bool private_server = cupsGetOption("private-server", num_options, options) != NULL;
  if (private_server) {
    int null = open("/dev/null", O_RDWR);
    if (null >= 0) {
      for (int fd = 0; fd <= 2; fd++) dup2(null, fd);
      if (null > 2) close(null);
    }
  }

  if ((val = cupsGetOption("server-port", num_options, options)) != NULL) port = atoi(val);
  if ((val = cupsGetOption("log-level", num_options, options)) != NULL) {
    if (!strcmp(val, "debug")) loglevel = PAPPL_LOGLEVEL_DEBUG;
    else if (!strcmp(val, "info")) loglevel = PAPPL_LOGLEVEL_INFO;
    else if (!strcmp(val, "error")) loglevel = PAPPL_LOGLEVEL_ERROR;
  }
  if ((val = cupsGetOption("state-file", num_options, options)) != NULL)
    papplCopyString(state_file, val, sizeof state_file);
  else if (spooldir)
    snprintf(state_file, sizeof state_file, "%s/sp211-printer-app.state", spooldir);
  else
    papplCopyString(state_file, "/var/lib/sp211-printer-app.state", sizeof state_file);

  /* WEB_REMOTE: without it, PAPPL 1.4 serves the buttons and the settings
   * pages of the web interface to the machine itself only; 1.3 serves them to
   * the network and ignores the option. */
  pappl_system_t *system =
      papplSystemCreate(PAPPL_SOPTIONS_MULTI_QUEUE | PAPPL_SOPTIONS_WEB_INTERFACE |
                            PAPPL_SOPTIONS_WEB_LOG | PAPPL_SOPTIONS_WEB_SECURITY |
                            PAPPL_SOPTIONS_WEB_REMOTE,
                        name ? name : "SP 211 Printer App", port, "_print,_universal", spooldir,
                        logfile ? logfile : "-", loglevel,
                        cupsGetOption("auth-service", num_options, options), false);
  if (!system) return NULL;

  if (!private_server) add_listeners(system);
  if (hostname) papplSystemSetHostName(system, hostname);
  papplSystemSetPrinterDrivers(system, (int)COUNT(drivers), drivers, autoadd_cb, NULL,
                               driver_cb, data);
  papplSystemSetFooterHTML(system, "Ricoh SP 211 Printer Application " VERSION);
  papplSystemSetSaveCallback(system, (pappl_save_cb_t)papplSystemSaveState, state_file);
  /* A job saved as processing would be loaded as a job that never ends (see
   * src/sp211_restart.h): it is aborted instead, neither printed again nor
   * left processing. */
  int fixed = sp211_restart_fix_state_file(state_file);
  if (fixed > 0)
    papplLog(system, PAPPL_LOGLEVEL_WARN,
             "Jobs still processing when the service last ended, now marked aborted: %d (the "
             "printer may or may not have printed them).",
             fixed);
  else if (fixed < 0)
    papplLog(system, PAPPL_LOGLEVEL_ERROR, "Unable to check the jobs of '%s': %s", state_file,
             strerror(errno));
  /* Loading the printers reads their status once, firmware included. The
   * version list is set now, before the server runs: a printer switched off
   * at start-up shows its firmware after the next restart only. */
  papplSystemLoadState(system, state_file);
  /* a queue that we had stopped when the service last ended is still ours to
   * resume */
  char offline_marker[sizeof state_file + 16];
  sp211_restart_offline_path(state_file, offline_marker, sizeof offline_marker);
  stopped_offline = app_status.stopped_offline = sp211_restart_has_marker(offline_marker);
  set_versions(system, app_status.firmware);
  papplSystemAddTimerCallback(system, time(NULL) + STATUS_TICK, STATUS_TICK, status_timer, NULL);

  /* MQTT for Home Assistant, if MQTT_HOST is set (see src/sp211_mqtt.h) */
  static char mqtt_settings[1024];
  sp211_mqtt_settings_path(cupsGetOption("state-file", num_options, options), spooldir,
                           mqtt_settings, sizeof mqtt_settings);
  sp211_mqtt_start(system, mqtt_settings);
  return system;
}

int main(int argc, char *argv[]) {
  /* our "usb" device scheme, in place of PAPPL's: it sees a printer that
   * was switched off and on again (see src/sp211_usbdev.h). Before anything
   * lists or opens a device. */
  sp211_usbdev_register();
  return papplMainloop(argc, argv, VERSION, NULL, (int)COUNT(drivers), drivers, autoadd_cb,
                       driver_cb, NULL, NULL, system_cb, NULL, NULL);
}
