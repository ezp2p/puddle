#ifndef PUDDLE_ACCOUNT_IMPORT_H
#define PUDDLE_ACCOUNT_IMPORT_H

/* What a data folder kept in state/ before the account log (format version 1), brought into it: the "account" step of the
 * upgrade to version 2 (storage/migrate.h). Each record or document of state/ that the account log replaces (what
 * puddle_legacy_state lists) is imported at time `ts` (puddle_account_import, so one imported twice is one event) and then
 * removed. One that can't be read is moved to the trash (storage/storage.h) rather than lost or stopping the upgrade.
 *
 *   state/streams/<id>.json          "stream"
 *   state/people/<id>.json           "person"
 *   state/conversations/<id>.json    "read" (only when it was read: the rest was a summary, worked out again)
 *   state/blocks.tsv                 "block"
 *   state/read.tsv                   "stream-read"
 *   state/invites.tsv                "invite" (its uses left are its uses)
 *   state/access-policy              "setting" "access-policy"
 *   state/devices.json               "device"
 *   state/profile-places.tsv         "place" (or state/stream-profiles.tsv, from before groups, as "dm:<user id>")
 *   state/calls.jsonl                "call"
 *
 * Stopped anywhere, it is carried on from by running it again with the same `ts`. `step(ctx, done, total)` after each one;
 * nonzero stops. 0 done, 1 stopped, -1 with `err`. */

#include <stddef.h>
#include <stdint.h>

#include "storage/storage.h"

#ifdef __cplusplus
extern "C" {
#endif

int puddle_account_import_state(puddle_storage *st, int64_t ts, int (*step)(void *ctx, uint64_t done, uint64_t total), void *ctx,
                                char *err, size_t errlen);

#ifdef __cplusplus
}
#endif
#endif
