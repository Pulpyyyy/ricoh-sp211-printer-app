/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * sp211_send - whether a job's data really reached the printer.
 *
 * PAPPL keeps up to 8 KB of a job in its device write buffer, and loses the
 * result of sending it (device.c, 1.3.1 and 1.4.13): papplDeviceFlush()
 * returns nothing, papplDeviceRead() empties the buffer with it first, and
 * when papplDeviceWrite() empties it to make room, only a negative result is a
 * failure, so data sent in part passes as sent. The device's write callback is
 * the one place that sees every failure: it sends with sp211_send_transfers(),
 * which records the loss, to be checked once the end of the job is flushed.
 *
 * No PAPPL, no libusb: tested in tests/test_status.c.
 */
#ifndef SP211_SEND_H
#define SP211_SEND_H

#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>
#include <time.h>

#include "sp211_track.h"

/* Bytes asked of one transfer at most. */
#define SP211_SEND_TRANSFER 65536

/* One transfer of len bytes (never 0) to the printer; *sent gets the bytes it
 * took. Returns false on an error that ends the write. A transfer that only
 * timed out is not one: the rest is asked again. */
typedef bool (*sp211_transfer_fn)(void *ctx, const unsigned char *data, int len, int *sent);

/* The body of a device write callback: sends the bytes in transfers of
 * SP211_SEND_TRANSFER bytes at most, none for 0 bytes (a zero-length transfer
 * wedges the SP 211). Returns the bytes sent, or -1 when an error let none
 * through. *lost is set when an error left bytes unsent, and never cleared
 * here: the caller clears it when a job starts. */
ssize_t sp211_send_transfers(sp211_transfer_fn transfer, void *ctx, const void *data, size_t bytes,
                             bool *lost);

/* The end of the job's data: delivered is true when all of it reached the
 * printer, the last flush included. The tracking then waits for the printer
 * (sp211_track_sent()); otherwise the job has failed (sp211_track_unsent()).
 * Returns SP211_TRACK_CHANGED_*. */
int sp211_send_end(sp211_track *t, bool delivered, time_t now);

#endif
