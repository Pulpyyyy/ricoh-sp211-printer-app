/* SPDX-License-Identifier: GPL-2.0-or-later */
/* sp211_restart - see sp211_restart.h */
#define _POSIX_C_SOURCE 200809L
#include "sp211_restart.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

/* One line of any length, its newline included, in *buf (grown as needed).
 * Returns its length, 0 at the end of the file, -1 when out of memory. */
static long read_line(FILE *f, char **buf, size_t *cap) {
  size_t n = 0;
  int c;
  while ((c = getc(f)) != EOF) {
    if (n + 2 > *cap) {
      size_t size = *cap ? *cap * 2 : 256;
      char *p = realloc(*buf, size);
      if (!p) return -1;
      *buf = p;
      *cap = size;
    }
    (*buf)[n++] = (char)c;
    if (c == '\n') break;
  }
  if (n) (*buf)[n] = '\0';
  return (long)n;
}

/* PAPPL writes a job as: Job id="3" name="a \"b\"" ... state="5" ...
 * (papplSystemSaveState(): every value in double quotes, '\' and '"'
 * escaped with '\'), and reads it back with cupsParseOptions(). */
bool sp211_restart_fix_job_line(char *line) {
  if (strncasecmp(line, "Job", 3) || (line[3] != ' ' && line[3] != '\t')) return false;
  bool changed = false;
  char *p = line + 3;
  for (;;) {
    while (*p == ' ' || *p == '\t') p++;
    if (!*p || *p == '\n' || *p == '\r') break;
    const char *key = p;
    while (*p && *p != '=' && *p != ' ' && *p != '\t' && *p != '\n' && *p != '\r') p++;
    size_t key_len = (size_t)(p - key);
    if (*p != '=') continue; /* a word without a value */
    p++;
    char *value = p;
    size_t value_len;
    if (*p == '"') {
      value = ++p;
      while (*p && *p != '"') {
        if (*p == '\\' && p[1]) p++;
        p++;
      }
      value_len = (size_t)(p - value);
      if (*p == '"') p++;
    } else {
      while (*p && *p != ' ' && *p != '\t' && *p != '\n' && *p != '\r') p++;
      value_len = (size_t)(p - value);
    }
    if (key_len == 5 && !strncasecmp(key, "state", 5) && value_len == 1 && value[0] == '5') {
      value[0] = '8'; /* IPP_JSTATE_PROCESSING -> IPP_JSTATE_ABORTED */
      changed = true;
    }
  }
  return changed;
}

/* Copies in to out, every job line fixed. Returns false on an error. */
static bool copy_fixed(FILE *in, FILE *out, char **line, size_t *cap) {
  long n;
  while ((n = read_line(in, line, cap)) > 0) {
    sp211_restart_fix_job_line(*line);
    if (fwrite(*line, 1, (size_t)n, out) != (size_t)n) return false;
  }
  if (n < 0) errno = ENOMEM;
  return n == 0 && !ferror(in);
}

int sp211_restart_fix_state_file(const char *path) {
  FILE *in = fopen(path, "r");
  if (!in) return errno == ENOENT ? 0 : -1;

  char *line = NULL;
  size_t cap = 0;
  int count = 0, err = 0;
  struct stat sb;
  char tmp[4096];
  FILE *out = NULL;

  /* a first pass that only counts, so that a file with nothing to change is
   * never rewritten */
  long n;
  while ((n = read_line(in, &line, &cap)) > 0)
    if (sp211_restart_fix_job_line(line)) count++;
  if (n < 0) err = ENOMEM;
  else if (ferror(in)) err = errno ? errno : EIO;
  if (err || !count) goto done;

  if (fstat(fileno(in), &sb)) {
    err = errno;
    goto done;
  }
  if (snprintf(tmp, sizeof tmp, "%s.tmp", path) >= (int)sizeof tmp) {
    err = ENAMETOOLONG;
    goto done;
  }
  rewind(in);
  if ((out = fopen(tmp, "w")) == NULL) {
    err = errno;
    goto done;
  }
  if (fchmod(fileno(out), sb.st_mode & 07777) != 0) {
    /* keeps the mode of a new file */
  }
  if (!copy_fixed(in, out, &line, &cap) || fflush(out) || fsync(fileno(out))) err = errno ? errno : EIO;
  if (fclose(out) && !err) err = errno;
  if (!err && rename(tmp, path)) err = errno;
  if (err) unlink(tmp);

done:
  free(line);
  fclose(in);
  if (err) {
    errno = err;
    return -1;
  }
  return count;
}

void sp211_restart_marker_path(const char *state_file, char *out, size_t size) {
  snprintf(out, size, "%s.resume", state_file);
}

bool sp211_restart_hold_queue(int active_jobs, bool queue_stopped) {
  return active_jobs > 1 && !queue_stopped;
}

void sp211_restart_offline_path(const char *state_file, char *out, size_t size) {
  snprintf(out, size, "%s.offline", state_file);
}

bool sp211_restart_set_marker(const char *path, bool on) {
  if (!on) return !unlink(path) || errno == ENOENT;
  FILE *f = fopen(path, "w");
  return f && !fclose(f);
}

bool sp211_restart_has_marker(const char *path) { return !access(path, F_OK); }

bool sp211_restart_follow_stop(sp211_pending_stop *stop, sp211_queue_state queue,
                               int processing_job, bool job_waiting) {
  if (!stop->on) return false;
  if (processing_job) {
    if (stop->job && stop->job != processing_job) {
      stop->on = false;
      return true;
    }
    stop->job = processing_job;
  } else if (queue == SP211_QUEUE_STOPPED || (queue == SP211_QUEUE_IDLE && !job_waiting)) {
    stop->on = false;
  }
  return false;
}

sp211_offline_action sp211_restart_offline_step(const sp211_offline_input *in) {
  if (in->held) {
    if (in->lifted) return SP211_OFFLINE_FORGET;
    if (in->stop_pending) return SP211_OFFLINE_NONE;
    if (in->queue == SP211_QUEUE_PROCESSING || in->job_processing) return SP211_OFFLINE_FORGET;
  }
  bool gone = in->read && !in->online;
  if (in->queue == SP211_QUEUE_IDLE && (in->offline_reads >= 2 || (in->held && gone)))
    return SP211_OFFLINE_STOP;
  if (!in->held) return SP211_OFFLINE_NONE;
  if (in->read && in->online && !in->stopping) /* no job starts while stopping */
    return SP211_OFFLINE_RESUME;
  return SP211_OFFLINE_NONE;
}
