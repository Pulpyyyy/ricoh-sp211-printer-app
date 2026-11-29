/* SPDX-License-Identifier: GPL-2.0-or-later */
/* sp211_track - see sp211_track.h */
#include "sp211_track.h"

#include <stdio.h>
#include <string.h>

void sp211_track_start(sp211_track *t, time_t now) {
  memset(t, 0, sizeof *t);
  t->phase = SP211_TRACK_SENDING;
  t->started = now;
}

static bool active(const sp211_track *t) {
  return t->phase == SP211_TRACK_SENDING || t->phase == SP211_TRACK_PRINTING;
}

bool sp211_track_finished(const sp211_track *t) { return !active(t); }

bool sp211_track_failed(const sp211_track *t) {
  return t->phase == SP211_TRACK_LOST || t->phase == SP211_TRACK_STOPPED ||
         t->phase == SP211_TRACK_UNSENT;
}

/* Decides the end of the job, once all its data is sent. */
static int evaluate(sp211_track *t, time_t now) {
  if (t->phase != SP211_TRACK_PRINTING) return 0;
  sp211_track_phase was = t->phase;

  if (t->failures >= SP211_TRACK_MAX_FAILURES) {
    /* printer switched off or unplugged while it held the job: the printer
     * forgets a job when it loses power */
    t->phase = t->have_status && t->held ? SP211_TRACK_LOST : SP211_TRACK_NO_STATUS;
  } else if (t->packets_since_sent && !t->held &&
             (t->seen_held || now - t->sent_at >= SP211_TRACK_START_GRACE)) {
    /* released: it said it held the job and no longer does, or it never
     * said so (a short job printed between two packets) */
    t->phase = SP211_TRACK_DONE;
  } else if (!(t->have_status && t->held)) {
    /* silence ends the job only while no packet says the printer holds it:
     * a job the printer holds is lost when the power goes */
    time_t since = t->have_status && t->last_packet > t->sent_at ? t->last_packet : t->sent_at;
    if (now - since >= SP211_TRACK_SILENCE) t->phase = SP211_TRACK_NO_STATUS;
  }
  return t->phase != was ? SP211_TRACK_CHANGED_PHASE : 0;
}

int sp211_track_sent(sp211_track *t, time_t now) {
  if (t->phase != SP211_TRACK_SENDING) return 0;
  t->phase = SP211_TRACK_PRINTING;
  t->sent_at = now;
  t->packets_since_sent = 0;
  return SP211_TRACK_CHANGED_PHASE | evaluate(t, now);
}

int sp211_track_packet(sp211_track *t, const sp211_status *st, time_t now) {
  if (!active(t)) return 0;
  int changed = 0;
  bool held = st->jobs_pending != 0;
  bool paper_out = st->paper_out != 0;
  if (!t->have_status || held != t->held) changed |= SP211_TRACK_CHANGED_HELD;
  if (!t->have_status || paper_out != t->paper_out) changed |= SP211_TRACK_CHANGED_PAPER;
  t->have_status = true;
  t->held = held;
  t->paper_out = paper_out;
  if (held) {
    t->seen_held = true;
    /* the count of a packet that no longer holds the job is not used: it
     * may already be reset for the next one */
    if (st->job_pages_done != t->printed) changed |= SP211_TRACK_CHANGED_PRINTED;
    t->printed = st->job_pages_done;
  }
  t->last_packet = now;
  if (t->phase == SP211_TRACK_PRINTING) t->packets_since_sent++;
  return changed | evaluate(t, now);
}

void sp211_track_read_ok(sp211_track *t, time_t now) {
  t->failures = 0;
  t->have_read = true;
  t->last_read = now;
}

int sp211_track_read_failed(sp211_track *t, time_t now) {
  t->failures++;
  t->have_read = true;
  t->last_read = now;
  return evaluate(t, now);
}

int sp211_track_tick(sp211_track *t, time_t now) { return evaluate(t, now); }

int sp211_track_stop(sp211_track *t) {
  if (!active(t)) return 0;
  t->phase = SP211_TRACK_STOPPED;
  return SP211_TRACK_CHANGED_PHASE;
}

int sp211_track_unsent(sp211_track *t) {
  if (t->phase != SP211_TRACK_SENDING) return 0;
  t->phase = SP211_TRACK_UNSENT;
  return SP211_TRACK_CHANGED_PHASE;
}

bool sp211_track_read_due(const sp211_track *t, time_t now) {
  return t->phase == SP211_TRACK_SENDING && t->failures < SP211_TRACK_MAX_FAILURES &&
         (!t->have_read || now - t->last_read >= SP211_TRACK_SEND_READ_EVERY);
}

bool sp211_track_silent(const sp211_track *t, time_t now) {
  return t->phase == SP211_TRACK_PRINTING && t->have_status && t->held &&
         now - t->last_packet >= SP211_TRACK_SILENCE;
}

bool sp211_track_needs_paper(const sp211_track *t) {
  return active(t) && t->have_status && t->held && t->paper_out;
}

unsigned sp211_track_reasons(const sp211_track *t) {
  unsigned r = 0;
  if (t->phase == SP211_TRACK_LOST || !t->have_status) return 0; /* nothing known */
  if (t->paper_out) r |= SP211_TRACK_MEDIA_EMPTY;
  if (sp211_track_needs_paper(t)) r |= SP211_TRACK_MEDIA_NEEDED;
  return r;
}

const char *sp211_track_message(const sp211_track *t, char *buf, size_t size) {
  if (!size) return buf;
  buf[0] = '\0';
  if (t->phase == SP211_TRACK_LOST)
    snprintf(buf, size, "The printer was switched off or disconnected before it had printed the job.");
  else if (t->phase == SP211_TRACK_STOPPED)
    snprintf(buf, size, "%s", SP211_TRACK_MSG_STOPPED);
  else if (t->phase == SP211_TRACK_UNSENT)
    snprintf(buf, size, "%s", SP211_TRACK_MSG_UNSENT);
  else if (sp211_track_needs_paper(t))
    snprintf(buf, size, "%s", SP211_TRACK_MSG_NEEDS_PAPER);
  else if (t->printed && t->phase != SP211_TRACK_NO_STATUS)
    snprintf(buf, size, "%u page%s printed.", (unsigned)t->printed, t->printed == 1 ? "" : "s");
  return buf;
}
