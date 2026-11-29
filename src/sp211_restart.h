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
 * The application also stops the queue while the printer cannot be reached,
 * and resumes it when the printer answers again. Another marker file,
 * STATE-FILE.offline, keeps "the application stopped it" across a restart:
 * without it the queue would never be resumed. PAPPL does not say who
 * stopped a queue. What it keeps of a stopped queue, from the sources of its
 * v1.3.1 and v1.4.13 tags:
 *   - 1.3.1: nothing. papplSystemSaveState() writes no state, and
 *     papplSystemLoadState() takes a "<Printer" line with exactly five values
 *     (system-loadsave.c): the queue is loaded back idle;
 *   - 1.4.13: with several queues allowed (as here), "state=" is written, and
 *     a queue saved as stopped is paused again as it is loaded
 *     (system-loadsave.c);
 *   - both: papplPrinterPause() and papplPrinterResume() do not call
 *     _papplSystemConfigChanged() (printer-accessors.c), so they do not make
 *     PAPPL save its state (system.c): the file holds the state of the queue
 *     at the last save made for another reason.
 *
 * A job may start just as the application stops the queue. papplPrinterPause()
 * then only makes the queue stop when that job ends (it sets is_stopped while
 * printer->processing_job is set): the stop is "pending". Meanwhile the
 * application keeps holding the queue and does nothing to it:
 * papplPrinterResume() would set the state to idle for the rest of the job
 * (printer-accessors.c, both tags), and the printer would be read while it
 * prints. The queue's state alone does not tell a pending stop (job-process.c
 * and job.c, both tags):
 *   - processing: the job has opened the device;
 *   - stopped: start_job() could not open it, and tries again every 5 s with
 *     the job processing; the queue is processing once it succeeds;
 *   - idle: with 1.4.13, _papplPrinterCheckJobsNoLock() sets processing_job
 *     before the job's thread starts, with the job still pending.
 * So the jobs are looked at too. start_job() marks the job processing before
 * anything else, also before it marks the queue stopped: reading the queue's
 * state first, then the jobs', misses neither case. Not covered: with
 * 1.4.13, a job canceled between processing_job and the start of its thread
 * leaves the active jobs although its thread has yet to run. On the locks:
 * papplPrinterIterateActiveJobs() takes the printer's read lock, and
 * papplJobGetState() the job's with 1.4.13 (none with 1.3.1), in the order
 * of start_job(), finish_job() and papplJobCancel(); it waits while
 * start_job() opens the device, as papplPrinterPause() does.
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

/* The marker file that says the application stopped the queue because the
 * printer could not be reached: the state file's path followed by
 * ".offline". */
void sp211_restart_offline_path(const char *state_file, char *out, size_t size);

/* Creates (on) or removes the marker file at path. Returns false on an error
 * (errno set); removing a file that does not exist is not one. */
bool sp211_restart_set_marker(const char *path, bool on);

bool sp211_restart_has_marker(const char *path);

typedef enum {
  SP211_QUEUE_IDLE,
  SP211_QUEUE_PROCESSING,
  SP211_QUEUE_STOPPED
} sp211_queue_state;

/* A stop of the application that takes effect when a job ends. */
typedef struct {
  bool on;
  int job; /* the ID of the job it waits for; 0: not seen processing yet */
} sp211_pending_stop;

/* Follows a pending stop, with the queue's state read before the jobs':
 * processing_job is the ID of the active job that is processing (0: none),
 * job_waiting says that a job is pending. Clears stop->on once the queue is
 * stopped with no job processing, or idle with no job processing or pending
 * (someone resumed the queue, and nothing is left to print). Returns true,
 * and clears it too, when another job than the one waited for is processing:
 * a pending stop lets none start, so someone resumed the queue. */
bool sp211_restart_follow_stop(sp211_pending_stop *stop, sp211_queue_state queue,
                               int processing_job, bool job_waiting);

typedef struct {
  bool held;               /* the application stopped the queue (the marker) */
  bool stop_pending;       /* sp211_pending_stop.on */
  bool lifted;             /* sp211_restart_follow_stop() returned true */
  sp211_queue_state queue;
  bool job_processing;     /* an active job is processing */
  bool read;               /* the printer has been read since the start */
  bool online;             /* the last read reached it */
  int offline_reads;       /* consecutive reads that did not */
  bool stopping;           /* the service is stopping */
} sp211_offline_input;

typedef enum {
  SP211_OFFLINE_NONE,   /* leave the queue and "held" as they are */
  SP211_OFFLINE_STOP,   /* stop the queue; the application now holds it */
  SP211_OFFLINE_RESUME, /* resume the queue; it is not held any more */
  SP211_OFFLINE_FORGET  /* someone else resumed it: not held any more */
} sp211_offline_action;

/* What to do with the queue of a printer that can or cannot be reached.
 * A queue that the application does not hold is never resumed: a stop made
 * by someone else stays. An idle queue is stopped after two failed reads; a
 * held one that is idle (PAPPL 1.3.1 loads it back so) as soon as the last
 * read failed. A held queue is resumed once the printer answers, also when it
 * is idle: PAPPL 1.3.1 starts none of the jobs waiting by itself. Nothing is
 * done while the application's own stop is pending. Otherwise, a held queue
 * that is processing, or has a job processing, was resumed by someone else:
 * it is forgotten, so that a stop made during that job stays; so is a pending
 * stop that was lifted. */
sp211_offline_action sp211_restart_offline_step(const sp211_offline_input *in);

#endif
