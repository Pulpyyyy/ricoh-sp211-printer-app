/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * sp211_app - what src/sp211-printer-app.c shares with src/sp211_mqtt.c: the
 * last status read from the printer over USB (registers between jobs, status
 * packets during a job), and the printer's toner save
 * setting. One printer per application. No PAPPL header here: the unit tests
 * include this file.
 */
#ifndef SP211_APP_H
#define SP211_APP_H

#include <stdbool.h>
#include <stdint.h>
#include <time.h>

/* The version announced over IPP and MQTT. The Makefile sets it (VERSION);
 * this is the fallback for a build without it. */
#ifndef SP211_APP_VERSION
#define SP211_APP_VERSION "0.2"
#endif

typedef struct {
  bool read;            /* at least one read was attempted */
  bool online;          /* the last read reached the printer */
  bool stopped_offline; /* the queue is stopped because the printer cannot be reached */
  int toner_percent;    /* -1 if unknown */
  bool have_pages;
  uint32_t pages;       /* the printer's lifetime page counter */
  bool have_misfeeds;
  uint32_t misfeeds;    /* paper misfeeds, total */
  char firmware[9];     /* "V1.06", "" if unknown */
  time_t last_read;

  /* From the status packets read during a job (src/sp211_track.h). The paper
   * state is the last one the printer reported, kept after the job; it is
   * unknown again once the printer cannot be reached. */
  bool have_paper;      /* paper_out is known */
  bool paper_out;       /* tray 1 had no paper */
  bool job_held;        /* the printer holds a job it has not finished */
  bool needs_paper;     /* ...because it has no paper (load paper, press Start) */
  int tracked_job;      /* id of the job followed on the printer, 0 if none */
  bool have_printed;    /* printed is known */
  uint32_t printed;     /* pages the printer reports finished in that job */
} sp211_app_status;

/* Copies the last status. Thread-safe. */
void sp211_app_get_status(sp211_app_status *st);

/* The printer's toner save setting ("toner-save-default"), off unless it was
 * turned on. PAPPL keeps it in its state file. printer is a pappl_printer_t.
 * Not to be called while holding a lock on the printer. */
struct _pappl_printer_s;
bool sp211_app_get_toner_save(struct _pappl_printer_s *printer);

/* Changes that setting, as the web interface does. Returns false when PAPPL
 * refuses the change. */
bool sp211_app_set_toner_save(struct _pappl_printer_s *printer, bool on);

/* Reads the printer every few seconds for the next three minutes, instead of
 * every minute: used while waiting for a printer that is being switched on. */
void sp211_app_poll_soon(void);

#endif
