/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * sp211_track - follows a job on the printer until the paper.
 *
 * While the printer's USB bulk IN endpoint is read, the SP 211 sends a GDIR
 * status packet every 3.5 s (docs/STATUS_PROTOCOL.md). Byte 0x22 is 1 from
 * the moment it has taken a job until that job is printed, and stays 1 while
 * it holds the job (no paper, red LED); bit 0x20 of byte 0x2B is set when
 * tray 1 has no paper; bytes 0x10-0x13 count the pages finished in the job.
 *
 * The printer application reads those packets while it sends a job and after
 * it, and feeds them to the tracker below, which decides when the printer has
 * really finished: the job is only completed once the printer has released
 * it. Only reads: nothing is ever sent to the printer for this (no "GDIC"
 * command, no "@SDC_SET").
 *
 * Times are seconds of a clock that does not jump (CLOCK_MONOTONIC in the
 * printer application): a clock set by NTP while a job is followed must not
 * end it.
 *
 * No PAPPL, no libusb: tested in tests/test_status.c.
 */
#ifndef SP211_TRACK_H
#define SP211_TRACK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

#include "sp211_status.h"

/* Seconds after the end of the data during which the printer may not report
 * the job yet: a printer that never said it holds the job and says it holds
 * none after this has printed it. */
#define SP211_TRACK_START_GRACE 20
/* Seconds without any packet after which the printer is taken as sending no
 * status: the job is then finished as soon as its data is sent, as before.
 * Not once the last packet said the printer holds the job: the job then
 * waits, however long it takes, for a packet that releases it, the printer
 * to go away, a cancel or the end of the service (sp211_track_silent()). */
#define SP211_TRACK_SILENCE 30
/* Consecutive failed reads that end the tracking (the caller waits about one
 * second after each failed read). */
#define SP211_TRACK_MAX_FAILURES 3
/* Seconds between two reads while the job's data is being sent. */
#define SP211_TRACK_SEND_READ_EVERY 5

typedef enum {
  SP211_TRACK_SENDING,   /* the job's data is being sent */
  SP211_TRACK_PRINTING,  /* all sent; the printer has not released the job yet */
  SP211_TRACK_DONE,      /* the printer released the job: it is printed */
  SP211_TRACK_NO_STATUS, /* the printer sent no status: finished once sent, as before */
  SP211_TRACK_LOST,      /* the printer stopped answering while it held the job */
  SP211_TRACK_STOPPED,   /* the service stopped before the printer released the job */
  SP211_TRACK_UNSENT     /* the job's data could not all be sent to the printer */
} sp211_track_phase;

typedef struct {
  sp211_track_phase phase;
  bool have_status;   /* at least one packet was read */
  bool held;          /* last packet: the printer holds a job (byte 0x22) */
  bool seen_held;     /* a packet said so since the job started */
  bool paper_out;     /* last packet: tray 1 has no paper */
  uint32_t printed;   /* pages finished in the job, from the last packet that
                       * said the printer holds it */
  unsigned packets_since_sent; /* packets read after the end of the data */
  int failures;       /* consecutive failed reads */
  bool have_read;     /* a read was made: last_read is set */
  time_t started, sent_at, last_packet, last_read;
} sp211_track;

/* What a call changed, for the log and the published state. */
#define SP211_TRACK_CHANGED_PAPER 0x01   /* paper_out changed */
#define SP211_TRACK_CHANGED_HELD 0x02    /* held changed */
#define SP211_TRACK_CHANGED_PRINTED 0x04 /* printed changed */
#define SP211_TRACK_CHANGED_PHASE 0x08   /* phase changed */

/* A new job starts being sent. */
void sp211_track_start(sp211_track *t, time_t now);

/* All the job's data has been sent. Returns SP211_TRACK_CHANGED_*. */
int sp211_track_sent(sp211_track *t, time_t now);

/* One decoded GDIR packet. Returns SP211_TRACK_CHANGED_*. */
int sp211_track_packet(sp211_track *t, const sp211_status *st, time_t now);

/* A read that returned without error: packets, or none before its timeout. */
void sp211_track_read_ok(sp211_track *t, time_t now);

/* A read failed (no read endpoint, printer switched off or unplugged).
 * Returns SP211_TRACK_CHANGED_*. */
int sp211_track_read_failed(sp211_track *t, time_t now);

/* Time passes without any packet. Returns SP211_TRACK_CHANGED_*. */
int sp211_track_tick(sp211_track *t, time_t now);

/* The service is stopping: the tracking ends before the printer has released
 * the job, which the printer may still print. Returns SP211_TRACK_CHANGED_*. */
int sp211_track_stop(sp211_track *t);

/* The job's data could not all be sent: the link failed while it was sent, the
 * last flush included (sp211_send.h). Only before sp211_track_sent(). Returns
 * SP211_TRACK_CHANGED_*. */
int sp211_track_unsent(sp211_track *t);

/* True when the tracking is over (DONE, NO_STATUS, LOST, STOPPED or UNSENT). */
bool sp211_track_finished(const sp211_track *t);

/* True when the job ended without the printer releasing it (LOST or STOPPED)
 * or without all its data (UNSENT): the job is then aborted, never
 * completed. */
bool sp211_track_failed(const sp211_track *t);

/* True while the job's data is sent and a read is due (every
 * SP211_TRACK_SEND_READ_EVERY seconds, not after reads that failed). */
bool sp211_track_read_due(const sp211_track *t, time_t now);

/* True when the last packet said the printer holds the job and nothing came
 * for SP211_TRACK_SILENCE seconds since: the job goes on waiting. */
bool sp211_track_silent(const sp211_track *t, time_t now);

/* The printer holds the job because it has no paper: load paper, then press
 * the Start key. */
bool sp211_track_needs_paper(const sp211_track *t);

/* printer-state-reasons that follow from the last packet: media-empty while
 * tray 1 has no paper, media-needed while the job waits for it. */
#define SP211_TRACK_MEDIA_EMPTY 0x01
#define SP211_TRACK_MEDIA_NEEDED 0x02
unsigned sp211_track_reasons(const sp211_track *t);

/* The job's state message (job-state-message), "" when there is nothing to
 * say. Returns buf. While the job waits for paper it is this one, also the
 * printer's message over MQTT: */
#define SP211_TRACK_MSG_NEEDS_PAPER \
  "Out of paper: load paper in tray 1, then press the Start key on the printer."
/* ...this one when the job's data could not all be sent: */
#define SP211_TRACK_MSG_UNSENT \
  "The job could not be sent to the printer in full (switched off, disconnected or USB error); " \
  "it may be partly printed or not at all."
/* ...and this one when the service stopped while the job was followed: */
#define SP211_TRACK_MSG_STOPPED \
  "The service stopped before the printer had finished the job; the printer may still print it."
const char *sp211_track_message(const sp211_track *t, char *buf, size_t size);

#endif
