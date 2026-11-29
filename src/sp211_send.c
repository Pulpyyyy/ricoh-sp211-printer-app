/* SPDX-License-Identifier: GPL-2.0-or-later */
/* sp211_send - see sp211_send.h */
#include "sp211_send.h"

ssize_t sp211_send_transfers(sp211_transfer_fn transfer, void *ctx, const void *data, size_t bytes,
                             bool *lost) {
  const unsigned char *p = data;
  size_t done = 0;
  while (done < bytes) {
    int sent = 0;
    int len = bytes - done > SP211_SEND_TRANSFER ? SP211_SEND_TRANSFER : (int)(bytes - done);
    if (!transfer(ctx, p + done, len, &sent)) {
      *lost = true;
      return done ? (ssize_t)done : -1;
    }
    done += (size_t)sent;
  }
  return (ssize_t)done;
}

int sp211_send_end(sp211_track *t, bool delivered, time_t now) {
  return delivered ? sp211_track_sent(t, now) : sp211_track_unsent(t);
}
