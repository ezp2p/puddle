#ifndef PUDDLE_DEVSYNC_H
#define PUDDLE_DEVSYNC_H

/* One person, several devices, each a whole Puddle with the same identity (the wiki's protocol/own-devices). There is no
 * master: a device pulls from another what it lacks, and the logs' own rules make them agree (chat events are kept once by
 * their hash; the account log replays in one order). This keeps what a device knows about itself and the others, and the
 * rules that don't need the network; federation/own.h is the network side.
 *
 * Each device this one has heard from is a record of kind "puddle" in the account log, keyed by its device id, with
 * {"history": days (0 = all of it)}. */

#include <stddef.h>
#include <stdint.h>

#include "storage/storage.h"

#ifdef __cplusplus
extern "C" {
#endif

/* This device's id: 16 hex digits, made the first time and kept beside the other state (never copied to another device).
 * 0 or -1. */
int puddle_own_device_id(puddle_storage *st, char out[17]);

/* The first UTC day ("YYYY-MM-DD") a device keeping `days` of history copies, at `now_ms`; "" for all of it (days 0). */
void puddle_history_since(int days, int64_t now_ms, char out[11]);

/* At least one of a person's devices keeps everything. May a device keeping `mine` days sync, when the others keep `others`
 * (n of them)? 1 if it or any other keeps all. */
int puddle_history_covered(int mine, const int *others, size_t n);

#ifdef __cplusplus
}
#endif
#endif
