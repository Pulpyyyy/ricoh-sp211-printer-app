/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * sp211_restart - what the printer application does around a stop of the
 * service while the printer holds a job (src/sp211_track.h).
 *
 * PAPPL (1.3.1 to 1.4.13) waits up to 60 s, after SIGTERM or a
 * Shutdown-System request, for the jobs that are processing or waiting, then
 * saves its state file. A job that is still "processing" (5) in that file
 * (the process was killed, or the power went) is loaded back as an active
 * job that no thread ever runs: it never ends, counts as an active job, and
 * so blocks auto power off. sp211_restart_fix_state_file() turns such jobs
 * into "aborted" (8) before the file is loaded: the job is neither printed
 * again nor left processing.
 *
 * When the service stops while the printer holds a job and other jobs wait,
 * the application stops the queue so that the next job is not sent to a
 * printer that holds one (it stays pending), and leaves a marker file next to
 * the state file; at the next start it resumes the queue it stopped
 * (PAPPL 1.4 saves a stopped queue as stopped; 1.3.1 saves it idle, but
 * starts none of the jobs waiting until something else happens).
 *
 * No PAPPL: tested in tests/test_status.c.
 */
#ifndef SP211_RESTART_H
#define SP211_RESTART_H

#include <stdbool.h>
#include <stddef.h>

/* Rewrites in place a line of PAPPL's state file: a "Job" line whose state
 * is "processing" (state="5") gets state="8" (aborted). Returns true when it
 * changed the line. Any other line is left as it is. */
bool sp211_restart_fix_job_line(char *line);

/* Applies sp211_restart_fix_job_line() to every line of the state file at
 * path and replaces the file (same permissions) only when a line changed.
 * Returns the number of jobs changed, 0 when there is no file, -1 on an
 * error (errno set; the file is then left as it was). */
int sp211_restart_fix_state_file(const char *path);

/* The marker file that says the application stopped the queue when the
 * service stopped: the state file's path followed by ".resume". */
void sp211_restart_marker_path(const char *state_file, char *out, size_t size);

/* Whether to stop the queue as a job ends because the service stops:
 * active_jobs counts the jobs processing or waiting, the ending one
 * included; queue_stopped: the queue is already stopped. */
bool sp211_restart_hold_queue(int active_jobs, bool queue_stopped);

#endif
